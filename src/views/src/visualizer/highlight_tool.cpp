#include "highlight_tool.h"

#include <algorithm>
#include <cmath>

#include "land_time.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/lines.h"

namespace pq::views::visualizer {

using namespace pq::ui;

namespace {

constexpr Rgba kVeil = rgba(4, 5, 9, 118), kLine = rgba(255, 255, 255, 235), kHalo = rgba(0, 0, 0, 120), kChord = rgba(255, 255, 255, 110), kRing = rgba(255, 255, 255, 190);
constexpr float kLineW = 1.5f, kHaloW = 4.0f;
constexpr float kRingW = 1.25f;
constexpr double kCell = 2.0;     // device px, at most: a stroke's outline (highlight_brush.h) …
constexpr double kCells = 8.0;    // … and so many of them to the brush's radius
constexpr double kInside = 0.05;  // device px a stroke stays inside what is seen
constexpr double kStripPx = 2.0;  // device px of a strip of the darkened part: the line covers its steps

IRect around(float x0, float y0, float x1, float y1, float margin) noexcept {
  const float a = std::floor(std::clamp(x0 - margin, -1.0e6f, 1.0e6f)), b = std::floor(std::clamp(y0 - margin, -1.0e6f, 1.0e6f));
  return {static_cast<int32_t>(a), static_cast<int32_t>(b), static_cast<int32_t>(std::ceil(std::min(x1 + margin, 1.0e6f)) - a), static_cast<int32_t>(std::ceil(std::min(y1 + margin, 1.0e6f)) - b)};
}

// Where the song begins, in a map that counts on over its jumps.
double beginning(const PlotMap& m, double x0) noexcept { return m.land != nullptr ? m.landBy - m.land->at(-HUGE_VAL).by : x0; }

}  // namespace

void HighlightTool::changed(const IRect& part) {
  if (damage) damage(part);
  if (onShape) onShape();
}

void HighlightTool::setFind(const FindSettings& f) {
  if (f == find_) return;
  find_ = f;
  if (ring_ && damage) damage({});
  if (find_.region) ring_.reset();
}

IRect HighlightTool::ringRect(Vec2 p, const PlotMap& m) const noexcept {
  const float r = static_cast<float>(find_.size) * m.scale;
  return around(p.x - r, p.y - r, p.x + r, p.y + r, 3.0f * m.scale);
}

void HighlightTool::ringTo(std::optional<Vec2> p, const PlotMap& m) {
  if (find_.region) p.reset();
  if (ring_.has_value() == p.has_value() && (!p || (ring_->x == p->x && ring_->y == p->y))) return;
  if (damage) {
    if (ring_) damage(ringRect(*ring_, m));
    if (p) damage(ringRect(*p, m));
  }
  ring_ = p;
}

void HighlightTool::leave() {
  if (std::exchange(ring_, std::nullopt) && damage) damage({});
}

void HighlightTool::clear() {
  state_ = State::Idle;
  if (!has()) return;
  shape_.clear();
  changed({});
}

void HighlightTool::put(const HighlightShape& s) {
  (void)cancel();
  if (s == shape_) return;
  shape_ = s;
  changed({});
}

const std::shared_ptr<const HighlightShape>& HighlightTool::settled() const {
  if (const HighlightShape& is = drawing() ? before_ : shape_; settled_ == nullptr || !(*settled_ == is)) settled_ = std::make_shared<const HighlightShape>(is);
  return settled_;
}

HighlightPoint HighlightTool::at(Vec2 p, const PlotMap& m) const noexcept {
  const float x = std::clamp(p.x, static_cast<float>(m.rect.x), static_cast<float>(m.rect.right())), y = std::clamp(p.y, static_cast<float>(m.rect.y), static_cast<float>(m.rect.bottom()));
  return {std::clamp(m.tickAt(x), beginning(m, x0_), x1_), std::clamp(m.rowAt(y), 0.0, static_cast<double>(kRows))};
}

// What was drawn, at its place in the song: that of where it begins, and round the loop from there.
void HighlightTool::lay(const PlotMap& m) {
  shape_ = drawn_;
  if (!round_ || m.land == nullptr) return;
  const LandTime::Stretch s = m.land->at(drawn_.bounds().x0 - m.landBy);
  shape_.moveBy(s.by - m.landBy, 0.0);
  if (drawn_.bounds().x1 - m.landBy > s.to) shape_.goRound(m.land->song(s.to), s.song(s.to));
}

bool HighlightTool::pointer(const PointerEvent& e, const PlotMap& map) {
  if (state_ == State::Idle) {
    if (e.type == PointerType::Move) ringTo(e.pos, map);
    if (e.type != PointerType::Down || e.button != PointerButton::Left) return false;
    press_ = e;
    from_ = at(e.pos, map);
    ringTo(e.pos, map);
    const bool size = !find_.region && (e.mods & mod::kAlt) != 0;
    state_ = size ? State::Size : State::Pressed;
    if (size) sizeWas_ = find_.size;
    return true;
  }
  if (state_ == State::Size) {  // (the ring stays where it was taken hold of)
    if (e.type == PointerType::Wheel || (e.type == PointerType::Up && e.button != PointerButton::Left)) return true;
    const bool done = e.type == PointerType::Up;
    if (done || e.type == PointerType::Move) {
      const IRect was = ring_ ? ringRect(*ring_, map) : IRect{};
      find_.size = std::clamp(std::round(sizeWas_ + static_cast<double>(e.pos.x - press_.pos.x) / static_cast<double>(map.scale)), PaintSettings::kMinSize, PaintSettings::kMaxSize);
      if (damage && ring_) damage(was), damage(ringRect(*ring_, map));
      if (done) state_ = State::Idle, ringTo(e.pos, map);
      if (onFind) onFind(find_, done);
    }
    return true;
  }
  if (e.type == PointerType::Move) {
    ringTo(e.pos, map);
    if (state_ == State::Pressed) {
      if (std::hypot(e.pos.x - press_.pos.x, e.pos.y - press_.pos.y) < kSlop * map.scale) return true;
      before_ = shape_;
      const bool shift = (press_.mods & mod::kShift) != 0, box = shift && find_.region;
      state_ = !find_.region ? State::Paint : box ? State::Box : has() && shape_.contains(from_) ? State::Move : State::Loop;
      adds_ = shift && has();
      if (onStart) onStart();
      runs_ = round_ = map.land != nullptr;
      if (state_ == State::Paint) {
        radius_ = find_.size * static_cast<double>(map.scale);
        perX_ = 1.0 / map.ticksPerPx, perRow_ = map.rect.h / (map.row1 - map.row0);
        stroke_.begin(std::min(kCell * static_cast<double>(map.scale), radius_ / kCells), perX_, perRow_);
        if (adds_) stroke_.add(before_);
        run_ = map.run;
        paintTo(from_, map);
      } else if (state_ == State::Move) {
        if (runs_) {
          const LandTime::Stretch on = map.land->at(from_.x - map.landBy);
          round_ = shape_.goesRound() || (shape_.bounds().x0 >= on.from + map.landBy && shape_.bounds().x1 <= on.to + map.landBy);
          drawn_ = shape_;
          drawn_.unroll(from_);
        }
        from_ = at(press_.pos, map);  // (the picture may have run on since the press: it goes as far as the pointer)
      } else {
        HighlightShape& s = runs_ ? drawn_ : shape_;
        if (box) s.box(from_, from_);
        else s.begin(from_);
        if (runs_) lay(map);
        if (damage) damage({});
      }
    }
    drag(e, map);
    return true;
  }
  if (e.type == PointerType::Up && e.button == PointerButton::Left) {
    const State was = std::exchange(state_, State::Idle);
    ringTo(e.pos, map);
    if (was == State::Pressed) {
      if (onClick) onClick(press_, from_);
      return true;
    }
    const float least = kLeast * map.scale;
    if (was != State::Move && was != State::Paint && !(shape_.area() / map.ticksPerPx * map.rect.h / (map.row1 - map.row0) >= static_cast<double>(least * least))) {
      const HighlightShape::Bounds b = (runs_ ? drawn_ : shape_).bounds();
      const double wide = (b.x1 - b.x0) / map.ticksPerPx, high = (b.row1 - b.row0) / (map.row1 - map.row0) * map.rect.h;
      shape_ = before_;  // (a line there and back)
      changed({});
      if (std::max(wide, high) < static_cast<double>(kShaky * map.scale) && onClick) onClick(press_, from_);
      return true;
    }
    changed({});  // (the line that closes it is a line like the others now)
    if (onDone) onDone();
    return true;
  }
  return e.type != PointerType::Wheel || state_ == State::Paint;  // (a stroke has one brush, and one place)
}

// On to p with the brush; from the last place to there too, unless the song jumped between the two.
void HighlightTool::paintTo(HighlightPoint p, const PlotMap& map) {
  // What is seen, and no further than there is something.
  BrushOutline::Limits in;
  in.x0 = std::max(map.tickAt(static_cast<float>(map.rect.x)), beginning(map, x0_)) * perX_;
  in.x1 = std::min(map.tickAt(static_cast<float>(map.rect.right())), x1_) * perX_ - kInside;
  in.y0 = std::max(map.row0, 0.0) * perRow_, in.y1 = std::min(map.row1, static_cast<double>(kRows)) * perRow_;
  const HighlightPoint a = std::exchange(run_, map.run) == map.run ? from_ : p;
  from_ = p;
  if (adds_ && runs_) {  // into what is there, which has the song's ticks: every pass of the loop that is gone over by itself
    const double r = radius_ / perX_ + map.ticksPerPx;
    map.land->each(std::min(a.x, p.x) - r - map.landBy, std::max(a.x, p.x) + r - map.landBy, [&](const LandTime::Stretch& s) {
      const LandTime::Stretch whole = map.land->at(s.from);
      const double by = s.by - map.landBy;
      BrushOutline::Limits part = in;
      part.x0 = std::max(in.x0 + by * perX_, whole.song(whole.from) * perX_), part.x1 = std::min(in.x1 + by * perX_, whole.song(whole.to) * perX_);
      stroke_.add({a.x + by, a.row}, {p.x + by, p.row}, radius_, part);
    });
  } else {
    stroke_.add(a, p, radius_, in);
  }
  const std::optional<BrushOutline::Box> part = stroke_.changed();
  const bool lies = runs_ && !adds_;  // … in the ticks of the gesture
  stroke_.outlines(lies ? drawn_ : shape_);
  if (lies) lay(map);
  if (runs_ || !part) return changed({});
  changed(around(map.xOf(part->x0 / perX_), map.yOf(part->y1 / perRow_), map.xOf(part->x1 / perX_), map.yOf(part->y0 / perRow_), kHaloW * map.scale));
}

void HighlightTool::drag(const PointerEvent& e, const PlotMap& map) {
  const HighlightPoint p = at(e.pos, map);
  if (state_ == State::Paint) {
    if (p != from_) paintTo(p, map);
    return;
  }
  auto px = [&](const HighlightPoint& h) { return Vec2{map.xOf(h.x), map.yOf(h.row)}; };
  const float margin = kHaloW * map.scale;
  if (runs_) {  // (all of the turned picture is drawn again)
    const HighlightShape::Bounds b = drawn_.bounds();
    if (state_ == State::Move) {
      const double least = (round_ ? beginning(map, x0_) : x0_) - b.x0, dx = std::max(p.x - from_.x, least), dy = std::clamp(p.row - from_.row, -b.row0, kRows - b.row1);
      if (dx == 0.0 && dy == 0.0) return;
      from_.x += dx, from_.row += dy;
      drawn_.moveBy(dx, dy);
    } else if (state_ == State::Box) {
      drawn_.box(from_, p);
      if (b == drawn_.bounds()) return;
    } else {
      if (drawn_.points().back() == p) return;
      (void)drawn_.extend(p, 1.0 / map.ticksPerPx, map.rect.h / (map.row1 - map.row0));
    }
    lay(map);
    return changed({});
  }
  if (state_ == State::Move) {
    const HighlightShape::Bounds& b = shape_.bounds();
    const double dx = std::clamp(p.x - from_.x, x0_ - b.x0, std::max(x0_ - b.x0, x1_ - b.x1)), dy = std::clamp(p.row - from_.row, -b.row0, kRows - b.row1);
    if (dx == 0.0 && dy == 0.0) return;
    from_.x += dx, from_.row += dy;  // (past an end of the axis the pointer runs ahead, and takes it along when it is back)
    const Vec2 a = px({b.x0, b.row1}), c = px({b.x1, b.row0});
    shape_.moveBy(dx, dy);
    const Vec2 a2 = px({shape_.bounds().x0, shape_.bounds().row1}), c2 = px({shape_.bounds().x1, shape_.bounds().row0});
    changed(around(std::min(a.x, a2.x), std::min(a.y, a2.y), std::max(c.x, c2.x), std::max(c.y, c2.y), margin));
    return;
  }
  if (state_ == State::Box) {
    const HighlightShape::Bounds b = shape_.bounds();
    shape_.box(from_, p);
    if (b == shape_.bounds()) return;
    const HighlightShape::Bounds& n = shape_.bounds();
    const Vec2 a = px({std::min(b.x0, n.x0), std::max(b.row1, n.row1)}), c = px({std::max(b.x1, n.x1), std::min(b.row0, n.row0)});
    changed(around(a.x, a.y, c.x, c.y, margin));
    return;
  }
  // What changes lies between the line's old end, its new one, the point before them and its start.
  const std::span<const HighlightPoint> old = shape_.points();
  if (old.back() == p) return;
  Vec2 lo = px(old.front()), hi = lo;
  auto take = [&](const HighlightPoint& h) {
    const Vec2 v = px(h);
    lo = {std::min(lo.x, v.x), std::min(lo.y, v.y)}, hi = {std::max(hi.x, v.x), std::max(hi.y, v.y)};
  };
  take(old.back());
  if (old.size() > 1) take(old[old.size() - 2]);
  take(p);
  const double perRow = map.rect.h / (map.row1 - map.row0);
  changed(shape_.extend(p, 1.0 / map.ticksPerPx, perRow) ? around(lo.x, lo.y, hi.x, hi.y, margin) : IRect{});
}

bool HighlightTool::cancel() {
  if (state_ == State::Idle) return false;
  if (state_ == State::Size) {
    state_ = State::Idle;
    find_.size = sizeWas_;
    if (damage) damage({});
    if (onFind) onFind(find_, true);
    return true;
  }
  if (std::exchange(state_, State::Idle) != State::Pressed) {
    shape_ = before_;
    changed({});
  }
  return true;
}

Cursor HighlightTool::cursorAt(Vec2 p, const PlotMap& map) const {
  if (state_ == State::Loop || state_ == State::Box || !find_.region) return Cursor::Crosshair;
  return state_ == State::Move || (has() && shape_.contains({map.tickAt(p.x), map.rowAt(p.y)})) ? Cursor::Move : Cursor::Arrow;
}

void HighlightTool::lines(const PlotMap& map, const std::function<void(const Line&)>& line) const {
  std::vector<Vec2> way;
  if (ringed()) {
    constexpr int kPoints = 72;
    const float r = static_cast<float>(find_.size) * map.scale;
    for (int i = 0; i <= kPoints; ++i) {
      const float a = 6.2831853f * static_cast<float>(i) / kPoints;
      way.push_back({ring_->x + r * std::cos(a), ring_->y + r * std::sin(a)});
    }
    line({way, kRing, kRingW * map.scale, true});
  }
  if (!drawing() || state_ == State::Paint || shape_.points().size() < 2) return;  // (edge())
  // (In a loop each time as it was drawn: the picture cuts it off where the loop ends, and has the rest where it begins.)
  shape_.rounds([&](double earlier) {
    way.clear();
    for (const HighlightPoint& p : shape_.points()) way.push_back({map.xOf(p.x - earlier), map.yOf(p.row)});
    if (state_ == State::Loop) {
      const Vec2 close[2] = {way.back(), way.front()};
      line({close, kChord, std::max(1.0f, map.scale)});
    } else {
      way.push_back(way.front());
    }
    line({way, kLine, kLineW * map.scale, true});
  });
}

void HighlightTool::edge(const PlotMap& map, const std::function<void(const Line&)>& line) const {
  if (!shows()) return;
  std::vector<Vec2> way;
  shape_.rounds([&](double earlier) {
    shape_.drawn([&](std::span<const HighlightPoint> points) {
      const size_t n = points.size();
      if (n < 3) return;
      // One that was added to over a seam lies on both sides of it, cut off there: next to each other there is no edge between the two.
      const auto onSeam = [&](size_t i) {
        const double a = points[i].x - earlier, b = points[(i + 1) % n].x - earlier, close = 0.5 * map.ticksPerPx;
        return (std::fabs(a - map.begins) < close && std::fabs(b - map.begins) < close) || (std::fabs(a - map.ends) < close && std::fabs(b - map.ends) < close);
      };
      size_t from = 0;
      while (from < n && !onSeam(from)) ++from;
      from = from == n ? 0 : from + 1;
      way.clear();
      for (size_t k = 0; k <= n; ++k) {
        const size_t i = (from + k) % n;
        way.push_back({map.xOf(points[i].x - earlier), map.yOf(points[i].row)});
        if (k < n && !onSeam(i)) continue;
        if (way.size() > 1) line({way, kLine, kLineW * map.scale, true});
        way.clear();
      }
    });
  });
}

void HighlightTool::paint(PaintContext& ctx, const PlotMap& map) {
  const IRect c = intersect(map.rect, ctx.clip);
  if (c.empty()) return;
  if (!shape_.points().empty()) paintShape(ctx, map, c);
  if (!ringed()) return;
  const float r = static_cast<float>(find_.size) * map.scale, w = std::max(1.0f, map.scale);
  ctx.dl.pushClip(c.toRect());
  ctx.dl.addCircleStroke(*ring_, r, kHalo, 3.0f * w);
  ctx.dl.addCircleStroke(*ring_, r, kRing, kRingW * w);
  ctx.dl.popClip();
}

void HighlightTool::paintShape(PaintContext& ctx, const PlotMap& map, const IRect& c) {
  DrawList& dl = ctx.dl;
  dl.pushClip(c.toRect());
  const Rect f = c.toRect();
  const HighlightShape::Bounds& b = shape_.bounds();
  auto dark = [&](float x0, float y0, float x1, float y1) {
    x0 = std::max(x0, f.x0), y0 = std::max(y0, f.y0), x1 = std::min(x1, f.x1), y1 = std::min(y1, f.y1);
    if (x1 > x0 && y1 > y0) dl.addRectFilled({x0, y0, x1, y1}, kVeil);
  };
  if ((shape_.isBox() && !shape_.goesRound()) || !has()) {
    const float x0 = std::round(map.xOf(b.x0)), x1 = std::round(map.xOf(b.x1)), y0 = std::round(map.yOf(b.row1)), y1 = std::round(map.yOf(b.row0));
    dark(f.x0, f.y0, x0, f.y1);
    dark(x1, f.y0, f.x1, f.y1);
    dark(std::max(x0, f.x0), f.y0, x1, y0);
    dark(std::max(x0, f.x0), y1, x1, f.y1);
  } else {
    shape_.cut(HighlightShape::Cut::X, map.tick0, kStripPx * map.ticksPerPx, map.tickAt(f.x0), map.tickAt(f.x1), strips_);
    float done = f.x0;  // darkened up to here
    for (size_t i = 0; i < strips_.size();) {
      const auto x0 = static_cast<float>(map.rect.x + kStripPx * static_cast<double>(strips_[i].strip)), x1 = x0 + static_cast<float>(kStripPx);
      dark(done, f.y0, x0, f.y1);
      float under = f.y1;  // upwards: the darkened parts below, between and above the stretches
      const int64_t strip = strips_[i].strip;
      for (; i < strips_.size() && strips_[i].strip == strip; ++i) {
        dark(std::max(done, x0), map.yOf(strips_[i].lo), x1, under);
        under = map.yOf(strips_[i].hi);
      }
      dark(std::max(done, x0), f.y0, x1, under);
      done = x1;
    }
    dark(done, f.y0, f.x1, f.y1);
  }
  shape_.outlines([&](std::span<const HighlightPoint> points) {
    if (points.size() < 2) return;
    line_.clear();
    const Vec2 first{map.xOf(points.front().x), map.yOf(points.front().row)}, last{map.xOf(points.back().x), map.yOf(points.back().row)}, middle{0.5f * (first.x + last.x), 0.5f * (first.y + last.y)};
    const bool open = state_ == State::Loop && !shape_.goesRound();
    // (Closed, it begins in the middle of a side: at a point the join would be missing, and where an outline begins is another point with
    // every piece that is painted.)
    if (!open) line_.push_back(middle);
    for (const HighlightPoint& p : points) line_.push_back({map.xOf(p.x), map.yOf(p.row)});
    if (!open) line_.push_back(middle);
    if (const Vec2 close[2] = {last, first}; open && (last.x != first.x || last.y != first.y)) strokePolyline(dl, close, kChord, std::max(1.0f, map.scale));
    // (Not strokePolyline: how that joins all of a line changes with its first sharp corner, and only what is near the new piece is drawn again.)
    for (const auto& [colour, wide] : {std::pair{kHalo, kHaloW}, std::pair{kLine, kLineW}}) {
      colours_.assign(line_.size(), colour);
      smoothPolylineCols(dl, line_.data(), colours_.data(), static_cast<uint32_t>(line_.size()), wide * map.scale);
    }
  });
  dl.popClip();
}

}  // namespace pq::views::visualizer
