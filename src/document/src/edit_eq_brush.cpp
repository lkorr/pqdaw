// VS.5: brush strokes in the paint EQ's lanes (pq/document/edit_eq_brush.h).
#include "pq/document/edit_eq_brush.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/edit_automation.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"

namespace pq::doc {

namespace {

constexpr double kZeroPos = kBrushZeroDb / 48.0;  // from the middle of the gain's position
double away(float position) noexcept { return static_cast<double>(position) - 0.5; }
bool isZero(double a) noexcept { return std::fabs(a) <= kZeroPos; }

// A stretch of one band's gain lane between two zeros.
struct Stretch {
  Ticks from = 0, to = 0;
  bool endless = false;
  Ticks loudest = 0;
  double peak = 0.0;  // signed, position from the middle
};

// Where the segment a → b crosses 0 dB (the ends' signs differ).
Ticks crossing(const Breakpoint& a, const Breakpoint& b) noexcept {
  const double share = away(a.value) / (away(a.value) - away(b.value)), k = kAutomationCurveK * a.curve;
  const double x = std::fabs(k) < kAutomationLinearK ? share : std::log1p(share * std::expm1(k)) / k;
  return std::clamp<Ticks>(a.tick + std::llround(x * static_cast<double>(b.tick - a.tick)), a.tick, b.tick);
}

std::vector<Stretch> stretches(const PaintBand& band) {
  std::vector<Stretch> out;
  if (!band.active || !bandTypeHasGain(band.type) || !band.gain.lane) return out;
  const std::vector<Breakpoint>& pts = band.gain.lane->points;
  if (pts.empty()) return out;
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
  if (const double a = away(pts.front().value); !isZero(a)) {
    open = Stretch{};
    reach(std::max<Ticks>(0, pts.front().tick), a);
  }
  for (size_t i = 1; i < pts.size(); ++i) {
    const Breakpoint &p = pts[i - 1], &q = pts[i];
    const double a = away(p.value), b = away(q.value);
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

// A band of the brush's that is at 0 dB from `from` to `to`.
struct Free {
  const PaintBand* band;
  Ticks before = 0;            // where the stroke before that ends
  std::optional<Ticks> after;  // where the next one begins
};
std::vector<Free> freeBands(const PaintEq& eq, Ticks from, Ticks to) {
  std::vector<Free> out;
  for (const PaintBand& b : eq.bands) {
    if (!b.strokes || !b.active) continue;
    if (!b.gain.lane && !isZero(b.gain.position - 0.5)) continue;  // (its lane was removed and its knob turned up: a line now)
    Free f{&b, 0, {}};
    bool taken = false;
    for (const Stretch& s : stretches(b)) {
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
struct Need {
  bool dynamic = false;
  uint32_t type = 4;               // a bell
  const PaintBand* own = nullptr;  // of one that is moved: the band it is in
};
bool suits(const PaintBand& b, const Need& need) noexcept {
  if (need.own != nullptr && b.id == need.own->id) return true;
  if (b.moved || b.dynamic != need.dynamic || b.type != need.type) return false;
  if (need.own == nullptr) return b.stages == 1 && (!b.dynamic || (b.hears.empty() && !b.ratio.lane && std::fabs(b.ratio.at(0.0) - kBandRatio) < 0.01));
  const PaintBand& own = *need.own;
  const auto same = [](const PaintParam& x, const PaintParam& y) { return !x.lane && !y.lane && x.position == y.position; };
  return !own.moved && b.stages == own.stages &&
         (!b.dynamic || (same(b.ratio, own.ratio) && same(b.attack, own.attack) && same(b.release, own.release) && sameHearing(b.hears, own.hears)));
}
// `open`: the bands that are free there.
std::string noRoom(std::span<const Free> open, const Need& need) {
  const std::vector<PaintHeard> none;
  bool heard = false, set = false;
  for (const Free& f : open)
    if (f.band->dynamic == need.dynamic && !suits(*f.band, need))
      (need.dynamic && !sameHearing(f.band->hears, need.own != nullptr ? need.own->hears : none) ? heard : set) = true;
  return "All " + std::to_string(kMaxBandsPerChain) + " bands of this EQ are in use at this moment" + (heard ? " or have another sidechain" : "") +
         (set ? " or are set differently on its panel" : "") + ". Move or remove a stroke or a line there, or pick New EQ in the strip.";
}

}  // namespace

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
      const PaintedStroke::Part part{b.id, b.frequency.at(t), b.q.at(t), 48.0 * s.peak, b.dynamic ? std::optional(b.threshold.at(t)) : std::nullopt};
      const auto with = std::find_if(out.begin(), out.end(), [&](const PaintedStroke& o) {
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

std::vector<LaneId> strokeGainLanes(const Project& p, TrackId track) {
  std::vector<LaneId> out;
  for (const PaintEq& e : paintEqs(p, track))
    for (const PaintBand& b : e.bands)
      if (b.strokes && b.gain.lane) out.push_back(b.gain.lane->id);
  return out;
}

uint32_t strokeRoom(const std::optional<PaintEq>& eq, Ticks from, Ticks to, bool dynamic) {
  if (!eq) return kMaxBandsPerChain;
  const std::vector<Free> open = freeBands(*eq, from, to);
  return static_cast<uint32_t>(std::count_if(open.begin(), open.end(), [&](const Free& f) { return suits(*f.band, {dynamic}); })) + kMaxBandsPerChain - static_cast<uint32_t>(std::min<size_t>(eq->bands.size(), kMaxBandsPerChain));
}
std::string noStrokeRoom(const std::optional<PaintEq>& eq, Ticks from, Ticks to, bool dynamic) {
  return noRoom(eq ? freeBands(*eq, from, to) : std::vector<Free>{}, {dynamic});
}

double strokeDb(const PaintEq& eq, const PaintedStroke& s, double tick, double hz, double octaves, double gain) noexcept {
  if (!s.covers(tick)) return 0.0;
  double sum = 0.0;
  for (const PaintedStroke::Part& p : s.parts)
    if (const PaintBand* b = bandOf(eq, p.band)) {
      const double db = b->gain.at(tick) * gain, at = b->frequency.at(tick) * std::exp2(octaves);
      if (db != 0.0 && at > 0.0) sum += bellDb(at, b->q.at(tick), db, hz);  // (a shelf made by hand: found by its corner)
    }
  return sum;
}

const PaintedStroke* strokeAt(const PaintEq& eq, std::span<const PaintedStroke> strokes, double tick, double hz) noexcept {
  const PaintedStroke* best = nullptr;
  double most = 0.0;
  for (const PaintedStroke& s : strokes) {
    const double db = std::fabs(strokeDb(eq, s, tick, hz));
    if (db > most && db >= std::fabs(s.db()) / 3.0) most = db, best = &s;
  }
  return best;
}

namespace ops {

using namespace detail;

namespace {

struct Shift {
  Ticks by = 0;
  double octaves = 0.0;
};

const AutomationLane* laneAt(const Project& p, TrackId track, const PaintParam& param) {
  if (!param.lane) return nullptr;
  const Track* t = findTrackPtr(p, track);
  return t != nullptr ? findLane(*t, param.lane->id) : nullptr;
}

// The control over [from, to], `s` applied: one point when it stands still.
Result<std::vector<Breakpoint>> cut(const PaintParam& param, Ticks from, Ticks to, IdSource& ids, const Shift& s, bool frequency) {
  Points pts;
  if (param.lane) pts = envSlice(param.lane->points, from, to, ids, true);
  if (pts.empty()) pts.push_back({from, static_cast<float>(param.position), 0.0f, {}});
  for (Breakpoint& b : pts) {
    b.tick += s.by;
    if (frequency && s.octaves != 0.0)
      b.value = static_cast<float>(paintPosition(BandRole::Frequency, paintUnits(BandRole::Frequency, b.value) * std::exp2(s.octaves)));
  }
  if (std::all_of(pts.begin(), pts.end(), [&](const Breakpoint& b) { return b.value == pts.front().value; })) {
    pts.resize(1);
    pts.front().curve = 0.0f;
  }
  return pts;
}

// `points` in place of the gain lane's [from, to]; endless: of everything from `from` on. (Not drawAutomation: it keeps every
// point on the last tick, and a stroke cut off by a clip's end has its old gain there.)
Status rewriteGain(Steps& k, IdSource& ids, TrackId track, LaneId lane, Ticks from, Ticks to, bool endless, std::vector<Breakpoint> points) {
  const Track* t = findTrackPtr(k.doc(), track);
  const AutomationLane* l = t != nullptr ? findLane(*t, lane) : nullptr;
  if (l == nullptr) return notFound("lane not found");
  const uint32_t firstNew = ids.peek();
  Points all = envBefore(l->points, from, ids, true);
  for (Breakpoint& b : points) b.id = ids.breakpoint();
  append(all, points);
  if (!endless) {
    Points rest = envFrom(l->points, to, ids);
    while (rest.size() > 1 && rest[1].tick == to) rest.erase(rest.begin());
    append(all, rest);
  }
  simplify(all, firstNew, ids);
  Batch b;
  emitLaneDiff(b, track, *l, std::move(all));
  return k.addAll(b.commands);
}

// Its gain is 0 dB over the stroke. Fresh reads of k.doc().
Status silence(Steps& k, IdSource& ids, const PaintTarget& target, const PaintedStroke& s) {
  const std::optional<PaintEq> eq = paintEq(k.doc(), target);
  if (!eq) return notFound("the paint EQ is gone");
  for (const PaintedStroke::Part& part : s.parts) {
    const PaintBand* b = bandOf(*eq, part.band);
    const AutomationLane* l = b != nullptr ? laneAt(k.doc(), target.track, b->gain) : nullptr;
    if (l == nullptr) return notFound("the stroke is gone");
    std::vector<Breakpoint> zero{{s.from, 0.5f, 0.0f, {}}};
    if (!s.endless) zero.push_back({s.to, 0.5f, 0.0f, {}});
    PQ_DOC_TRY(rewriteGain(k, ids, target.track, l->id, s.from, s.to, s.endless, std::move(zero)));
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

// One band's part of a stroke; a threshold: of a dynamic one. `own` (its band as it was): it is moved; the ratio, attack and release are those
// that have automation there.
struct Part : BrushTrack {
  std::vector<Breakpoint> threshold, ratio, attack, release;
  uint32_t type = 4;
  const PaintBand* own = nullptr;
};

// Each of `tracks` (all from `from` to `to`) into a band that is free all the while. Adds the bands to `used`.
Status place(Steps& k, IdSource& ids, const PaintTarget& target, std::span<const Part> tracks, Ticks from, Ticks to, std::vector<DeviceId>& used, DeviceId& eqId) {
  const std::optional<PaintEq> eq = paintEq(k.doc(), target);
  std::vector<Free> open = eq ? freeBands(*eq, from, to) : std::vector<Free>{};
  constexpr int kClose = 32;
  constexpr double kSame = 1e-4;  // of the knob's travel: 0.1 % of a frequency
  const auto stands = [](const PaintParam& at, const std::vector<Breakpoint>& want) {
    return !at.lane && want.size() == 1 && std::fabs(at.position - want.front().value) < kSame;
  };
  const size_t have = eq ? eq->bands.size() : 0;
  size_t fresh = 0;
  std::vector<PaintBandEdit> edits;
  for (size_t n = 0; n < tracks.size(); ++n) {
    const Part& t = tracks[n];
    const bool dynamic = !t.threshold.empty();
    const Need need{dynamic, t.type, t.own};
    if (t.frequency.empty() || t.q.empty() || t.gain.size() < 2) return invalid("a stroke without lanes");
    // What it takes: its own band, else the one that needs the fewest lanes made; of several the one with the least time to
    // spare, so that long stretches stay free for long strokes, but not less than the frequency needs to get there.
    const auto cost = [&](const Free& f) {
      if (t.own != nullptr && f.band->id == t.own->id) return std::pair{-1, 0.0};
      int c = 0;
      for (const auto& [at, want] : {std::pair{&f.band->frequency, &t.frequency}, std::pair{&f.band->q, &t.q}, std::pair{&f.band->threshold, &t.threshold}})
        c += want->empty() || stands(*at, *want) ? 0 : at->lane ? 1 : 8;
      // Right after or before another stroke its gain has not reached 0 dB yet when the frequency has to move: the bell would sweep over
      // what lies between them. While there are bands to add one is added.
      const bool jumps = c != 0 && ((f.before > 0 && from - f.before < kBrushGap) || (f.after && *f.after - to < kBrushGap));
      if (jumps) c += kClose;
      if (std::any_of(tracks.begin(), tracks.end(), [&](const Part& o) { return o.own != nullptr && o.own->id == f.band->id; })) c += 2 * kClose;  // (another part's own: last)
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
      else e.type = t.type, e.dynamic = dynamic;
      e.strokes = true;
      e.gainDb = 0.0;
      const auto loudest = std::max_element(t.gain.begin(), t.gain.end(), [](const Breakpoint& a, const Breakpoint& b) { return std::fabs(away(a.value)) < std::fabs(away(b.value)); });
      const auto at = [&](const std::vector<Breakpoint>& p) { return evalAutomation(std::span<const Breakpoint>(p), static_cast<double>(loudest->tick)); };
      e.hz = paintUnits(BandRole::Frequency, at(t.frequency));
      e.q = paintUnits(BandRole::Q, at(t.q));
      if (t.frequency.size() > 1) s.frequency = held(t.frequency, 0, {});
      if (t.q.size() > 1) s.q = held(t.q, 0, {});
      if (dynamic) e.thresholdDb = paintUnits(BandRole::Threshold, at(t.threshold));
      if (t.threshold.size() > 1) s.threshold = held(t.threshold, 0, {});
    } else {
      const Free f = *best;
      gapBefore = f.before, gapAfter = f.after;
      open.erase(best);
      e.band = f.band->id;
      if (!stands(f.band->frequency, t.frequency)) s.frequency = held(t.frequency, f.before, f.after);
      if (!stands(f.band->q, t.q)) s.q = held(t.q, f.before, f.after);
      if (dynamic && !stands(f.band->threshold, t.threshold)) {
        // (the only stroke of its band: the knob, so that turning it in the strip makes no lane)
        if (f.before == 0 && !f.after && !f.band->threshold.lane && t.threshold.size() == 1) e.thresholdDb = paintUnits(BandRole::Threshold, t.threshold.front().value);
        else s.threshold = held(t.threshold, f.before, f.after);
      }
    }
    for (const auto& [want, into] : {std::pair{&t.ratio, &s.ratio}, std::pair{&t.attack, &s.attack}, std::pair{&t.release, &s.release}})
      if (!want->empty()) *into = held(*want, gapBefore, gapAfter);  // (its own band, or a copy of it: they have the lanes)
    e.stretches.push_back(std::move(s));
    edits.push_back(std::move(e));
  }
  const EditResult made = paintBands(k.doc(), ids, target, edits, "Paint EQ");
  PQ_DOC_TRY(k.add(made));
  if (made->devices.empty()) return ok();
  eqId = made->devices.front();
  used.insert(used.end(), made->devices.begin() + 1, made->devices.end());
  return ok();
}

// Those of its bands that hold no stroke any more are removed, unless the user made something else of one: its knob gives a gain
// where there is no lane, a cable or other automation moves it.
Status sweep(Steps& k, IdSource& ids, const PaintTarget& target, std::span<const PaintedStroke::Part> parts) {
  for (const PaintedStroke::Part& part : parts) {
    const std::optional<PaintEq> eq = paintEq(k.doc(), target);
    const PaintBand* b = eq ? bandOf(*eq, part.band) : nullptr;
    if (b == nullptr || b->moved || !stretches(*b).empty() || !isZero(b->gain.position - 0.5)) continue;
    PQ_DOC_TRY(k.add(removeBand(k.doc(), ids, b->id)));
  }
  return ok();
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
// `used`: the EQ, then its bands.
Status layAgain(Steps& k, IdSource& ids, const PaintTarget& target, const PaintedStroke& s, const Shift& by, const std::optional<std::span<const double>>& thresholds,
                std::vector<DeviceId>& used) {
  const std::optional<PaintEq> eq = paintEq(k.doc(), target);
  std::vector<Part> tracks;
  for (const PaintedStroke::Part& part : s.parts) {
    const PaintBand& b = *bandOf(*eq, part.band);
    Part t;
    Result<std::vector<Breakpoint>> f = cut(b.frequency, s.from, s.to, ids, by, true), q = cut(b.q, s.from, s.to, ids, by, false);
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
    t.type = b.type;
    if (b.dynamic == !t.threshold.empty()) t.own = &b;
    if (t.own != nullptr && b.dynamic && by.by != 0)
      for (const auto& [param, points] : {std::pair{&b.ratio, &t.ratio}, std::pair{&b.attack, &t.attack}, std::pair{&b.release, &t.release}}) {
        if (!param->lane) continue;
        Result<std::vector<Breakpoint>> along = cut(*param, s.from, s.to, ids, by, false);
        if (!along) return along.error();
        *points = std::move(*along);
      }
    t.gain = envSlice(b.gain.lane->points, s.from, s.to, ids, true);
    for (Breakpoint& g : t.gain) g.tick += by.by;
    // (Cut at a crossing or a jump: its own ends are zeros.)
    if (!isZero(away(t.gain.front().value))) t.gain.insert(t.gain.begin(), Breakpoint{t.gain.front().tick, 0.5f, 0.0f, {}});
    if (!isZero(away(t.gain.back().value))) t.gain.push_back(Breakpoint{t.gain.back().tick, 0.5f, 0.0f, {}});
    tracks.push_back(std::move(t));
  }
  PQ_DOC_TRY(silence(k, ids, target, s));
  PQ_DOC_TRY(place(k, ids, target, tracks, s.from + by.by, s.to + by.by, used, used.front()));
  return sweep(k, ids, target, s.parts);
}

Status editable(const Project& p, const PaintTarget& target) {
  if (std::string why = paintRefusal(p, target); !why.empty()) return invalid(std::move(why));
  return ok();
}

}  // namespace

EditResult paintStroke(const Project& p, IdSource& ids, const PaintTarget& target, const BrushFit& fit, std::span<const double> thresholds) {
  PQ_DOC_TRY(editable(p, target));
  if (!thresholds.empty() && thresholds.size() != fit.tracks.size()) return invalid("a threshold for each track of a dynamic stroke");
  Steps k(p);
  std::vector<DeviceId> used(1);
  std::vector<Part> tracks(fit.tracks.size());
  for (size_t i = 0; i < tracks.size(); ++i) {
    static_cast<BrushTrack&>(tracks[i]) = fit.tracks[i];
    if (!thresholds.empty()) tracks[i].threshold = flat(thresholds[i], fit.from);
  }
  if (!tracks.empty()) PQ_DOC_TRY(place(k, ids, target, tracks, fit.from, fit.to, used, used.front()));
  const bool boost = !fit.tracks.empty() && std::any_of(fit.tracks.front().gain.begin(), fit.tracks.front().gain.end(), [](const Breakpoint& b) { return b.value > 0.5f; });
  if (fit.tracks.empty()) used.clear();
  return finish(k, boost ? "Paint EQ Boost" : "Paint EQ Cut", std::move(used));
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
  return finish(k, "Move EQ Stroke", std::move(used));
}

EditResult setStrokeDb(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& stroke, double db) {
  PQ_DOC_TRY(editable(p, target));
  const Result<PaintedStroke> s = find(p, target, stroke);
  if (!s) return s.error();
  if (!std::isfinite(db)) return invalid("a strength is finite");
  if (std::fabs(db) < 2.0 * kBrushZeroDb) return deleteStroke(p, ids, target, *s);
  const double factor = std::clamp(db, -24.0, 24.0) / s->db();
  const std::optional<PaintEq> eq = paintEq(p, target);
  Steps k(p);
  for (const PaintedStroke::Part& part : s->parts) {
    const PaintBand& b = *bandOf(*eq, part.band);
    const std::vector<Breakpoint>& pts = b.gain.lane->points;
    std::vector<Breakpoint> g = s->endless ? envFrom(pts, s->from, ids) : envSlice(pts, s->from, s->to, ids, true);
    for (Breakpoint& x : g) x.value = static_cast<float>(std::clamp(0.5 + away(x.value) * factor, 0.0, 1.0));
    if (g.empty()) continue;
    PQ_DOC_TRY(rewriteGain(k, ids, target.track, b.gain.lane->id, s->from, s->to, s->endless, std::move(g)));
  }
  return finish(k, "EQ Stroke Strength", {});
}

EditResult setStrokeThreshold(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& stroke, std::span<const double> thresholds) {
  PQ_DOC_TRY(editable(p, target));
  const Result<PaintedStroke> s = find(p, target, stroke);
  if (!s) return s.error();
  if (s->endless) return invalid("This stroke has no end: its gain lane was edited. Put a point at 0 dB behind it first.");
  if (!thresholds.empty() && thresholds.size() != s->parts.size()) return invalid("a threshold for each part of a dynamic stroke");
  Steps k(p);
  std::vector<DeviceId> used(1);
  PQ_DOC_TRY(layAgain(k, ids, target, *s, {}, thresholds, used));
  return finish(k, thresholds.empty() ? "Static EQ Stroke" : "EQ Stroke Threshold", std::move(used));
}

EditResult deleteStroke(const Project& p, IdSource& ids, const PaintTarget& target, const PaintedStroke& stroke) {
  PQ_DOC_TRY(editable(p, target));
  const Result<PaintedStroke> s = find(p, target, stroke);
  if (!s) return s.error();
  Steps k(p);
  PQ_DOC_TRY(silence(k, ids, target, *s));
  PQ_DOC_TRY(sweep(k, ids, target, s->parts));
  return finish(k, "Delete EQ Stroke", {});
}

}  // namespace ops
}  // namespace pq::doc
