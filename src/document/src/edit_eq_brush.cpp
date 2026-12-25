// VS.5: brush strokes in the paint EQ's lanes (pq/document/edit_eq_brush.h).
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_eq_path.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "edit_common.h"
#include "edit_eq_strokes.h"
#include "edit_paths.h"
#include "pq/document/edit_automation.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/svf_design.h"

namespace pq::doc {

namespace strokes {

std::optional<Acting> actingOf(const PaintBand& b) noexcept {
  if (bandTypeHasGain(b.type)) return Acting{&b.gain, kStrokeRest, true};
  if (const std::optional<float> open = bandTypeOpenAt(b.type)) return Acting{&b.frequency, *open, false};
  return std::nullopt;
}
bool rests(const PaintBand& b) noexcept {
  return bandTypeHasGain(b.type) ? isZero(b.gain.position - 0.5) : bandOpen(b.type, b.frequency.position);
}

namespace {
// Where the segment a → b crosses 0 dB (the ends' signs differ).
Ticks crossing(const Breakpoint& a, const Breakpoint& b) noexcept {
  const double share = away(a.value) / (away(a.value) - away(b.value)), k = kAutomationCurveK * a.curve;
  const double x = std::fabs(k) < kAutomationLinearK ? share : std::log1p(share * std::expm1(k)) / k;
  return std::clamp<Ticks>(a.tick + std::llround(x * static_cast<double>(b.tick - a.tick)), a.tick, b.tick);
}

}  // namespace

std::vector<Stretch> stretches(const PaintBand& band) {
  std::vector<Stretch> out;
  const std::optional<Acting> acting = actingOf(band);
  if (!band.active || !acting || !acting->param->lane) return out;
  const std::vector<Breakpoint>& pts = acting->param->lane->points;
  if (pts.empty()) return out;
  const auto off = [&](float position) {  // (a filter without a gain only ever takes away)
    return acting->gain ? strokes::away(position) : bandOpen(band.type, position) ? 0.0 : -std::fabs(static_cast<double>(position) - static_cast<double>(acting->rest));
  };
  std::optional<Stretch> open;
  const auto reach = [&](Ticks t, double a) {  // the gain at t is a (not 0)
    if (std::fabs(a) > std::fabs(open->peak)) open->peak = a, open->loudest = t;
  };
  const auto close = [&](Ticks t) {
    if (!open) return;
    open->to = t;
    if (open->to > open->from) out.push_back(*open);
    open.reset();
  };
  if (const double a = off(pts.front().value); !isZero(a)) {
    open = Stretch{};
    reach(std::max<Ticks>(0, pts.front().tick), a);
  }
  for (size_t i = 1; i < pts.size(); ++i) {
    const Breakpoint &p = pts[i - 1], &q = pts[i];
    const double a = off(p.value), b = off(q.value);
    if (!isZero(a) && !isZero(b) && (a < 0.0) != (b < 0.0)) {
      const Ticks t = crossing(p, q);
      close(t);
      open = Stretch{t, t, false, t, 0.0};
      reach(q.tick, b);
      continue;
    }
    if (isZero(b)) {
      close(q.tick);
      continue;
    }
    if (!open) open = Stretch{p.tick, p.tick, false, p.tick, 0.0};
    reach(q.tick, b);
  }
  if (open) {
    open->endless = true;
    open->to = std::max(pts.back().tick, open->from);
    out.push_back(*open);
  }
  return out;
}

const PaintBand* bandOf(const PaintEq& eq, DeviceId id) noexcept {
  for (const PaintBand& b : eq.bands)
    if (b.id == id) return &b;
  return nullptr;
}

std::vector<Free> freeBands(const PaintEq& eq, Ticks from, Ticks to, std::span<const PaintedStroke> gone) {
  std::vector<Free> out;
  for (const PaintBand& b : eq.bands) {
    if (!b.strokes || !b.active) continue;
    const std::optional<Acting> acting = actingOf(b);
    if (!acting || (!acting->param->lane && !rests(b))) continue;  // (its lane was removed and its knob turned up: a line now)
    Free f{&b, 0, {}};
    bool taken = false;
    const auto isGone = [&](const Stretch& s) {
      return std::any_of(gone.begin(), gone.end(), [&](const PaintedStroke& g) {
        return g.from == s.from && g.to == s.to && std::any_of(g.parts.begin(), g.parts.end(), [&](const PaintedStroke::Part& p) { return p.band == b.id; });
      });
    };
    for (const Stretch& s : stretches(b)) {
      if (!gone.empty() && isGone(s)) continue;
      if (s.to <= from && !s.endless) f.before = std::max(f.before, s.to);
      else if (s.from >= to) f.after = f.after ? std::min(*f.after, s.from) : s.from;
      else taken = true;
    }
    if (!taken) out.push_back(f);
  }
  return out;
}
// What a stroke needs of a band.
//   DRAWING never takes over what the user can't see in the strip: a new stroke does what the strip says in a band that is as the brush makes
//   it: not one with a sidechain, another Ratio (the Threshold is worked out for kBandRatio), another Type or Slope, a Mix, or that a cable or
//   automation moves. (Attack and Release may be the user's: they change when it acts, not what it does.)
//   MOVING never changes anything but place: a stroke stays in its own band, whatever that is; where another one is in the way it goes into
//   one that is set just like it, or into a copy.
bool suits(const PaintBand& b, const Need& need) noexcept {
  if (need.own != nullptr && b.id == need.own->id) return true;
  if (b.moved || b.dynamic != need.dynamic || b.type != need.type) return false;
  if (need.own == nullptr) return b.stages == need.stages && (!b.dynamic || (b.hears.empty() && !b.ratio.lane && std::fabs(b.ratio.at(0.0) - kBandRatio) < 0.01));
  const PaintBand& own = *need.own;
  const auto same = [](const PaintParam& x, const PaintParam& y) { return !x.lane && !y.lane && x.position == y.position; };
  return !own.moved && b.stages == own.stages &&
         (!b.dynamic || (same(b.ratio, own.ratio) && same(b.attack, own.attack) && same(b.release, own.release) && sameHearing(b.hears, own.hears)));
}
namespace {
// Whether a stroke in it takes points alone.
bool hasLanes(const PaintBand& b) noexcept { return b.frequency.lane && b.q.lane && b.gain.lane && (!b.dynamic || b.threshold.lane); }
// VS.16: … and what a new stroke may become one with: its bell may end up in another band, so its Attack and Release have to be the brush's too.
bool joins(const PaintBand& b, bool dynamic) noexcept {
  const auto as = [](const PaintParam& p, double seconds) { return !p.lane && std::fabs(std::log(p.at(0.0) / seconds)) < 0.02; };
  return b.strokes && b.active && suits(b, {dynamic}) && (!dynamic || (as(b.attack, kBandAttackSeconds) && as(b.release, kBandReleaseSeconds)));
}
// The mark of a stroke that is like this one (edit_eq_brush.h "AS PAINTED").
std::string markOf(const PaintBand& b, Ticks from, Ticks to) {
  uint64_t h = 14695981039346656037ull;  // FNV-1a
  const auto add = [&](uint64_t v) {
    for (int i = 0; i < 8; ++i) h = (h ^ ((v >> (8 * i)) & 0xffu)) * 1099511628211ull;
  };
  add(static_cast<uint64_t>(to - from));
  for (const PaintParam* p : {&b.gain, &b.frequency, &b.q, &b.threshold}) {
    if (p == &b.threshold && !b.dynamic) continue;
    // (Its ends may lie between two points of the lane, or on a knob. Coarse enough not to depend on how a compiler rounds.)
    for (const Ticks t : {from, from + (to - from) / 2, to}) add(static_cast<uint64_t>(std::llround(4096.0 * p->positionAt(static_cast<double>(t)))));
    if (!p->lane) continue;
    for (const Breakpoint& x : p->lane->points)
      if (x.tick > from && x.tick < to) add(static_cast<uint64_t>(x.tick - from)), add(std::bit_cast<uint32_t>(x.value)), add(std::bit_cast<uint32_t>(x.curve));
  }
  const auto digits = static_cast<uint32_t>(h ^ (h >> 32));
  std::string out(kStrokeMarkPrefix);
  for (int i = 28; i >= 0; i -= 4) out += "0123456789abcdef"[(digits >> i) & 15u];
  return out;
}
bool asPainted(const Device* d, const PaintBand& b, Ticks from, Ticks to) { return d != nullptr && d->setting(markOf(b, from, to)) != nullptr; }
bool asPainted(const Project& p, const PaintBand& b, Ticks from, Ticks to) { return asPainted(findDevice(p, b.id).device, b, from, to); }
}  // namespace

std::string noRoom(std::span<const Free> open, const Need& need) {
  const std::vector<PaintHeard> none;
  bool heard = false, set = false;
  for (const Free& f : open)
    if (f.band->dynamic == need.dynamic && !suits(*f.band, need))
      (need.dynamic && !sameHearing(f.band->hears, need.own != nullptr ? need.own->hears : none) ? heard : set) = true;
  return "All " + std::to_string(kMaxBandsPerChain) + " bands of this EQ are in use at this moment" + (heard ? " or have another sidechain" : "") +
         (set ? " or are set differently on its panel" : "") + ". Move or remove a stroke or a line there, or pick New EQ in the strip.";
}

}  // namespace strokes
using namespace strokes;

double PaintedStroke::db() const noexcept {
  double out = 0.0;
  for (const Part& p : parts)
    if (std::fabs(p.db) > std::fabs(out)) out = p.db;
  return out;
}

std::optional<double> PaintedStroke::threshold() const noexcept {
  const auto most = std::max_element(parts.begin(), parts.end(), [](const Part& a, const Part& b) { return std::fabs(a.db) < std::fabs(b.db); });
  return most != parts.end() ? most->threshold : std::nullopt;
}

bool PaintedStroke::same(const PaintedStroke& o) const noexcept {
  return from == o.from && to == o.to && endless == o.endless &&
         std::equal(parts.begin(), parts.end(), o.parts.begin(), o.parts.end(), [](const Part& a, const Part& b) { return a.band == b.band; });
}

std::vector<PaintedStroke> paintedStrokes(const PaintEq& eq) {
  std::vector<PaintedStroke> out;
  for (const PaintBand& b : eq.bands)
    for (const Stretch& s : b.strokes ? stretches(b) : std::vector<Stretch>{}) {
      const auto t = static_cast<double>(s.loudest);
      const bool gains = bandTypeHasGain(b.type);
      PaintedStroke::Part part{b.id, b.frequency.at(t), b.q.at(t), gains ? 48.0 * s.peak : kCutStrokeDb, b.dynamic ? std::optional(b.threshold.at(t)) : std::nullopt, s.from, s.to};
      if (!gains) {  // (without its way in and out: from the first point where it is not open, or where it has waited for the line, to the last)
        // (Without a way, at a clip's edge or the song's beginning, a line has its ends on the stroke's own.)
        bool seen = false;
        float was = -1.0f;
        for (const Breakpoint& x : b.frequency.lane->points) {
          if (x.tick < s.from || (x.tick > s.to && !s.endless)) continue;
          if (bandOpen(b.type, x.value)) {
            if (seen && x.tick >= s.to && !s.endless) break;  // (what stands there after it is the beginning of the next one)
            seen = seen && x.tick > s.from;  // (what stood there before is the end of the stroke before it)
            continue;
          }
          if (!seen || (part.first > s.from && x.value == was && x.tick - s.from <= kPathEdge)) part.first = x.tick, seen = true;
          part.last = x.tick, was = x.value;
        }
      }
      const auto with = std::find_if(out.begin(), out.end(), [&](const PaintedStroke& o) {
        // (Two filters without a gain are one only as the two sides of a drawn Band Pass.)
        const PaintBand& other = *bandOf(eq, o.parts.front().band);
        if (bandTypeHasGain(other.type) != gains || (!gains && (o.parts.size() > 1 || other.type == b.type))) return false;
        return o.from == s.from && o.to == s.to && o.endless == s.endless && (o.parts.front().db < 0.0) == (part.db < 0.0) &&
               o.parts.front().threshold.has_value() == b.dynamic && sameHearing(bandOf(eq, o.parts.front().band)->hears, b.hears);
      });
      if (with != out.end()) with->parts.push_back(part);
      else out.push_back({s.from, s.to, s.endless, {part}});
    }
  for (PaintedStroke& s : out) std::sort(s.parts.begin(), s.parts.end(), [](const auto& a, const auto& b) { return a.hz < b.hz; });
  std::stable_sort(out.begin(), out.end(), [](const PaintedStroke& a, const PaintedStroke& b) { return a.from < b.from; });
  return out;
}

uint32_t strokeType(const PaintEq& eq, const PaintedStroke& s) noexcept {
  const PaintBand* b = s.parts.empty() ? nullptr : bandOf(eq, s.parts.front().band);
  if (b == nullptr) return 4;
  return !bandTypeHasGain(b->type) && s.parts.size() == 2 ? 2 : b->type;
}

std::vector<StrokeLane> strokeLanes(const Project& p, TrackId track) {
  std::vector<StrokeLane> out;
  for (const PaintEq& e : paintEqs(p, track))
    for (const PaintBand& b : e.bands)
      if (const std::optional<Acting> a = actingOf(b); b.strokes && a && a->param->lane) {
        StrokeLane& s = out.emplace_back(StrokeLane{a->param->lane->id, a->rest, {}});
        for (const PaintParam* x : {&b.frequency, &b.q, &b.gain, &b.threshold})
          if (x->lane && x->lane->id != s.lane) s.others.push_back(x->lane->id);
      }
  return out;
}

namespace {

constexpr double kWhole = 10.0;  // radii of the brush: strokesUnder

// How much of the two lies over each other, ticks (0: they do not, or only touch): the moments where both are at least kTogether of
// their own largest, at one frequency.
double together(const PaintEq& eq, const PaintedStroke& s, const BrushMask& mask) {
  constexpr double kTogether = 0.3, kReach = 1.5;  // kReach: half widths from a bell's middle to where that much of it is left
  constexpr int kMoments = 96;
  const double from = std::max(mask.from(), static_cast<double>(s.from)), to = std::min(mask.to(), static_cast<double>(s.to));
  if (!(to > from)) return 0.0;
  const auto least = static_cast<float>(std::exp(kTogether * std::fabs(mask.most()) * std::log(10.0) / 10.0));  // (the mask holds |H|²)
  int count = 0;
  for (int i = 0; i < kMoments; ++i) {
    const double tick = from + (to - from) * (i + 0.5) / kMoments;
    const std::span<const float> slice = mask.slice(std::clamp(static_cast<int>(std::lround((tick - mask.sliceTick(0)) / mask.step())), 0, mask.slices() - 1));
    const auto lies = [&](const PaintedStroke::Part& part) {
      const PaintBand& b = *bandOf(eq, part.band);
      if (std::fabs(b.gain.at(tick)) < kTogether * std::fabs(s.db())) return false;
      const double oct = std::log2(std::max(1.0, b.frequency.at(tick)) / BrushMask::kLowHz), reach = kReach * bellHalfWidth(b.q.at(tick));
      const int lo = std::max(0, static_cast<int>(std::ceil((oct - reach) / mask.rowStep()))), hi = std::min(mask.rows() - 1, static_cast<int>((oct + reach) / mask.rowStep()));
      return lo <= hi && *std::max_element(slice.begin() + lo, slice.begin() + hi + 1) >= least;
    };
    count += std::any_of(s.parts.begin(), s.parts.end(), lies) ? 1 : 0;
  }
  return (to - from) * count / kMoments;
}

BrushUnder bellOf(const PaintBand& b, Ticks from, Ticks to) {
  const auto control = [](const PaintParam& p) { return BrushUnder::Control{p.lane, p.position}; };
  return {b.id, control(b.frequency), control(b.q), control(b.gain), from, to};
}

// The bell of a band that has a stroke which goes on beyond `w`: all the band does there. None: one bell cannot be all of that (cuts and
// boosts, one without an end), or somebody set one of its strokes there by hand.
std::optional<BrushUnder> goesOn(const Project& p, const PaintBand& b, const BrushWindow& w) {
  BrushUnder out = bellOf(b, w.from, w.to);
  bool cut = false, boost = false;
  for (const Stretch& s : stretches(b)) {
    if ((s.to <= w.from && !s.endless) || s.from >= w.to) continue;
    if (s.endless || !asPainted(p, b, s.from, s.to)) return std::nullopt;
    (s.peak < 0.0 ? cut : boost) = true;
    out.before = out.before || s.from < w.from;
    out.after = out.after || s.to > w.to;
  }
  return cut && boost ? std::nullopt : std::optional(out);
}


// A band's part of `s` can be found anew by a fit of `mask`.
bool mayFit(const Project& p, const PaintBand& b, const BrushMask& mask, const PaintedStroke& s, bool dynamic) {
  return joins(b, dynamic) && brushFollows(mask, bellOf(b, s.from, s.to)) && asPainted(p, b, s.from, s.to);
}

// What the new stroke lies over and may become one with: those with the most in common first.
struct Over {
  double much = 0.0;
  PaintedStroke s;
};
std::vector<Over> liesOver(const Project& p, const PaintEq& eq, const BrushMask& mask, bool dynamic) {
  std::vector<Over> out;
  const BrushWindow mine = brushWindow(mask);
  for (PaintedStroke& s : paintedStrokes(eq)) {
    if (s.endless || s.to <= mine.from || s.from >= mine.to) continue;
    // (Each band by itself: one that was set by hand and one that lies on it, from the same tick to the same, are one stroke to look at.)
    std::erase_if(s.parts, [&](const PaintedStroke::Part& part) { return !mayFit(p, *bandOf(eq, part.band), mask, s, dynamic); });
    if (s.parts.empty()) continue;
    if (const double much = together(eq, s, mask); much > 0.0) out.push_back({much, std::move(s)});
  }
  std::stable_sort(out.begin(), out.end(), [](const Over& a, const Over& b) { return a.much > b.much; });
  return out;
}
// Of these as many as one fit can have; `left`: the others.
StrokesUnder pick(const Project& p, const PaintEq& eq, const BrushMask& mask, bool whole, std::vector<Over> all, std::vector<Over>* left) {
  StrokesUnder out;
  // Who paints in the same place again never ends where he did before. Strokes that do not go on much further than the new one are found
  // anew whole, or each time there would be bells of other ends on top of each other (a hundred strokes in a place: 3 or 4 bands, not 6 to
  // 12, and closer to what was painted).
  const BrushWindow mine = brushWindow(mask);
  const auto further = static_cast<Ticks>((whole ? kWhole : 1.0) * mask.brush().radiusTicks);
  Ticks from = mine.from, to = mine.to;
  for (const Over& o : all)
    if (o.s.from >= mine.from - further && o.s.to <= mine.to + further) from = std::min(from, o.s.from), to = std::max(to, o.s.to);
  const BrushWindow w = out.window = from < mine.from || to > mine.to ? brushWindow(mask, from, to) : mine;
  std::vector<BrushUnder> on;      // the bands that go on
  std::vector<PaintedStroke> gone;
  const auto isOn = [](const std::vector<BrushUnder>& bells, DeviceId band) { return std::any_of(bells.begin(), bells.end(), [&](const BrushUnder& u) { return u.band == band; }); };
  // What there is to fit: a band that goes on has in it whatever of the dissolved ones is in the same band.
  const auto bells = [&](const std::vector<BrushUnder>& goOn, const std::vector<PaintedStroke>& within) {
    std::vector<BrushUnder> fitted = goOn;
    for (const PaintedStroke& s : within)
      for (const PaintedStroke::Part& part : s.parts)
        if (!isOn(goOn, part.band)) fitted.push_back(bellOf(*bandOf(eq, part.band), s.from, s.to));
    return fitted;
  };
  for (Over& o : all) {
    const PaintedStroke& s = o.s;
    std::vector<BrushUnder> nextOn = on;
    std::vector<PaintedStroke> nextGone = gone;
    bool can = true;
    if (s.from >= w.from && s.to <= w.to) {
      nextGone.push_back(s);
    } else {
      for (const PaintedStroke::Part& part : s.parts) {
        if (isOn(nextOn, part.band)) continue;
        const std::optional<BrushUnder> u = goesOn(p, *bandOf(eq, part.band), w);
        can = can && u && brushFollows(mask, *u);
        if (can) nextOn.push_back(*u);
      }
    }
    if (!can || bells(nextOn, nextGone).size() > BrushFitJob::kMostUnder) {
      if (left != nullptr) left->push_back(std::move(o));
      continue;
    }
    on = std::move(nextOn), gone = std::move(nextGone);
  }
  out.bells = out.there = bells(on, gone);
  out.gone = std::move(gone);
  return out;
}

// VS.49, edit_eq_brush.h "FULL": the strokes there of two bands that can be one, the pairs that lose the least first.
std::vector<std::vector<Over>> toFold(const Project& p, const PaintEq& eq, const BrushMask& mask, bool dynamic) {
  constexpr size_t kMoments = 12, kPairs = 2;
  struct Can {
    std::vector<Over> strokes;
    std::array<double, kMoments> db{}, oct{}, half{};
  };
  const BrushWindow mine = brushWindow(mask);
  const std::vector<PaintedStroke> all = paintedStrokes(eq);
  std::vector<Can> can;
  for (const PaintBand& b : eq.bands) {
    if (!joins(b, dynamic)) continue;
    Can c;
    bool whole = true;  // (all it does there may be found anew)
    for (const PaintedStroke& s : all)
      for (const PaintedStroke::Part& part : s.parts) {
        if (part.band != b.id || (s.to <= mine.from && !s.endless) || s.from >= mine.to) continue;
        whole = whole && !s.endless && mayFit(p, b, mask, s, dynamic);
        c.strokes.push_back({1.0, {s.from, s.to, s.endless, {part}}});
      }
    if (!whole || c.strokes.empty()) continue;
    for (size_t i = 0; i < kMoments; ++i) {
      const double tick = static_cast<double>(mine.from) + static_cast<double>(mine.to - mine.from) * (static_cast<double>(i) + 0.5) / kMoments;
      c.db[i] = b.gain.at(tick), c.oct[i] = std::log2(std::max(1.0, b.frequency.at(tick))), c.half[i] = bellHalfWidth(b.q.at(tick));
    }
    can.push_back(std::move(c));
  }
  // What one bell instead of two is off by, about, dB, at the worst moment: nothing of two in one place, the weaker one of two that have nothing in common.
  const auto loss = [&](const Can& a, const Can& b) {
    double out = 0.0;
    for (size_t i = 0; i < kMoments; ++i) {
      const double less = std::min(std::fabs(a.db[i]), std::fabs(b.db[i])), apart = std::fabs(a.oct[i] - b.oct[i]) / (a.half[i] + b.half[i]);
      const bool alike = (a.db[i] < 0.0) == (b.db[i] < 0.0);
      out = std::max(out, alike ? less * std::min(1.0, apart) + std::max(0.0, std::fabs(a.db[i] + b.db[i]) - 24.0) * std::max(0.0, 1.0 - apart) : less);
    }
    return out;
  };
  struct Pair {
    double loss;
    size_t a, b;
  };
  std::vector<Pair> best;
  for (size_t a = 0; a < can.size(); ++a)
    for (size_t b = a + 1; b < can.size(); ++b) {
      if (can[a].strokes.size() + can[b].strokes.size() > BrushFitJob::kMostUnder) continue;
      const Pair is{loss(can[a], can[b]), a, b};
      best.insert(std::upper_bound(best.begin(), best.end(), is, [](const Pair& x, const Pair& y) { return x.loss < y.loss; }), is);
      if (best.size() > kPairs) best.pop_back();
    }
  std::vector<std::vector<Over>> out;
  for (const Pair& is : best) {
    std::vector<Over>& both = out.emplace_back(can[is.a].strokes);
    both.insert(both.end(), can[is.b].strokes.begin(), can[is.b].strokes.end());
  }
  return out;
}

}  // namespace

bool strokesToAddTo(const Project& p, const PaintEq& eq, Ticks from, Ticks to, bool dynamic) {
  return std::any_of(eq.bands.begin(), eq.bands.end(), [&](const PaintBand& b) {
    if (!joins(b, dynamic)) return false;
    const std::vector<Stretch> all = stretches(b);
    return std::any_of(all.begin(), all.end(), [&](const Stretch& s) { return !s.endless && s.from < to && s.to > from && asPainted(p, b, s.from, s.to); });
  });
}

StrokesUnder strokesUnder(const Project& p, const PaintEq& eq, const BrushMask& mask, bool dynamic, bool whole) {
  return mask.empty() ? StrokesUnder{} : pick(p, eq, mask, whole, liesOver(p, eq, mask, dynamic), nullptr);
}
StrokesUnder strokesUnder(const Project& p, const PaintEq& eq, const BrushMask& mask, std::span<const PaintedStroke> those, std::span<const double> much, bool dynamic, bool whole) {
  std::vector<Over> all;
  for (size_t i = 0; i < those.size(); ++i) {
    Over o{much[i], those[i]};
    std::erase_if(o.s.parts, [&](const PaintedStroke::Part& part) { return !mayFit(p, *bandOf(eq, part.band), mask, o.s, dynamic); });
    if (!o.s.endless && !o.s.parts.empty()) all.push_back(std::move(o));
  }
  std::stable_sort(all.begin(), all.end(), [](const Over& a, const Over& b) { return a.much > b.much; });
  return mask.empty() || all.empty() ? StrokesUnder{} : pick(p, eq, mask, whole, std::move(all), nullptr);
}

StrokeFitJob::StrokeFitJob(const Project& p, const std::optional<PaintEq>& eq, const BrushMask& mask, bool dynamic, BrushRest rest, int quick)
    : mask_(&mask), rest_(std::move(rest)), quick_(quick) {
  if (mask.empty()) return;
  std::vector<BrushUnder> there;
  const auto way = [&](StrokesUnder under) {
    there.insert(there.end(), under.there.begin(), under.there.end());
    const uint32_t bands = strokeRoom(eq, under.window.from, under.window.to, dynamic, under.gone);
    // (Without a band for what is taken up there, and none that goes on, nothing would be left of it.)
    if (bands == 0 && std::none_of(under.bells.begin(), under.bells.end(), [](const BrushUnder& u) { return u.before || u.after; })) return false;
    ways_.push_back({std::move(under), bands});
    return true;
  };
  if (eq) {
    const std::vector<Over> all = liesOver(p, *eq, mask, dynamic);
    std::vector<Over> left;
    if (!all.empty() && !way(pick(p, *eq, mask, quick == 0, all, &left)) && quick > 0) (void)way(pick(p, *eq, mask, true, all, nullptr));  // (more of it gone: more room)
    if (!left.empty() && quick == 0) (void)way(pick(p, *eq, mask, true, std::move(left), nullptr));
  }
  StrokesUnder none;
  none.window = brushWindow(mask);
  if (!way(std::move(none)) && eq) {
    folds_ = ways_.size();
    for (std::vector<Over>& two : toFold(p, *eq, mask, dynamic)) (void)way(pick(p, *eq, mask, true, std::move(two), nullptr));
  }
  for (Way& w : ways_) w.under.there = there;
}
bool StrokeFitJob::step(double ms) {
  using Clock = std::chrono::steady_clock;
  constexpr double kClearly = 0.7;  // … better: it leaves more strokes there than one
  const auto begun = Clock::now();
  const auto left = [&] { return ms - std::chrono::duration<double, std::milli>(Clock::now() - begun).count(); };
  while (way_ < ways_.size()) {
    if (!job_) {
      const Way& w = ways_[way_];
      BrushFitOptions options;
      options.maxBands = w.bands, options.window = w.under.window, options.quick = quick_;
      job_.emplace(*mask_, options, w.under.bells, rest_);
    }
    if (!job_->step(std::max(0.0, left()))) return false;
    BrushFit f = job_->take();
    job_.reset();
    const bool poor = f.poor;
    if (!fit_ || f.heardDb < kClearly * fit_->heardDb) fit_ = std::move(f), best_ = way_;
    way_ = poor ? way_ + 1 : ways_.size();
    if (way_ < ways_.size() && !(left() > 0.0)) return false;
  }
  return true;
}

uint32_t strokeRoom(const std::optional<PaintEq>& eq, Ticks from, Ticks to, bool dynamic, std::span<const PaintedStroke> gone) {
  if (!eq) return kMaxBandsPerChain;
  const std::vector<Free> open = freeBands(*eq, from, to, gone);
  return static_cast<uint32_t>(std::count_if(open.begin(), open.end(), [&](const Free& f) { return suits(*f.band, {dynamic}); })) + kMaxBandsPerChain - static_cast<uint32_t>(std::min<size_t>(eq->bands.size(), kMaxBandsPerChain));
}
std::vector<LiveBells::Band> liveBands(const std::optional<PaintEq>& eq, Ticks at, bool dynamic) {
  std::vector<LiveBells::Band> out;
  for (const Free& f : eq ? freeBands(*eq, at, at) : std::vector<Free>{})
    if (suits(*f.band, {dynamic}) && hasLanes(*f.band)) out.push_back({f.band->id, f.before, f.after.value_or(LiveBells::kNoEnd)});
  // (An EQ has its bands by frequency: a new one can lie before those that were there.)
  std::stable_partition(out.begin(), out.end(), [](const LiveBells::Band& b) { return b.from > 0 || b.to != LiveBells::kNoEnd; });
  return out;
}
std::string noStrokeRoom(const std::optional<PaintEq>& eq, Ticks from, Ticks to, bool dynamic) {
  return noRoom(eq ? freeBands(*eq, from, to) : std::vector<Free>{}, {dynamic});
}

namespace {
// What a filter of any other kind than a Bell does at `hz`.
double filterDb(const PaintBand& b, double at, double q, double db, double hz) noexcept {
  constexpr double kRate = 192000.0;  // (the analog one: any rate that is high enough)
  const dsp::SvfParams p{static_cast<dsp::SvfMode>(b.type), dsp::SvfPrewarp::Matched, b.stages, at, q, db, kRate};
  return std::max(-120.0, 10.0 * std::log10(std::max(1e-12, std::norm(dsp::svfAnalogResponse(p, 6.283185307179586 * hz / kRate)))));
}
}  // namespace

double strokeDb(const PaintEq& eq, const PaintedStroke& s, double tick, double hz, double octaves, double gain) noexcept {
  if (!s.covers(tick)) return 0.0;
  double sum = 0.0;
  for (const PaintedStroke::Part& p : s.parts)
    if (const PaintBand* b = bandOf(eq, p.band)) {
      const bool gains = bandTypeHasGain(b->type);
      const double db = gains ? b->gain.at(tick) * gain : 0.0, at = b->frequency.at(tick) * std::exp2(octaves);
      if (gains ? db == 0.0 || !(at > 0.0) : bandOpen(b->type, b->frequency.positionAt(tick))) continue;
      sum += b->type == 4 ? bellDb(at, b->q.at(tick), db, hz) : filterDb(*b, at, b->q.at(tick), db, hz);
    }
  return sum;
}

const PaintedStroke* strokeAt(const PaintEq& eq, std::span<const PaintedStroke> strokes, double tick, double hz) noexcept {
  // VS.42: a filter or a shelf acts far beyond its line, over whatever lies there: on its line it is meant, then a bell, then what it takes away,
  // then a Band Pass on the line between its two sides (not anywhere between them: that can be nearly all of the picture).
  constexpr double kOnLine = 1.0 / 6.0;  // octaves
  const PaintedStroke *best = nullptr, *line = nullptr, *area = nullptr, *between = nullptr;
  double most = 0.0, much = 0.0, near = kOnLine, nearMiddle = kOnLine;
  for (const PaintedStroke& s : strokes) {
    if (!s.covers(tick)) continue;
    const PaintBand* const b = s.parts.empty() ? nullptr : bandOf(eq, s.parts.front().band);
    const bool wide = b != nullptr && b->type != 4;
    if (wide) {
      double offs = 0.0;
      uint32_t sides = 0;
      for (const PaintedStroke::Part& p : s.parts)
        if (const PaintBand* x = bandOf(eq, p.band); x != nullptr && tick >= static_cast<double>(p.first) && (s.endless || tick <= static_cast<double>(p.last))) {
          const double off = std::log2(std::max(1e-3, x->frequency.at(tick)) / hz);
          offs += off, ++sides;
          if (std::fabs(off) < near) near = std::fabs(off), line = &s;
        }
      if (const double off = 0.5 * std::fabs(offs); sides == 2 && off < nearMiddle && strokeType(eq, s) == 2) nearMiddle = off, between = &s;
    }
    const double db = std::fabs(strokeDb(eq, s, tick, hz));
    if (db < std::fabs(s.db()) / 3.0) continue;
    if (double& than = wide ? much : most; db > than) than = db, (wide ? area : best) = &s;
  }
  return line != nullptr ? line : best != nullptr ? best : area != nullptr ? area : between;
}

namespace ops {

using namespace detail;

namespace {

constexpr std::string_view kNoGain = "A High Pass, a Low Pass and a Band Pass have no strength: they take away what they do not let through.";

struct Shift {
  Ticks by = 0;
  double octaves = 0.0;
};

const AutomationLane* laneAt(const Project& p, TrackId track, const PaintParam& param) {
  if (!param.lane) return nullptr;
  const Track* t = findTrackPtr(p, track);
  return t != nullptr ? findLane(*t, param.lane->id) : nullptr;
}

// The control over [from, to], `s` applied: one point when it stands still. `opens`: of a filter without a gain, whose stroke is its Frequency:
// where it is open it stays so, and everything else stays within what can be heard.
Result<std::vector<Breakpoint>> cut(const PaintParam& param, Ticks from, Ticks to, IdSource& ids, const Shift& s, bool frequency, std::optional<uint32_t> opens = {}) {
  Points pts;
  if (param.lane) pts = envSlice(param.lane->points, from, to, ids, true);
  if (pts.empty()) pts.push_back({from, static_cast<float>(param.position), 0.0f, {}});
  for (Breakpoint& b : pts) {
    b.tick += s.by;
    if (!frequency || s.octaves == 0.0 || (opens && bandOpen(*opens, b.value))) continue;
    const double hz = paintUnits(BandRole::Frequency, b.value) * std::exp2(s.octaves);
    b.value = static_cast<float>(paintPosition(BandRole::Frequency, opens ? std::clamp(hz, kPathLowHz, kPathHighHz) : hz));
  }
  if (!opens && std::all_of(pts.begin(), pts.end(), [&](const Breakpoint& b) { return b.value == pts.front().value; })) {
    pts.resize(1);
    pts.front().curve = 0.0f;
  }
  return pts;
}

// `points` in place of a lane's [from, to]; endless: of everything from `from` on. (Not drawAutomation: it keeps every
// point on the last tick, and a stroke cut off by a clip's end has its old gain there.) `firstNew`: simplify().
Points rewritten(const Points& lane, Ticks from, Ticks to, bool endless, std::vector<Breakpoint> points, IdSource& ids, uint32_t firstNew) {
  Points all = envBefore(lane, from, ids, true);
  for (Breakpoint& b : points) b.id = ids.breakpoint();
  append(all, points);
  if (!endless) {
    Points rest = envFrom(lane, to, ids);
    while (rest.size() > 1 && rest[1].tick == to) rest.erase(rest.begin());
    append(all, rest);
  }
  simplify(all, firstNew, ids);
  return all;
}
Status rewriteStroke(Steps& k, IdSource& ids, TrackId track, LaneId lane, Ticks from, Ticks to, bool endless, std::vector<Breakpoint> points) {
  const Track* t = findTrackPtr(k.doc(), track);
  const AutomationLane* l = t != nullptr ? findLane(*t, lane) : nullptr;
  if (l == nullptr) return notFound("lane not found");
  Batch b;
  emitLaneDiff(b, track, *l, rewritten(l->points, from, to, endless, std::move(points), ids, ids.peek()));
  return k.addAll(b.commands);
}

// Its bands are at rest over the stroke. Fresh reads of k.doc().
Status silence(Steps& k, IdSource& ids, const PaintTarget& target, const PaintedStroke& s) {
  const std::optional<PaintEq> eq = paintEq(k.doc(), target);
  if (!eq) return notFound("the paint EQ is gone");
  for (const PaintedStroke::Part& part : s.parts) {
    const PaintBand* b = bandOf(*eq, part.band);
    const std::optional<Acting> acting = b != nullptr ? actingOf(*b) : std::nullopt;
    const AutomationLane* l = acting ? laneAt(k.doc(), target.track, *acting->param) : nullptr;
    if (l == nullptr) return notFound("the stroke is gone");
    std::vector<Breakpoint> zero{{s.from, acting->rest, 0.0f, {}}};
    if (!s.endless) zero.push_back({s.to, acting->rest, 0.0f, {}});
    PQ_DOC_TRY(rewriteStroke(k, ids, target.track, l->id, s.from, s.to, s.endless, std::move(zero)));
  }
  return ok();
}

// The stroke as `p` has it now.
Result<PaintedStroke> find(const Project& p, const PaintTarget& target, const PaintedStroke& s) {
  if (const std::optional<PaintEq> eq = paintEq(p, target))
    for (PaintedStroke& o : paintedStrokes(*eq))
      if (o.same(s)) return std::move(o);
  return notFound("the stroke is gone");
}
// These bands of it (StrokesUnder::gone) are in `p` as they were.
bool holds(const Project& p, const PaintTarget& target, const PaintedStroke& s) {
  const std::optional<PaintEq> eq = paintEq(p, target);
  const std::vector<PaintedStroke> all = eq ? paintedStrokes(*eq) : std::vector<PaintedStroke>{};
  return std::any_of(all.begin(), all.end(), [&](const PaintedStroke& o) {
    return o.from == s.from && o.to == s.to && o.endless == s.endless && std::all_of(s.parts.begin(), s.parts.end(), [&](const PaintedStroke::Part& part) {
             return std::any_of(o.parts.begin(), o.parts.end(), [&](const PaintedStroke::Part& x) { return x.band == part.band; });
           });
  });
}

// One band's part of a stroke; a threshold: of a dynamic one; no gain: a filter without one, open at both ends of its frequency. `own` (its band as it was): it is moved; the ratio, attack and release are those
// that have automation there.
struct Part : BrushTrack {
  std::vector<Breakpoint> threshold, ratio, attack, release;
  uint32_t type = 4, stages = 1;
  const PaintBand* own = nullptr;
  DeviceId again;  // VS.16: the band that has what it was made of: it stays there, so that nodes and lanes do not change places with each pass
};

StrokeNeed needsOf(std::span<const Free> open, const Need& need, uint32_t want) {
  StrokeNeed out;
  for (const bool ready : {true, false})
    for (const Free& f : open)
      if (want > 0 && suits(*f.band, need) && hasLanes(*f.band) == ready) {
        --want;
        if (!ready) out.lanes.push_back(f.band->id);
      }
  out.bands = want;
  return out;
}

constexpr double kSameKnob = 1e-4;  // of the knob's travel: 0.1 % of a frequency

// Each of `tracks` (all from `from` to `to`) into a band that is free all the while. Adds the bands to `used`.
Status place(Steps& k, IdSource& ids, const PaintTarget& target, std::span<const Part> tracks, Ticks from, Ticks to, std::vector<DeviceId>& used, DeviceId& eqId) {
  const std::optional<PaintEq> eq = paintEq(k.doc(), target);
  std::vector<Free> open = eq ? freeBands(*eq, from, to) : std::vector<Free>{};
  constexpr int kClose = 32;
  const auto stands = [](const PaintParam& at, const std::vector<Breakpoint>& want) {
    return !at.lane && want.size() == 1 && std::fabs(at.position - want.front().value) < kSameKnob;
  };
  // The only stroke of its band: the knob, so that turning it in the strip makes no lane, and there is nothing to compile.
  const auto turns = [](const Free& f, const PaintParam& at, const std::vector<Breakpoint>& want) { return f.before == 0 && !f.after && !at.lane && want.size() == 1; };
  const size_t have = eq ? eq->bands.size() : 0;
  size_t fresh = 0;
  std::vector<PaintBandEdit> edits;
  for (size_t n = 0; n < tracks.size(); ++n) {
    const Part& t = tracks[n];
    const bool dynamic = !t.threshold.empty();
    const Need need{dynamic, t.type, t.own, t.stages};
    const std::optional<float> opensAt = bandTypeOpenAt(t.type);  // (its stroke is its frequency)
    if (t.frequency.empty() || t.q.empty() || (opensAt ? t.frequency : t.gain).size() < 2) return invalid("a stroke without lanes");
    // What it takes: its own band, else the one that needs the fewest lanes made; of several the one with the least time to
    // spare, so that long stretches stay free for long strokes, but not less than the frequency needs to get there.
    const auto cost = [&](const Free& f) {
      if (t.own != nullptr && f.band->id == t.own->id) return std::pair{-1, 0.0};
      int c = 0;
      for (const auto& [at, want] : {std::pair{&f.band->frequency, &t.frequency}, std::pair{&f.band->q, &t.q}, std::pair{&f.band->threshold, &t.threshold}})
        c += want->empty() || stands(*at, *want) ? 0 : at->lane || turns(f, *at, *want) ? 1 : 8;
      // Right after or before another stroke its gain has not reached 0 dB yet when the frequency has to move: the bell would sweep over
      // what lies between them. While there are bands to add one is added.
      const bool jumps = c != 0 && ((f.before > 0 && from - f.before < kBrushGap) || (f.after && *f.after - to < kBrushGap));
      if (jumps) c += kClose;
      if (std::any_of(tracks.begin(), tracks.end(), [&](const Part& o) { return o.own != nullptr && o.own->id == f.band->id; })) c += 2 * kClose;  // (another part's own: last)
      if (t.again.valid() && f.band->id == t.again && !jumps) return std::pair{-1, 0.0};
      if (std::any_of(tracks.begin(), tracks.end(), [&](const Part& o) { return o.again.valid() && o.again == f.band->id; })) c += 16;
      const auto before = static_cast<double>(from - f.before), after = f.after ? static_cast<double>(*f.after - to) : 1e15;
      const bool tight = std::min(f.before > 0 ? before : 1e15, after) < 2.0 * static_cast<double>(kBrushLead);
      return std::pair{c, before + after + (tight ? 1e16 : 0.0)};
    };
    auto best = open.end();
    for (auto f = open.begin(); f != open.end(); ++f)
      if (suits(*f->band, need) && (best == open.end() || cost(*f) < cost(*best))) best = f;
    if (best != open.end() && cost(*best).first >= kClose && have + fresh < kMaxBandsPerChain) best = open.end();
    PaintBandEdit e;
    PaintStretch s;
    s.gain = t.gain;
    // Frequency and Q stand a little before the gain moves, and as long after it: the gain's own way to 0 takes a moment too.
    const auto held = [&](const std::vector<Breakpoint>& want, Ticks before, std::optional<Ticks> after) {
      const Ticks lead = std::min(kBrushLead, (from - before) / 2), tail = after ? std::min(kBrushLead, (*after - to) / 2) : kBrushLead;
      std::vector<Breakpoint> out = want;
      if (from - lead < out.front().tick) out.insert(out.begin(), Breakpoint{from - lead, out.front().value, 0.0f, {}});
      out.back().curve = 0.0f;
      out.push_back(Breakpoint{to + tail, out.back().value, 0.0f, {}});
      return out;
    };
    Ticks gapBefore = 0;
    std::optional<Ticks> gapAfter;
    if (best == open.end()) {
      if (have + ++fresh > kMaxBandsPerChain) return invalid(noRoom(open, need));
      if (t.own != nullptr) e.like = t.own->id;
      else e.type = t.type, e.stages = t.stages, e.dynamic = dynamic;
      e.strokes = true;
      e.gainDb = 0.0;
      const auto loudest = std::max_element(t.gain.begin(), t.gain.end(), [](const Breakpoint& a, const Breakpoint& b) { return std::fabs(away(a.value)) < std::fabs(away(b.value)); });
      const auto at = [&](const std::vector<Breakpoint>& p) { return evalAutomation(std::span<const Breakpoint>(p), static_cast<double>(opensAt ? p.front().tick : loudest->tick)); };
      e.hz = paintUnits(BandRole::Frequency, opensAt ? static_cast<double>(*opensAt) : at(t.frequency));
      e.q = paintUnits(BandRole::Q, at(t.q));
      if (opensAt) s.frequency = t.frequency;
      else if (t.frequency.size() > 1) s.frequency = held(t.frequency, 0, {});
      if (t.q.size() > 1) s.q = held(t.q, 0, {});
      if (dynamic) e.thresholdDb = paintUnits(BandRole::Threshold, at(t.threshold));
      if (t.threshold.size() > 1) s.threshold = held(t.threshold, 0, {});
    } else {
      const Free f = *best;
      gapBefore = f.before, gapAfter = f.after;
      open.erase(best);
      e.band = f.band->id;
      const auto stand = [&](BandRole role, const PaintParam& at, const std::vector<Breakpoint>& want, std::optional<double>& knob, std::vector<Breakpoint>& lane) {
        if (stands(at, want)) return;
        if (turns(f, at, want)) knob = paintUnits(role, want.front().value);
        else lane = held(want, f.before, f.after);
      };
      if (opensAt) s.frequency = t.frequency;
      else stand(BandRole::Frequency, f.band->frequency, t.frequency, e.hz, s.frequency);
      stand(BandRole::Q, f.band->q, t.q, e.q, s.q);
      if (dynamic) stand(BandRole::Threshold, f.band->threshold, t.threshold, e.thresholdDb, s.threshold);
    }
    for (const auto& [want, into] : {std::pair{&t.ratio, &s.ratio}, std::pair{&t.attack, &s.attack}, std::pair{&t.release, &s.release}})
      if (!want->empty()) *into = held(*want, gapBefore, gapAfter);  // (its own band, or a copy of it: they have the lanes)
    e.stretches.push_back(std::move(s));
    edits.push_back(std::move(e));
  }
  const EditResult made = paintBandsThere(k.doc(), ids, target, edits, "Paint EQ");
  PQ_DOC_TRY(k.add(made));
  if (made->devices.empty()) return ok();
  eqId = made->devices.front();
  used.insert(used.end(), made->devices.begin() + 1, made->devices.end());
  return ok();
}

// VS.41: where a band's gain is 0 dB nothing is heard, so of the lanes that say where it stands the points there that are far from both strokes
// beside it go. They stand still in between: a way from one to the other would be worked out for nothing. (Only where `from` … `to` is.)
Status tidy(Steps& k, IdSource& ids, const PaintTarget& target, std::span<const DeviceId> bands, Ticks from, Ticks to) {
  const std::optional<PaintEq> eq = paintEq(k.doc(), target);
  Batch out;
  for (const DeviceId id : bands) {
    const PaintBand* b = eq ? bandOf(*eq, id) : nullptr;
    const std::vector<Stretch> all = b != nullptr ? stretches(*b) : std::vector<Stretch>{};
    if (all.empty()) continue;
    for (const PaintParam* p : {&b->frequency, &b->q, &b->threshold}) {
      if (!p->lane || (p == &b->threshold && !b->dynamic)) continue;
      const uint32_t firstNew = ids.peek();
      Points now = p->lane->points;
      bool other = false;
      for (size_t i = 0; i <= all.size(); ++i) {
        const bool first = i == 0, last = i == all.size();
        if (!first && all[i - 1].endless) break;
        const Ticks a = first ? 0 : all[i - 1].to, z = last ? std::numeric_limits<Ticks>::max() : all[i].from;
        if (a >= to || z <= from) continue;
        const Ticks lead = first || last ? kBrushLead : std::min(kBrushLead, (z - a) / 2), x = first ? 0 : a + lead, y = last ? z : z - lead;
        if (y <= x) continue;
        const auto lo = first ? now.begin() : std::upper_bound(now.begin(), now.end(), x, [](Ticks t, const Breakpoint& q) { return t < q.tick; });
        const auto hi = last ? now.end() : std::lower_bound(lo, now.end(), y, [](const Breakpoint& q, Ticks t) { return q.tick < t; });
        const auto at = [&](Ticks t) { return static_cast<float>(p->positionAt(static_cast<double>(t))); };  // (what is written keeps the ends)
        const float v = first ? at(y) : at(x), w = last ? v : at(y);
        // (With one point there at the most, and that where the lane stands anyway, it is as it should be.)
        if (v == w && hi - lo <= 1 && std::all_of(lo, hi, [&](const Breakpoint& q) { return q.value == v; })) continue;
        std::vector<Breakpoint> still{{x, v, 0.0f, {}}};
        if (!last) still.push_back({y, v, 0.0f, {}});
        if (w != v) still.push_back({y, w, 0.0f, {}});
        now = rewritten(now, x, last ? x : y, last, std::move(still), ids, firstNew);
        other = true;
      }
      if (other) emitLaneDiff(out, target.track, *p->lane, std::move(now));
    }
  }
  return k.addAll(out.commands);
}

}  // namespace

Status detail::sweepStrokes(Steps& k, IdSource& ids, const PaintTarget& target, std::span<const PaintedStroke::Part> parts) {
  for (const PaintedStroke::Part& part : parts) {
    const std::optional<PaintEq> eq = paintEq(k.doc(), target);
    const PaintBand* b = eq ? bandOf(*eq, part.band) : nullptr;
    if (b == nullptr || b->moved || !stretches(*b).empty() || !rests(*b)) continue;
    PQ_DOC_TRY(k.add(removeBand(k.doc(), ids, b->id)));
  }
  return ok();
}

Status detail::markStrokes(Steps& k, const Project& p, const PaintTarget& target, bool painted) {
  const std::optional<PaintEq> was = paintEq(p, target), is = paintEq(k.doc(), target);
  if (!is) return ok();
  std::vector<SetDeviceSetting> marks;
  std::vector<PaintEq> apart;  // the track's EQs in `p`, for a band that this edit put into this one from another (VS.46): it is no new one
  for (const PaintBand& b : is->bands) {
    if (!b.strokes) continue;
    const PaintBand* old = was ? bandOf(*was, b.id) : nullptr;
    if (old == nullptr && findDevice(p, b.id).device != nullptr) {
      if (apart.empty()) apart = paintEqs(p, target.track);
      for (const PaintEq& e : apart)
        if (old == nullptr) old = bandOf(e, b.id);
    }
    const auto same = [](const PaintParam& x, const PaintParam& y) { return x.lane == y.lane && x.position == y.position; };
    if (old != nullptr && same(b.gain, old->gain) && same(b.frequency, old->frequency) && same(b.q, old->q) && same(b.threshold, old->threshold)) continue;
    const std::vector<Stretch> before = old != nullptr ? stretches(*old) : std::vector<Stretch>{};
    const Device& d = *findDevice(k.doc(), b.id).device;
    const Device* dWas = old != nullptr ? findDevice(p, b.id).device : nullptr;
    std::vector<std::string> now;
    for (const Stretch& s : stretches(b)) {
      if (s.endless) continue;
      std::string m = markOf(b, s.from, s.to);
      const bool others = std::any_of(before.begin(), before.end(), [&](const Stretch& o) { return o.from < s.to && o.to > s.from && !pq::doc::asPainted(dWas, *old, o.from, o.to); });
      if (d.setting(m) != nullptr || (painted && !others)) now.push_back(std::move(m));
    }
    for (const DeviceValue& v : d.settings)
      if (strokeMarkSetting(v.name) && std::find(now.begin(), now.end(), v.name) == now.end()) marks.push_back({b.id, v.name, std::nullopt});
    for (std::string& m : now)
      if (d.setting(m) == nullptr) marks.push_back({b.id, std::move(m), 1.0});
  }
  for (SetDeviceSetting& m : marks) PQ_DOC_TRY(k.add(std::move(m)));
  return ok();
}
namespace {
// `s` as it is in `p` is as painted.
bool asPainted(const Project& p, const PaintTarget& target, const PaintedStroke& s) {
  const std::optional<PaintEq> eq = paintEq(p, target);
  return eq && !s.endless && std::all_of(s.parts.begin(), s.parts.end(), [&](const PaintedStroke::Part& part) {
    const PaintBand* b = bandOf(*eq, part.band);
    return b != nullptr && pq::doc::asPainted(p, *b, s.from, s.to);
  });
}

EditResult finish(Steps& k, std::string label, std::vector<DeviceId> devices) {
  Edit out = makeEdit(std::move(label));
  out.devices = std::move(devices);
  batchOf(out).commands = std::move(k.commands);
  return out;
}

std::vector<Breakpoint> flat(double thresholdDb, Ticks at) {
  return {{at, static_cast<float>(paintPosition(BandRole::Threshold, thresholdDb)), 0.0f, {}}};
}

// `s` (which has an end) once more: shifted, and with other thresholds when `thresholds` says so (one a part; an empty span: static).
// Static turned dynamic, or dynamic static, it is a new one of its Type: the strip says what the bands of such a one are like.
// `stages`: with another slope, in bands as the brush makes them. `used`: the EQ, then its bands.
Status layAgain(Steps& k, IdSource& ids, const PaintTarget& target, const PaintedStroke& s, const Shift& by, const std::optional<std::span<const double>>& thresholds,
                std::vector<DeviceId>& used, std::optional<uint32_t> stages = {}) {
  const std::optional<PaintEq> eq = paintEq(k.doc(), target);
  std::vector<Part> tracks;
  for (const PaintedStroke::Part& part : s.parts) {
    const PaintBand& b = *bandOf(*eq, part.band);
    Part t;
    const std::optional<float> open = bandTypeOpenAt(b.type);
    Result<std::vector<Breakpoint>> f = cut(b.frequency, s.from, s.to, ids, by, true, open ? std::optional(b.type) : std::nullopt), q = cut(b.q, s.from, s.to, ids, by, false);
    if (!f || !q) return invalid("the stroke cannot be read");
    t.frequency = std::move(*f);
    t.q = std::move(*q);
    if (thresholds) {
      if (!thresholds->empty()) t.threshold = flat((*thresholds)[tracks.size()], s.from + by.by);
    } else if (b.dynamic) {
      Result<std::vector<Breakpoint>> over = cut(b.threshold, s.from, s.to, ids, by, false);
      if (!over) return over.error();
      t.threshold = std::move(*over);
    }
    t.type = b.type, t.stages = stages.value_or(b.stages);
    if (b.dynamic == !t.threshold.empty() && t.stages == b.stages) t.own = &b;
    if (t.own != nullptr && b.dynamic && by.by != 0)
      for (const auto& [param, points] : {std::pair{&b.ratio, &t.ratio}, std::pair{&b.attack, &t.attack}, std::pair{&b.release, &t.release}}) {
        if (!param->lane) continue;
        Result<std::vector<Breakpoint>> along = cut(*param, s.from, s.to, ids, by, false);
        if (!along) return along.error();
        *points = std::move(*along);
      }
    std::vector<Breakpoint>& acting = open ? t.frequency : t.gain;
    if (!open) {
      acting = envSlice(b.gain.lane->points, s.from, s.to, ids, true);
      for (Breakpoint& g : acting) g.tick += by.by;
    }
    // (Cut at a crossing or a jump: its own ends are zeros.)
    const auto atRest = [&](float value) { return open ? bandOpen(b.type, value) : isZero(away(value)); };
    const float rest = open.value_or(kStrokeRest);
    if (!atRest(acting.front().value)) acting.insert(acting.begin(), Breakpoint{acting.front().tick, rest, 0.0f, {}});
    if (!atRest(acting.back().value)) acting.push_back(Breakpoint{acting.back().tick, rest, 0.0f, {}});
    tracks.push_back(std::move(t));
  }
  PQ_DOC_TRY(silence(k, ids, target, s));
  PQ_DOC_TRY(place(k, ids, target, tracks, s.from + by.by, s.to + by.by, used, used.front()));
  return sweepStrokes(k, ids, target, s.parts);
}

// Frequency and Q of a band that goes on in a fit; a threshold that is automated goes along with what is longer now than it was.
PaintBandEdit goingOn(const PaintBand& b, const BrushTrack& t, const BrushWindow& w) {
  Ticks before = 0;
  std::optional<Ticks> after;
  std::vector<Stretch> within;
  for (const Stretch& s : stretches(b)) {
    if (s.to <= w.from) before = std::max(before, s.to);
    else if (s.from >= w.to) after = after ? std::min(*after, s.from) : s.from;
    else within.push_back(s);
  }
  // Where it does not go on it stands before its gain moves, and as long after it (place).
  const Ticks from = t.before ? w.from : w.from - std::min(kBrushLead, (w.from - before) / 2), to = t.after ? w.to : w.to + (after ? std::min(kBrushLead, (*after - w.to) / 2) : kBrushLead);
  const auto held = [&](std::vector<Breakpoint> out) {
    if (from < out.front().tick) out.insert(out.begin(), Breakpoint{from, out.front().value, 0.0f, {}});
    out.back().curve = 0.0f;
    if (to > out.back().tick) out.push_back(Breakpoint{to, out.back().value, 0.0f, {}});
    return out;
  };
  PaintBandEdit out;
  out.band = b.id;
  PaintStretch s;
  for (const auto& [at, want, into] : {std::tuple{&b.frequency, &t.frequency, &s.frequency}, std::tuple{&b.q, &t.q, &s.q}})
    if (at->lane || want->size() > 1 || want->front().value != static_cast<float>(at->position)) *into = held(*want);
  if (b.dynamic && b.threshold.lane && within.size() == 1 && t.before != t.after) {
    const Ticks edge = t.before ? within.front().to : within.front().from;
    const auto value = static_cast<float>(b.threshold.positionAt(static_cast<double>(within.front().loudest)));
    const Ticks a = t.before ? std::max(edge, w.from) : from, z = t.before ? to : std::min(edge, w.to);
    if (z > a) s.threshold = {{a, value, 0.0f, {}}, {z, value, 0.0f, {}}};
  }
  out.stretches.push_back(std::move(s));
  return out;
}

// The threshold of what did the most where `t` does the most, if that lies over it.
std::optional<double> thresholdThere(const PaintEq& eq, std::span<const BrushUnder> under, const BrushTrack& t) {
  const auto loudest = std::max_element(t.gain.begin(), t.gain.end(), [](const Breakpoint& a, const Breakpoint& b) { return std::fabs(away(a.value)) < std::fabs(away(b.value)); });
  const auto tick = static_cast<double>(loudest->tick);
  const double hz = paintUnits(BandRole::Frequency, evalAutomation(std::span<const Breakpoint>(t.frequency), tick));
  std::optional<double> out;
  double most = 0.0;
  for (const BrushUnder& u : under) {
    const PaintBand* b = bandOf(eq, u.band);
    if (b == nullptr || !b->dynamic) continue;
    // (Where the new one is loudest it may have ended, or not have begun: then at its nearest moment.)
    const double at = std::clamp(tick, static_cast<double>(u.from), static_cast<double>(u.to));
    double own = 0.0, when = at;
    for (const Stretch& s : stretches(*b)) {
      if (s.to <= u.from || s.from >= u.to) continue;
      const double db = std::fabs(48.0 * s.peak) / (1.0 + std::fabs(static_cast<double>(s.loudest) - at) / static_cast<double>(16 * kPpq));  // (near ones first)
      if (db > own) own = db, when = static_cast<double>(s.loudest);
    }
    const double db = own > 0.0 ? bellDb(b->frequency.at(when), b->q.at(when), own, hz) : 0.0;
    if (db >= own / 3.0 && db > most) most = db, out = b->threshold.at(when);
  }
  return out;
}

Status editable(const Project& p, const PaintTarget& target) {
  if (std::string why = paintRefusal(p, target); !why.empty()) return invalid(std::move(why));
  return ok();
}

// The end of a stroke that was heard while it was painted (edit_eq_brush.h "HEARD WHILE IT IS PAINTED").
struct Heard {
  const StrokeReady* made = nullptr;
  const PaintEq* now = nullptr;     // what is heard, and where
  double tick = 0.0;
};

// What is heard at that moment stays in the band it is in: each bell in the one there that is nearest to it, at most an octave away.
void stayIn(std::span<Part> tracks, const PaintEq& now, double tick) {
  struct Way {
    double far;  // octaves, and as much for 12 dB
    Part* part;
    DeviceId band;
  };
  std::vector<Way> ways;
  for (Part& t : tracks) {
    const auto at = [&](const std::vector<Breakpoint>& points) { return evalAutomation(std::span<const Breakpoint>(points), tick); };
    if (t.gain.empty() || tick < static_cast<double>(t.gain.front().tick) || tick > static_cast<double>(t.gain.back().tick) || isZero(away(static_cast<float>(at(t.gain))))) continue;
    const double hz = paintUnits(BandRole::Frequency, at(t.frequency)), db = paintUnits(BandRole::Gain, at(t.gain));
    for (const PaintBand& b : now.bands)
      if (b.strokes && b.dynamic == !t.threshold.empty() && !isZero(b.gain.positionAt(tick) - 0.5))
        if (const double octaves = std::fabs(std::log2(std::max(1.0, hz) / std::max(1.0, b.frequency.at(tick)))); octaves < 1.0)
          ways.push_back({octaves + std::fabs(db - b.gain.at(tick)) / 12.0, &t, b.id});  // (a bell of half a dB is not to have the band of a loud one that goes on beside it)
  }
  std::stable_sort(ways.begin(), ways.end(), [](const Way& a, const Way& b) { return a.far < b.far; });
  for (const Way& w : ways)
    if (!w.part->again.valid() && std::none_of(tracks.begin(), tracks.end(), [&](const Part& t) { return t.again == w.band; })) w.part->again = w.band;
}

// What readyStroke made for nothing goes: its bands without a stroke, and its lanes on others without one; of those with strokes the points before their first
// one and after their last, and the lanes that say what a knob can.
Status settleMade(Steps& k, IdSource& ids, const PaintTarget& target, const StrokeReady& made) {
  std::vector<DeviceId> both = made.bands;
  both.insert(both.end(), made.lanes.begin(), made.lanes.end());
  for (size_t i = 0; i < both.size(); ++i) {
    const DeviceId id = both[i];
    const std::optional<PaintEq> eq = paintEq(k.doc(), target);
    const PaintBand* const b = eq ? bandOf(*eq, id) : nullptr;
    if (b == nullptr || b->moved) continue;
    const std::vector<Stretch> all = stretches(*b);
    if (all.empty()) {
      if (i < made.bands.size()) {
        if (rests(*b)) PQ_DOC_TRY(k.add(removeBand(k.doc(), ids, id)));
        continue;
      }
      for (const PaintParam* const param : {&b->gain, &b->frequency, &b->q, &b->threshold})  // (they say what the knobs say)
        if (param->lane && std::all_of(param->lane->points.begin(), param->lane->points.end(), [&](const Breakpoint& x) { return std::fabs(static_cast<double>(x.value) - param->position) < 1e-6; }))
          PQ_DOC_TRY(k.add(RemoveAutomationLane{target.track, param->lane->id}));
      continue;
    }
    const std::optional<BandInfo> blocks = bandInfo(k.doc(), id);
    if (!blocks) continue;
    // Heard is what a lane says while the gain is not at rest. Before and after that it may hold still at what it has there: earlier than it has to, never later.
    const auto first = static_cast<double>(all.front().from), last = static_cast<double>(all.back().to);
    for (const auto& [param, block, role] : {std::tuple{&b->gain, blocks->gain, BandRole::Gain}, std::tuple{&b->frequency, blocks->frequency, BandRole::Frequency}, std::tuple{&b->q, blocks->q, BandRole::Q},
                                             std::tuple{&b->threshold, blocks->threshold, BandRole::Threshold}}) {
      if (!param->lane || (role == BandRole::Threshold && !b->dynamic)) continue;
      const std::vector<Breakpoint>& points = param->lane->points;
      if (role != BandRole::Gain) {
        const auto at = [&](Ticks tick) { return evalAutomation(std::span<const Breakpoint>(points), static_cast<double>(tick)); };
        const double is = at(all.front().from);
        const auto same = [&](double x) { return std::fabs(x - is) < kSameKnob; };
        if (std::all_of(all.begin(), all.end(), [&](const Stretch& s) {
              return same(at(s.from)) && same(at(s.to)) && std::all_of(points.begin(), points.end(), [&](const Breakpoint& x) { return x.tick <= s.from || x.tick >= s.to || same(x.value); });
            })) {
          PQ_DOC_TRY(k.add(RemoveAutomationLane{target.track, param->lane->id}));
          PQ_DOC_TRY(k.add(SetDeviceParam{block, std::string(kValueParam), is}));
          continue;
        }
      }
      auto from = std::find_if(points.begin(), points.end(), [&](const Breakpoint& x) { return static_cast<double>(x.tick) > first; });
      if (from != points.begin()) --from;  // (what it is at the first moment, and where the way to the next point begins)
      const auto to = std::find_if(from, points.end(), [&](const Breakpoint& x) { return static_cast<double>(x.tick) >= last; });
      std::vector<BreakpointId> idle;
      for (auto x = points.begin(); x != points.end(); ++x)
        if (x < from || (to != points.end() && x > to)) idle.push_back(x->id);
      if (!idle.empty()) PQ_DOC_TRY(k.add(RemoveBreakpoints{target.track, param->lane->id, std::move(idle)}));
    }
  }
  return ok();
}

// paintStroke into the EQ that `target` names (editable): without gatherPaintEqs.
EditResult paintStrokeThere(const Project& p, IdSource& ids, const PaintTarget& target, const BrushFit& fit, std::span<const double> thresholds, const StrokesUnder& under, const Heard& heard = {}) {
  const bool dynamic = !thresholds.empty();
  if (dynamic && thresholds.size() != fit.tracks.size()) return invalid("a threshold for each track of a dynamic stroke");
  Steps k(p);
  std::vector<DeviceId> used(1);
  const std::optional<PaintEq> was = under.there.empty() ? std::nullopt : paintEq(p, target);
  std::vector<PaintedStroke::Part> had;  // the bands it was fitted over
  for (const BrushUnder& u : under.bells) {
    if (!was || bandOf(*was, u.band) == nullptr) return notFound("the stroke is gone");
    had.push_back({u.band});
  }
  for (const PaintedStroke& s : under.gone) {
    if (!holds(p, target, s)) return notFound("the stroke is gone");
    PQ_DOC_TRY(silence(k, ids, target, s));
  }
  std::vector<Part> tracks;
  std::vector<PaintBandEdit> along;
  for (size_t i = 0; i < fit.tracks.size(); ++i) {
    const BrushTrack& t = fit.tracks[i];
    if (t.band.valid()) {
      const PaintBand* b = was ? bandOf(*was, t.band) : nullptr;
      if (b == nullptr || !b->gain.lane) return notFound("the stroke is gone");
      if (laneAt(k.doc(), target.track, b->gain) == nullptr) return notFound("the stroke is gone");
      PQ_DOC_TRY(rewriteStroke(k, ids, target.track, b->gain.lane->id, fit.window.from, fit.window.to, false, t.gain));
      along.push_back(goingOn(*b, t, fit.window));
      continue;
    }
    Part& part = tracks.emplace_back();
    static_cast<BrushTrack&>(part) = t;
    if (dynamic) part.threshold = flat(was ? thresholdThere(*was, under.there, t).value_or(thresholds[i]) : thresholds[i], fit.from);
  }
  if (!along.empty()) PQ_DOC_TRY(k.add(paintBandsThere(k.doc(), ids, target, along, "Paint EQ")));
  // What was dissolved comes back in the band it was in, as far as it can be told apart: the bell that is nearest to it, at most an octave away.
  for (const PaintedStroke& s : under.gone)
    for (const PaintedStroke::Part& part : s.parts) {
      Part* nearest = nullptr;
      double way = 1.0;
      for (Part& t : tracks) {
        const auto loudest = std::max_element(t.gain.begin(), t.gain.end(), [](const Breakpoint& a, const Breakpoint& b) { return std::fabs(away(a.value)) < std::fabs(away(b.value)); });
        if (loudest == t.gain.end() || t.again.valid()) continue;
        const double hz = paintUnits(BandRole::Frequency, evalAutomation(std::span<const Breakpoint>(t.frequency), static_cast<double>(loudest->tick)));
        if (const double off = std::fabs(std::log2(std::max(1.0, hz) / std::max(1.0, part.hz))); off < way) way = off, nearest = &t;
      }
      const bool given = std::any_of(tracks.begin(), tracks.end(), [&](const Part& t) { return t.again == part.band; });
      if (nearest != nullptr && !given) nearest->again = part.band;
    }
  if (heard.now != nullptr) stayIn(tracks, *heard.now, heard.tick);
  if (!tracks.empty()) PQ_DOC_TRY(place(k, ids, target, tracks, fit.from, fit.to, used, used.front()));
  PQ_DOC_TRY(sweepStrokes(k, ids, target, had));
  if (heard.made != nullptr) PQ_DOC_TRY(settleMade(k, ids, target, *heard.made));
  PQ_DOC_TRY(markStrokes(k, p, used.front().valid() ? PaintTarget(target.track, used.front()) : target, true));
  if (!used.front().valid()) used.clear();
  return finish(k, fit.boost ? "Paint EQ Boost" : "Paint EQ Cut", std::move(used));
}

EditResult paintWhole(const Project& p, IdSource& ids, const PaintTarget& target, const BrushFit& fit, std::span<const double> thresholds, const StrokesUnder& under, const Heard& heard) {
  if (!fit.tracks.empty())  // VS.46
    if (const std::optional<GatheredEqs> one = gatherPaintEqs(p, ids, target))
      if (EditResult r = one->after(paintStrokeThere(one->doc, ids, one->target, fit, thresholds, under, heard)); r.ok()) return r;  // (no room there: as they are)
  return paintStrokeThere(p, ids, target, fit, thresholds, under, heard);
}

}  // namespace

EditResult paintStroke(const Project& p, IdSource& ids, const PaintTarget& target, const BrushFit& fit, std::span<const double> thresholds, const StrokesUnder& under) {
  PQ_DOC_TRY(editable(p, target));
  return paintWhole(p, ids, target, fit, thresholds, under, {});
}

namespace {
EditResult readyThere(const Project& p, IdSource& ids, const PaintTarget& target, const StrokeNeed& need, const StrokeLike& like) {
  const std::optional<PaintEq> eq = paintEq(p, target);
  std::vector<PaintBandEdit> edits;
  // (One point would do; a lane is made from two.)
  const auto stands = [](double position) { return std::vector<Breakpoint>{{0, static_cast<float>(position), 0.0f, {}}, {kPpq, static_cast<float>(position), 0.0f, {}}}; };
  for (const DeviceId id : need.lanes) {
    const PaintBand* const b = eq ? bandOf(*eq, id) : nullptr;
    if (b == nullptr) return notFound("the stroke is gone");
    PaintStretch s;
    for (const auto& [at, into] : {std::pair{&b->frequency, &s.frequency}, std::pair{&b->q, &s.q}, std::pair{&b->gain, &s.gain}})
      if (!at->lane) *into = stands(at->position);
    if (b->dynamic && !b->threshold.lane) s.threshold = stands(b->threshold.position);
    PaintBandEdit& e = edits.emplace_back();
    e.band = id;
    e.stretches.push_back(std::move(s));
  }
  const size_t have = eq ? eq->bands.size() : 0, most = std::min<size_t>(need.bands, kMaxBandsPerChain - std::min<size_t>(have, kMaxBandsPerChain));
  for (size_t i = 0; i < most; ++i) {
    PaintBandEdit& e = edits.emplace_back();
    e.strokes = true, e.dynamic = like.thresholdDb.has_value();
    e.hz = like.hz, e.q = like.q, e.gainDb = 0.0, e.thresholdDb = like.thresholdDb;
    PaintStretch s;
    s.frequency = stands(paintPosition(BandRole::Frequency, like.hz)), s.q = stands(paintPosition(BandRole::Q, like.q)), s.gain = stands(static_cast<double>(kStrokeRest));
    if (like.thresholdDb) s.threshold = stands(paintPosition(BandRole::Threshold, *like.thresholdDb));
    e.stretches.push_back(std::move(s));
  }
  EditResult made = detail::paintBandsThere(p, ids, target, edits, "Paint EQ");
  if (made.ok() && made->devices.size() > need.lanes.size()) made->devices.erase(made->devices.begin() + 1, made->devices.begin() + 1 + static_cast<std::ptrdiff_t>(need.lanes.size()));
  return made;
}
}  // namespace

StrokeNeed strokeNeeds(const std::optional<PaintEq>& eq, Ticks from, Ticks to, Ticks reach, bool dynamic, uint32_t want) {
  if (!eq) return needsOf({}, {dynamic}, want);
  StrokeNeed out = needsOf(freeBands(*eq, std::max<Ticks>(0, from - reach), to + reach), {dynamic}, want);
  for (const Free& f : freeBands(*eq, from, to))
    if (out.lanes.size() < want && suits(*f.band, {dynamic}) && !hasLanes(*f.band) && std::find(out.lanes.begin(), out.lanes.end(), f.band->id) == out.lanes.end()) out.lanes.push_back(f.band->id);
  return out;
}

EditResult readyStroke(const Project& p, IdSource& ids, const PaintTarget& target, const StrokeNeed& need, const StrokeLike& like) {
  PQ_DOC_TRY(editable(p, target));
  if (need.bands > 0)  // (as paintStroke does it, so that nothing is left for the steps)
    if (const std::optional<GatheredEqs> one = gatherPaintEqs(p, ids, target))
      if (EditResult r = one->after(readyThere(one->doc, ids, one->target, need, like)); r.ok()) return r;
  return readyThere(p, ids, target, need, like);
}

EditResult layBells(const Project& p, IdSource& ids, const PaintTarget& target, std::span<const LiveBells::Track> tracks, std::optional<double> thresholdDb) {
  PQ_DOC_TRY(editable(p, target));
  const std::optional<PaintEq> eq = paintEq(p, target);
  const Track* const t = findTrackPtr(p, target.track);
  Steps k(p);
  Batch all;
  for (const LiveBells::Track& x : tracks) {
    const PaintBand* const b = eq ? bandOf(*eq, x.band) : nullptr;
    if (b == nullptr || !hasLanes(*b) || t == nullptr) return notFound("a band of the stroke is gone");
    const auto lay = [&](const PaintParam& at, const std::vector<Breakpoint>& points) -> Status {
      if (points.empty()) return ok();
      const AutomationLane* const l = findLane(*t, at.lane->id);
      if (l == nullptr) return notFound("lane not found");
      emitLaneDiff(all, target.track, *l, rewritten(l->points, points.front().tick, points.back().tick, false, points, ids, ids.peek()));
      return ok();
    };
    PQ_DOC_TRY(lay(b->gain, x.gain));
    PQ_DOC_TRY(lay(b->frequency, x.frequency));
    PQ_DOC_TRY(lay(b->q, x.q));
    if (!b->dynamic || !thresholdDb || x.frequency.empty()) continue;
    const auto at = static_cast<float>(paintPosition(BandRole::Threshold, *thresholdDb));
    PQ_DOC_TRY(lay(b->threshold, {{x.frequency.front().tick, at, 0.0f, {}}, {x.frequency.back().tick, at, 0.0f, {}}}));
  }
  PQ_DOC_TRY(k.addAll(all.commands));
  return finish(k, "Paint EQ", {target.eq});
}

EditResult finishStroke(const Project& p, IdSource& ids, const PaintTarget& target, const BrushFit& fit, std::span<const double> thresholds, const StrokesUnder& under, const StrokeReady& made,
                        const PaintEq* now, double tick) {
  PQ_DOC_TRY(editable(p, target));
  if (fit.tracks.empty() && under.bells.empty() && under.gone.empty()) return makeEdit("Paint EQ");
  return paintWhole(p, ids, target, fit, thresholds, under, {&made, now, tick});
}

EditResult moveStroke(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& stroke, Ticks dt, double octaves) {
  PQ_DOC_TRY(editable(p, target));
  const Result<PaintedStroke> s = find(p, target, stroke);
  if (!s) return s.error();
  if (s->endless) return invalid("This stroke has no end: its gain lane was edited. Put a point at 0 dB behind it to move it.");
  if (!std::isfinite(octaves)) return invalid("the way is finite");
  Shift by{std::max(dt, -s->from), octaves};
  for (const PaintedStroke::Part& part : s->parts)  // (its loudest frequencies stay on the picture, those outside it already do not move out further)
    if (part.hz > 0.0) {
      by.octaves = std::min(by.octaves, std::max(0.0, std::log2(BrushMask::kHighHz / part.hz)));
      by.octaves = std::max(by.octaves, std::min(0.0, std::log2(BrushMask::kLowHz / part.hz)));
    }
  Steps k(p);
  if (by.by == 0 && std::fabs(by.octaves) < 1e-6) return finish(k, "Move EQ Stroke", {});
  std::vector<DeviceId> used(1);
  PQ_DOC_TRY(layAgain(k, ids, target, *s, by, std::nullopt, used));
  PQ_DOC_TRY(markStrokes(k, p, target, asPainted(p, target, *s)));
  return finish(k, "Move EQ Stroke", std::move(used));
}

EditResult setStrokeDb(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& stroke, double db) {
  PQ_DOC_TRY(editable(p, target));
  const Result<PaintedStroke> s = find(p, target, stroke);
  if (!s) return s.error();
  if (!std::isfinite(db)) return invalid("a strength is finite");
  const std::optional<PaintEq> eq = paintEq(p, target);
  if (!bandTypeHasGain(bandOf(*eq, s->parts.front().band)->type)) return invalid(std::string(kNoGain));
  if (std::fabs(db) < kBrushLeastDb) return deleteStroke(p, ids, target, *s);
  const double factor = std::clamp(db, -24.0, 24.0) / s->db();
  Steps k(p);
  for (const PaintedStroke::Part& part : s->parts) {
    const PaintBand& b = *bandOf(*eq, part.band);
    const std::vector<Breakpoint>& pts = b.gain.lane->points;
    std::vector<Breakpoint> g = s->endless ? envFrom(pts, s->from, ids) : envSlice(pts, s->from, s->to, ids, true);
    for (Breakpoint& x : g) x.value = static_cast<float>(std::clamp(0.5 + away(x.value) * factor, 0.0, 1.0));
    if (g.empty()) continue;
    PQ_DOC_TRY(rewriteStroke(k, ids, target.track, b.gain.lane->id, s->from, s->to, s->endless, std::move(g)));
  }
  PQ_DOC_TRY(markStrokes(k, p, target, asPainted(p, target, *s)));
  return finish(k, "EQ Stroke Strength", {});
}

EditResult setStrokeThreshold(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& stroke, std::span<const double> thresholds) {
  PQ_DOC_TRY(editable(p, target));
  const Result<PaintedStroke> s = find(p, target, stroke);
  if (!s) return s.error();
  if (s->endless) return invalid("This stroke has no end: its gain lane was edited. Put a point at 0 dB behind it first.");
  if (!thresholds.empty() && !bandTypeHasGain(bandOf(*paintEq(p, target), s->parts.front().band)->type)) return invalid(std::string(kNoGain));
  if (!thresholds.empty() && thresholds.size() != s->parts.size()) return invalid("a threshold for each part of a dynamic stroke");
  Steps k(p);
  std::vector<DeviceId> used(1);
  PQ_DOC_TRY(layAgain(k, ids, target, *s, {}, thresholds, used));
  PQ_DOC_TRY(markStrokes(k, p, target, asPainted(p, target, *s)));
  return finish(k, thresholds.empty() ? "Static EQ Stroke" : "EQ Stroke Threshold", std::move(used));
}

EditResult setStrokeStages(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& stroke, uint32_t stages) {
  PQ_DOC_TRY(editable(p, target));
  const Result<PaintedStroke> s = find(p, target, stroke);
  if (!s) return s.error();
  if (stages < 1 || stages > 64) return invalid("a band has 1 … 64 stages");
  const std::optional<PaintEq> eq = paintEq(p, target);
  bool same = true, alone = true;
  for (const PaintedStroke::Part& part : s->parts) {
    const PaintBand& b = *bandOf(*eq, part.band);
    if (!bandTypeHasStages(b.type)) return invalid("a Bell has no slope");
    if (b.dynamic && stages > 1) return invalid(std::string(kBandOneStage));
    same = same && b.stages == stages, alone = alone && stretches(b).size() == 1;
  }
  Steps k(p);
  std::vector<DeviceId> used(1);
  if (same) return finish(k, "EQ Stroke Slope", {});
  if (alone) {  // (nothing else is in its bands: they stay)
    std::vector<PaintBandEdit> edits;
    for (const PaintedStroke::Part& part : s->parts) {
      PaintBandEdit& e = edits.emplace_back();
      e.band = part.band, e.stages = stages;
    }
    const EditResult made = paintBands(p, ids, target, edits, "EQ Stroke Slope");
    PQ_DOC_TRY(k.add(made));
    used = made->devices;
  } else {
    if (s->endless) return invalid("This stroke has no end: its lane was edited. Put a point behind it where the filter is open first.");
    PQ_DOC_TRY(layAgain(k, ids, target, *s, {}, std::nullopt, used, stages));
  }
  PQ_DOC_TRY(markStrokes(k, p, target, asPainted(p, target, *s)));
  return finish(k, "EQ Stroke Slope", std::move(used));
}

EditResult deleteStroke(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& stroke) {
  PQ_DOC_TRY(editable(p, target));
  const Result<PaintedStroke> s = find(p, target, stroke);
  if (!s) return s.error();
  Steps k(p);
  PQ_DOC_TRY(silence(k, ids, target, *s));
  PQ_DOC_TRY(sweepStrokes(k, ids, target, s->parts));
  PQ_DOC_TRY(markStrokes(k, p, target, false));
  return finish(k, "Delete EQ Stroke", {});
}

EditResult eraseStrokes(const Project& p, IdSource& ids, const PaintTarget& target, const StrokesErased& what) {
  PQ_DOC_TRY(editable(p, target));
  Steps k(p);
  std::vector<DeviceId> bands;
  if (!what.less.empty()) {
    // (Each lane once, and all of them at once: it may be all bands of the EQ.)
    const std::optional<PaintEq> eq = paintEq(p, target);
    std::vector<PaintedStroke::Part> had;
    Batch gains;
    for (const GainAnew& g : what.less) {
      if (std::find(bands.begin(), bands.end(), g.band) != bands.end()) continue;
      const PaintBand* b = eq ? bandOf(*eq, g.band) : nullptr;
      if (b == nullptr || !b->gain.lane) return notFound("the stroke is gone");
      const uint32_t firstNew = ids.peek();
      Points now = b->gain.lane->points;
      for (const GainAnew& o : what.less)
        if (o.band == g.band) now = rewritten(now, o.from, o.to, false, o.gain, ids, firstNew);
      // (Where the new piece begins and ends the lane has the same place already.)
      for (size_t i = now.size(); --i > 0;)
        if (now[i].tick == now[i - 1].tick && std::fabs(now[i].value - now[i - 1].value) < 1e-5f) now.erase(now.begin() + static_cast<std::ptrdiff_t>(i) - 1);
      emitLaneDiff(gains, target.track, *b->gain.lane, std::move(now));
      bands.push_back(g.band), had.push_back({g.band});
    }
    PQ_DOC_TRY(k.addAll(gains.commands));
    PQ_DOC_TRY(sweepStrokes(k, ids, target, had));
    PQ_DOC_TRY(markStrokes(k, p, target, true));
  }
  for (const StrokesErased::Again& a : what.again) {
    const EditResult made = paintStrokeThere(k.doc(), ids, target, a.fit, std::vector<double>(a.dynamic ? a.fit.tracks.size() : 0, kBandThresholdDb), a.under);
    PQ_DOC_TRY(k.add(made));
    for (const BrushUnder& u : a.under.bells) bands.push_back(u.band);
    if (!made->devices.empty()) bands.insert(bands.end(), made->devices.begin() + 1, made->devices.end());
  }
  std::sort(bands.begin(), bands.end(), [](DeviceId a, DeviceId b) { return a.value < b.value; });
  bands.erase(std::unique(bands.begin(), bands.end()), bands.end());
  PQ_DOC_TRY(tidy(k, ids, target, bands, what.from, what.to));
  return finish(k, "Erase EQ Strokes", {});
}

}  // namespace ops
}  // namespace pq::doc
