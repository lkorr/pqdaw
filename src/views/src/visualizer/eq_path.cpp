#include "eq_path.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <utility>

#include "eq_lines.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/lines.h"

namespace pq::views::visualizer {

using namespace pq::ui;

namespace {

constexpr float kHalf = 15.0f, kReach = 34.0f;  // logical px: half a bar, how far its fade goes
constexpr Rgba kCut = rgba(120, 175, 255), kBoost = rgba(255, 190, 90), kHalo = rgba(0, 0, 0, 130);

double between(double a, double b, double hzA, double hzB, double t) noexcept { return b > a ? hzA * std::pow(hzB / hzA, (t - a) / (b - a)) : hzB; }
double valueAt(const PathPen::Piece& p, double tick) noexcept {
  const auto next = std::lower_bound(p.begin(), p.end(), tick, [](const doc::EqPath::Point& x, double t) { return x.tick < t; });
  if (next == p.begin()) return p.front().hz;
  if (next == p.end()) return p.back().hz;
  const auto was = std::prev(next);
  return between(was->tick, next->tick, was->hz, next->hz, tick);
}
bool near(double hzA, double hzB) noexcept { return std::fabs(std::log2(hzA / hzB)) < 1e-3; }

// A bar at the pointer: a side of the filter, and where from it something goes: up on the screen (-1) or down.
struct Bar {
  float y = 0.0f, way = 0.0f;
};
struct Hand {
  uint32_t count = 0;
  Bar bar[2];
  Rgba colour = 0;
};
Hand handOf(const PlotMap& map, Vec2 at, const PaintSettings& s) noexcept {
  Hand out;
  const doc::PathSides sides = doc::pathSides(pathWith(s), static_cast<double>(map.hzAt(at.y)));
  out.colour = doc::bandTypeHasGain(s.shape) && s.boost ? kBoost : kCut;
  for (; out.count < sides.count; ++out.count) {
    const uint32_t type = sides.type[out.count];
    out.bar[out.count] = {map.yOfHz(static_cast<float>(sides.hz[out.count])), type == 0 || type == 6 ? -1.0f : 1.0f};  // (a Low Pass and a High Shelf: what is above)
  }
  return out;
}

}  // namespace

doc::EqPath pathWith(const PaintSettings& s, std::vector<PathPen::Piece> pieces) {
  doc::EqPath out;
  out.type = s.shape, out.stages = s.stages(), out.gainDb = s.db(), out.width = s.range;
  if (doc::bandTypeHasGain(s.shape)) out.stages = 1;
  out.pieces = std::move(pieces);
  return out;
}

std::string pathText(const PaintSettings& s, double hz) {
  std::string out = shapeName(s.shape) + "  ";
  const doc::PathSides sides = doc::pathSides(pathWith(s), hz);
  if (sides.count == 2) return out + frequencyText(sides.hz[0]) + " to " + frequencyText(sides.hz[1]);
  out += frequencyText(hz);
  if (!doc::bandTypeHasGain(s.shape)) return out;
  char db[32];
  std::snprintf(db, sizeof db, "  %s%.1f dB", s.boost ? "+" : "\xE2\x88\x92", s.strength);
  return out + db;
}

// ---- the pen -----------------------------------------------------------------------------------------------------------------

void PathPen::down(Vec2 at, const PlotMap& map) {
  pieces_.clear();
  gone_ = false;
  run_ = map.run, turn_ = map.turn;
  x_ = std::clamp(at.x, static_cast<float>(map.rect.x), static_cast<float>(map.rect.right()));
  tick_ = map.heardAt(x_);
  hz_ = std::clamp(static_cast<double>(map.hzAt(std::clamp(at.y, static_cast<float>(map.rect.y), static_cast<float>(map.rect.bottom())))), doc::kPathLowHz, doc::kPathHighHz);
}

bool PathPen::to(Vec2 at, const PlotMap& map) {
  bool leapt = std::exchange(run_, map.run) != map.run;  // (the picture says so itself)
  // The hand went over a loop's seam: on the side where it is now it comes from there, as it went.
  const int64_t over = map.turn - std::exchange(turn_, map.turn);
  if (over == 1 && std::isfinite(map.begins)) tick_ -= map.before;
  else if (over == -1 && std::isfinite(map.ends)) tick_ -= map.after;
  else if (over != 0) leapt = true;
  const double far = kLeap * map.ticksPerPx * std::max(1, map.rect.w);
  if (std::fabs(map.heardAt(x_) - tick_) > far) leapt = true;  // (another page)
  const float x = std::clamp(at.x, static_cast<float>(map.rect.x), static_cast<float>(map.rect.right()));
  const double tick = map.heardAt(x);
  const double hz = std::clamp(static_cast<double>(map.hzAt(std::clamp(at.y, static_cast<float>(map.rect.y), static_cast<float>(map.rect.bottom())))), doc::kPathLowHz, doc::kPathHighHz);
  if (std::exchange(gone_, false) && std::fabs(tick - tick_) > far) leapt = true;
  const double from = tick_, hzFrom = hz_;
  x_ = x, tick_ = tick, hz_ = hz;
  if (leapt) return false;
  // Of the way what lies in each round of a loop (paintTo in eq_brush_tool.cpp), up to the song's start.
  bool more = false;
  const auto part = [&](double a, double b, double by) {
    const double least = std::max(a, map.time.heard(0.0) - by), lo = std::max(std::min(from, tick), least), hi = std::min(std::max(from, tick), b);
    if (hi < lo || (hi == lo && from != tick)) return;
    const auto hzAt = [&](double t) { return from <= tick ? between(from, tick, hzFrom, hz, t) : between(tick, from, hz, hzFrom, t); };
    more = write(std::max(0.0, map.time.lane(lo + by)), std::max(0.0, map.time.lane(hi + by)), hzAt(lo), hzAt(hi)) || more;
  };
  if (map.begins > -HUGE_VAL) part(-HUGE_VAL, map.begins, map.before);
  part(map.begins, map.ends, 0.0);
  if (map.ends < HUGE_VAL) part(map.ends, HUGE_VAL, map.after);
  return more;
}

bool PathPen::write(double a, double b, double hzA, double hzB) {
  if (!(b > a)) {  // (straight up or down: where the line has got to is another place)
    for (Piece& p : pieces_)
      for (doc::EqPath::Point& x : p)
        if (x.tick == b && x.hz != hzB) return x.hz = hzB, true;
    return false;
  }
  Piece now{{a, hzA}, {b, hzB}};
  std::vector<Piece> out;
  size_t place = pieces_.size();  // where the new one goes: into the first that it touches
  for (Piece& p : pieces_) {
    if (p.back().tick < a || p.front().tick > b) {
      out.push_back(std::move(p));
      continue;
    }
    place = std::min(place, out.size());
    // What is left of it before and after, joined to the new piece: straight where they meet, else with a short way from one to the other.
    Piece left, right;
    if (p.front().tick < a) {
      const double end = near(valueAt(p, a), hzA) ? a : a - kStep;
      if (p.front().tick < end) {
        std::copy_if(p.begin(), p.end(), std::back_inserter(left), [&](const doc::EqPath::Point& x) { return x.tick < end; });
        if (end < a) left.push_back({end, valueAt(p, end)});
      }
    }
    if (p.back().tick > b) {
      const double begin = near(valueAt(p, b), hzB) ? b : b + kStep;
      if (p.back().tick > begin) {
        if (begin > b) right.push_back({begin, valueAt(p, begin)});
        std::copy_if(p.begin(), p.end(), std::back_inserter(right), [&](const doc::EqPath::Point& x) { return x.tick > begin; });
      }
    }
    now.insert(now.begin(), left.begin(), left.end());
    now.insert(now.end(), right.begin(), right.end());
  }
  out.insert(out.begin() + static_cast<std::ptrdiff_t>(std::min(place, out.size())), std::move(now));
  pieces_ = std::move(out);
  return true;
}

// ---- the line ------------------------------------------------------------------------------------------------------------------

void pathLines(const PlotMap& map, const PaintSettings& s, const std::vector<PathPen::Piece>& pieces, const std::function<void(const PlotTool::Line&)>& draw) {
  const doc::PathSides sides = doc::pathSides(pathWith(s), 1.0);  // (at 1 Hz: by how much they are off the line)
  const Rgba colour = doc::bandTypeHasGain(s.shape) && s.boost ? kBoost : kCut;
  std::vector<Vec2> line;
  for (const PathPen::Piece& p : pieces)
    for (uint32_t i = 0; i < sides.count; ++i) {
      line.clear();
      const auto put = [&](double tick, double hz) { line.push_back({map.xOf(tick), map.yOfHz(static_cast<float>(hz * sides.hz[i]))}); };
      for (size_t k = 0; k < p.size(); ++k) {
        if (k > 0) {  // (a long way at once: it is bent, as the picture's rows are not quite octaves)
          const float dx = std::fabs(map.xOf(p[k].tick) - map.xOf(p[k - 1].tick));
          const int n = static_cast<int>(std::clamp(dx / (8.0f * map.scale), 0.0f, 64.0f));
          for (int j = 1; j < n; ++j) {
            const double t = p[k - 1].tick + (p[k].tick - p[k - 1].tick) * j / n;
            put(t, between(p[k - 1].tick, p[k].tick, p[k - 1].hz, p[k].hz, t));
          }
        }
        put(p[k].tick, p[k].hz);
      }
      if (line.size() > 1) draw({line, withAlpha(colour, 245), 2.0f * map.scale, true});
    }
}

// ---- at the pointer ------------------------------------------------------------------------------------------------------------

IRect pathHandRect(const PlotMap& map, Vec2 at, const PaintSettings& s) noexcept {
  const Hand h = handOf(map, at, s);
  float top = at.y, bottom = at.y;
  for (uint32_t i = 0; i < h.count; ++i) top = std::min(top, h.bar[i].y), bottom = std::max(bottom, h.bar[i].y);
  const float x = (kHalf + 3.0f) * map.scale, y = (kReach + 3.0f) * map.scale;
  const auto i = [](float v) { return static_cast<int32_t>(std::clamp(v, -1.0e6f, 1.0e6f)); };
  const int32_t x0 = i(std::floor(at.x - x)), y0 = i(std::floor(top - y));
  return {x0, y0, i(std::ceil(at.x + x)) - x0, i(std::ceil(bottom + y)) - y0};
}

void paintPathHand(PaintContext& ctx, const PlotMap& map, Vec2 at, const PaintSettings& s) {
  const Hand h = handOf(map, at, s);
  const float w = kHalf * map.scale, reach = kReach * map.scale;
  for (uint32_t i = 0; i < h.count; ++i) {
    const Bar& b = h.bar[i];
    const float y0 = std::min(b.y, b.y + b.way * reach), y1 = std::max(b.y, b.y + b.way * reach);
    const Rgba on = withAlpha(h.colour, 105), off = withAlpha(h.colour, 0), above = b.way < 0.0f ? off : on, below = b.way < 0.0f ? on : off;
    ctx.dl.addRectFilledMultiColor({at.x - w, y0, at.x + w, y1}, above, above, below, below);
    const Vec2 bar[2] = {{at.x - w, b.y}, {at.x + w, b.y}};
    strokePolyline(ctx.dl, bar, kHalo, 4.0f * map.scale);
    strokePolyline(ctx.dl, bar, withAlpha(h.colour, 245), 2.0f * map.scale);
  }
}

void pathHandLines(const PlotMap& map, Vec2 at, const PaintSettings& s, const std::function<void(const PlotTool::Line&)>& draw) {
  const Hand h = handOf(map, at, s);
  const float w = kHalf * map.scale;
  for (uint32_t i = 0; i < h.count; ++i) {
    const Bar& b = h.bar[i];
    const Vec2 bar[2] = {{at.x - w, b.y}, {at.x + w, b.y}};
    draw({bar, withAlpha(h.colour, 245), 2.0f * map.scale, true});
    // (Which side goes: short lines from it.)
    for (const float x : {-0.7f, 0.0f, 0.7f}) {
      const Vec2 stem[2] = {{at.x + x * w, b.y}, {at.x + x * w, b.y + b.way * 0.45f * kReach * map.scale}};
      draw({stem, withAlpha(h.colour, 150), 1.25f * map.scale, false});
    }
  }
}

}  // namespace pq::views::visualizer
