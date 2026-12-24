// VS.42: filters drawn over time (pq/document/edit_eq_path.h).
#include "pq/document/edit_eq_path.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <limits>
#include <numbers>
#include <utility>

#include "edit_common.h"
#include "edit_eq_strokes.h"
#include "edit_paths.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/modules_eq.h"

namespace pq::doc {

using namespace strokes;
using ops::PaintBandEdit;
using ops::PaintStretch;
using ops::detail::Points;

namespace {

constexpr double kFlatQ = std::numbers::sqrt2 / 2.0;
constexpr double kThin = 0.0015;  // of the knob's travel, about a sixtieth of an octave: how far a lane may be off the hand's line
constexpr double kSameQ = 1e-3;   // … of Q's travel

// The Q with which a High Pass and a Low Pass of `stages`, `octaves` apart, together leave the middle between them at 0 dB. (Q bends the
// steepest section of the cascade, svf_design.h; the others are Butterworth's.)
double bandQ(double octaves, uint32_t stages) noexcept {
  const double r = std::exp2(0.5 * std::max(octaves, 0.0)), r2 = r * r, r4 = r2 * r2, n = std::max(1u, stages);
  const auto spread = [&](double k) { return 0.5 / std::cos((2.0 * k - 1.0) * std::numbers::pi / (4.0 * n)); };
  double others = 1.0;
  for (uint32_t k = 1; k < stages; ++k) {
    const double q = spread(k);
    others *= r4 / ((1.0 - r2) * (1.0 - r2) + r2 / (q * q));
  }
  const double left = others * r4 - (1.0 - r2) * (1.0 - r2);
  return left > 0.0 ? std::clamp(r / std::sqrt(left) * kFlatQ / spread(n), 0.5, 1.5) : kFlatQ;
}

float positionOf(double hz) noexcept { return static_cast<float>(paintPosition(BandRole::Frequency, std::clamp(hz, kPathLowHz, kPathHighHz))); }

// One side's line over one piece, from `a` to `z`, as knob positions; with its way in and out it is written from `from` to `to`.
struct Side {
  uint32_t type = 0, stages = 1;
  float gain = kStrokeRest;  // a shelf's
  float q = 0.0f;
  Ticks from = 0, a = 0, z = 0, to = 0;
  std::vector<Breakpoint> line;
};

// What is to be done with the bands, and those it may leave without a stroke.
struct Edits {
  std::vector<PaintBandEdit> bands;
  std::vector<PaintedStroke::Part> maybeEmpty;
};

void put(std::vector<Breakpoint>& out, Ticks tick, float value) { out.push_back({tick, value, 0.0f, {}}); }

// `s` in the lanes of a band, which has `was` there (none: a new one). `before`, `after`: the strokes beside it.
void lay(const Side& s, const PaintBand* was, Ticks before, std::optional<Ticks> after, bool alone, PaintBandEdit& e) {
  PaintStretch out;
  const bool cuts = !bandTypeHasGain(s.type);
  // The line, from what the lane says before it to what it says after it: there the filter is open, or the stroke goes on. (A line from the
  // song's very beginning has nothing before it.)
  const auto along = [&](std::vector<Breakpoint>& lane, float first, float last) {
    if (s.from < s.a) put(lane, s.from, first);
    if (const Ticks there = s.from + kPathEdge / 8; there < s.a && first != s.line.front().value) put(lane, there, s.line.front().value);
    lane.insert(lane.end(), s.line.begin(), s.line.end());
    put(lane, s.to, last);
  };
  const auto stood = [&](const PaintParam PaintBand::*param, Ticks t, float none) { return was != nullptr ? static_cast<float>((was->*param).positionAt(static_cast<double>(t))) : none; };
  if (cuts) {
    const float rest = *bandTypeOpenAt(s.type);
    along(out.frequency, stood(&PaintBand::frequency, s.from, rest), stood(&PaintBand::frequency, s.to, rest));
  } else {
    const float g0 = stood(&PaintBand::gain, s.from, kStrokeRest), g1 = stood(&PaintBand::gain, s.to, kStrokeRest);
    if (s.from < s.a) put(out.gain, s.from, g0);
    put(out.gain, s.a, s.gain), put(out.gain, s.z, s.gain), put(out.gain, s.to, g1);
    // Where nothing sounds beside it, its frequency stands before the gain moves, and as long after it (edit_eq_brush.h kBrushLead).
    const bool in = !isZero(away(g0)), on = !isZero(away(g1));
    const float first = in ? stood(&PaintBand::frequency, s.from, 0.0f) : s.line.front().value, last = on ? stood(&PaintBand::frequency, s.to, 0.0f) : s.line.back().value;
    if (const Ticks lead = std::min(kBrushLead, (s.from - before) / 2); !in && lead > 0) put(out.frequency, s.from - lead, first);
    along(out.frequency, first, last);
    if (const Ticks tail = after ? std::min(kBrushLead, (*after - s.to) / 2) : kBrushLead; !on && tail > 0) put(out.frequency, s.to + tail, last);
  }
  if (was == nullptr) {
    e.type = s.type, e.stages = s.stages, e.strokes = true, e.gainDb = 0.0;
    e.hz = paintUnits(BandRole::Frequency, cuts ? *bandTypeOpenAt(s.type) : s.line.front().value);
    e.q = paintUnits(BandRole::Q, s.q);
  } else if (was->q.lane || std::fabs(was->q.position - static_cast<double>(s.q)) > kSameQ) {
    if (alone && !was->q.lane) e.q = paintUnits(BandRole::Q, s.q);
    else put(out.q, s.from, s.q), put(out.q, s.to, s.q);
  }
  e.stretches.push_back(std::move(out));
}

// The strip promises one kind of band only: as the brush makes them (edit_eq_brush.cpp Need), whatever their slope.
bool ours(const PaintBand& b, uint32_t type) noexcept { return b.strokes && b.active && suits(b, {false, type, nullptr, b.stages}); }

// "" or why there is no band for it. `taken`: bands that another side of the same piece has.
std::string add(const std::optional<PaintEq>& eq, const Side& s, size_t& fresh, std::vector<DeviceId>& taken, Edits& out) {
  const PaintBand* mine = nullptr;
  Ticks most = 0;
  std::vector<const PaintBand*> others;
  if (eq)
    for (const PaintBand& b : eq->bands) {
      if (!ours(b, s.type)) continue;
      Ticks over = 0;
      for (const Stretch& x : stretches(b)) over += std::max<Ticks>(0, std::min(s.to, x.endless ? s.to : x.to) - std::max(s.from, x.from));
      if (over == 0) continue;
      others.push_back(&b);
      if (b.stages == s.stages && over > most) mine = &b, most = over;
    }
  const std::vector<Free> open = eq ? freeBands(*eq, s.from, s.to) : std::vector<Free>{};
  if (mine == nullptr) {
    // (The one with the most room beside it: a shelf's frequency has to get there while nothing is heard.)
    Ticks room = -1;
    for (const Free& f : open) {
      if (!ours(*f.band, s.type) || f.band->stages != s.stages || std::find(taken.begin(), taken.end(), f.band->id) != taken.end()) continue;
      const Ticks gap = std::min(f.before > 0 ? s.from - f.before : std::numeric_limits<Ticks>::max(), f.after ? *f.after - s.to : std::numeric_limits<Ticks>::max());
      if (gap > room) mine = f.band, room = gap;
    }
  }
  if (mine == nullptr && (eq ? eq->bands.size() : 0) + ++fresh > kMaxBandsPerChain) return noRoom(open, {false, s.type, nullptr, s.stages});
  Ticks before = 0;
  std::optional<Ticks> after;
  bool alone = true;  // it has no other stroke
  if (mine != nullptr) {
    taken.push_back(mine->id);
    for (const Stretch& x : stretches(*mine)) {
      if (x.from < s.from || x.to > s.to || x.endless) alone = false;
      if (x.to <= s.from && !x.endless) before = std::max(before, x.to);
      else if (x.from >= s.to) after = after ? std::min(*after, x.from) : x.from;
    }
  }
  PaintBandEdit e;
  if (mine != nullptr) e.band = mine->id;
  lay(s, mine, before, after, alone, e);
  out.bands.push_back(std::move(e));
  // The others of its kind are no more there.
  for (const PaintBand* b : others) {
    if (b == mine) continue;
    const Acting acting = *actingOf(*b);
    PaintBandEdit gone;
    gone.band = b->id;
    std::vector<Breakpoint> lane;
    if (s.from < s.a) put(lane, s.from, static_cast<float>(acting.param->positionAt(static_cast<double>(s.from))));
    put(lane, s.a, acting.rest), put(lane, s.z, acting.rest), put(lane, s.to, static_cast<float>(acting.param->positionAt(static_cast<double>(s.to))));
    PaintStretch& x = gone.stretches.emplace_back();
    (acting.gain ? x.gain : x.frequency) = std::move(lane);
    out.bands.push_back(std::move(gone));
    out.maybeEmpty.emplace_back().band = b->id;
  }
  return {};
}

// The sides of one piece; none: it is too short.
std::vector<Side> sidesOf(const EqPath& path, const std::vector<EqPath::Point>& piece) {
  std::vector<Side> out;
  if (piece.size() < 2 || !pathType(path.type)) return out;
  const Ticks from = std::max<Ticks>(0, std::llround(piece.front().tick)), to = std::llround(piece.back().tick);
  if (to - from < kPathLeast) return out;
  const PathSides kinds = pathSides(path, 1.0);  // (a line at 1 Hz: by how much the sides are off it)
  for (uint32_t i = 0; i < kinds.count; ++i) {
    Side s;
    s.type = kinds.type[i], s.stages = std::clamp(path.stages, 1u, 64u);
    s.from = std::max<Ticks>(0, from - kPathEdge), s.a = from, s.z = to, s.to = to + kPathEdge;
    s.gain = static_cast<float>(paintPosition(BandRole::Gain, std::clamp(path.gainDb, -24.0, 24.0)));
    s.q = static_cast<float>(paintPosition(BandRole::Q, kinds.q));
    for (const EqPath::Point& x : piece) {
      const Ticks t = std::clamp(static_cast<Ticks>(std::llround(x.tick)), from, to);
      if (!std::isfinite(x.hz) || (!s.line.empty() && t <= s.line.back().tick)) continue;
      put(s.line, t, positionOf(x.hz * kinds.hz[i]));
    }
    if (s.line.size() < 2) return {};
    s.line = ops::thinAutomation(s.line, kThin);
    out.push_back(std::move(s));
  }
  return out;
}

Result<Edits> editsOf(const std::optional<PaintEq>& eq, const std::vector<Side>& sides) {
  Edits out;
  size_t fresh = 0;
  std::vector<DeviceId> taken;
  for (const Side& s : sides)
    if (std::string why = add(eq, s, fresh, taken, out); !why.empty()) return detail::invalid(std::move(why));
  return out;
}

// ---- without a document ----------------------------------------------------------------------------------------------------

// What drawAutomation makes of a lane, or a new one that holds the knob's value outside.
void write(PaintParam& at, std::span<const Breakpoint> stretch, IdSource& ids) {
  if (stretch.empty()) return;
  auto lane = std::make_shared<AutomationLane>();
  lane->param = ParamRef::device(at.block, kValueParam);
  const auto held = static_cast<float>(at.position);
  const uint32_t firstNew = ids.peek();
  if (at.lane) lane->points = ops::detail::envBefore(at.lane->points, stretch.front().tick, ids, true);
  else put(lane->points, stretch.front().tick, held);
  lane->points.insert(lane->points.end(), stretch.begin(), stretch.end());
  if (at.lane) {
    const Points rest = ops::detail::envFrom(at.lane->points, stretch.back().tick, ids);
    lane->points.insert(lane->points.end(), rest.begin(), rest.end());
  } else {
    put(lane->points, stretch.back().tick, held);
  }
  for (Breakpoint& b : lane->points)
    if (!b.id.valid()) b.id = ids.breakpoint();
  ops::detail::simplify(lane->points, firstNew, ids);
  at.lane = std::move(lane);
}

}  // namespace

PathSides pathSides(const EqPath& path, double hz) noexcept {
  PathSides out;
  out.count = 1, out.type[0] = path.type, out.hz[0] = hz, out.q = kFlatQ;
  if (path.type != 2) return out;
  const double half = std::exp2(0.5 * path.width);
  out.count = 2, out.type[0] = 1, out.type[1] = 0;
  out.hz[0] = hz / half, out.hz[1] = hz * half;
  out.q = bandQ(path.width, path.stages);
  return out;
}

std::optional<EqPath> bandPassOf(const PaintEq& eq, const PaintedStroke& s) {
  if (strokeType(eq, s) != 2 || s.parts.size() != 2 || s.endless) return std::nullopt;
  const PaintBand *a = bandOf(eq, s.parts[0].band), *b = bandOf(eq, s.parts[1].band);
  if (a == nullptr || b == nullptr) return std::nullopt;
  const Ticks from = std::max(s.parts[0].first, s.parts[1].first), to = std::min(s.parts[0].last, s.parts[1].last);
  std::vector<Ticks> at{from, to};
  for (const PaintBand* x : {a, b})
    if (x->frequency.lane)
      for (const Breakpoint& p : x->frequency.lane->points)
        if (p.tick > from && p.tick < to) at.push_back(p.tick);
  std::sort(at.begin(), at.end());
  at.erase(std::unique(at.begin(), at.end()), at.end());
  EqPath out;
  out.type = 2, out.stages = a->stages, out.width = 0.0;
  std::vector<EqPath::Point>& line = out.pieces.emplace_back();
  for (const Ticks t : at) {
    const double x = std::max(1e-3, a->frequency.at(static_cast<double>(t))), y = std::max(1e-3, b->frequency.at(static_cast<double>(t)));
    line.push_back({static_cast<double>(t), std::sqrt(x * y)});
    out.width = std::max(out.width, std::fabs(std::log2(y / x)));  // (less where a side is at an end of the spectrum)
  }
  return out;
}

PathTry tryPath(const std::optional<PaintEq>& eq, const EqPath& path) {
  constexpr uint32_t kOurs = 0xFF000000u, kPoints = 0xFE000000u;  // (nobody else has ids of so long a session)
  PathTry out;
  std::optional<PaintEq> now = eq;
  // (Counted apart: a band has the same ids however many points the line has got, and is known again in the next try.)
  uint32_t blocks = 0;
  const auto fresh = [&] { return DeviceId{kOurs + blocks++}; };
  IdSource ids;
  ids.reserveThrough(kPoints);
  bool any = false;
  for (const std::vector<EqPath::Point>& piece : path.pieces) {
    const std::vector<Side> sides = sidesOf(path, piece);
    if (sides.empty()) continue;
    const Result<Edits> edits = editsOf(now, sides);
    if (!edits) {
      out.why = edits.error().message;
      return out;
    }
    if (!now) now.emplace(), now->id = fresh();
    for (const PaintBandEdit& e : edits->bands) {
      auto at = std::find_if(now->bands.begin(), now->bands.end(), [&](const PaintBand& b) { return e.band.valid() && b.id == e.band; });
      if (at == now->bands.end()) {
        PaintBand b;
        b.id = fresh(), b.strokes = true;
        b.type = e.type.value_or(4u), b.stages = e.stages.value_or(1u);
        for (const auto& [param, role] : {std::pair{&b.frequency, BandRole::Frequency}, std::pair{&b.q, BandRole::Q}, std::pair{&b.gain, BandRole::Gain}}) param->block = fresh(), param->curve = *paintCurve(role);
        b.frequency.position = paintPosition(BandRole::Frequency, e.hz.value_or(1000.0));
        b.gain.position = paintPosition(BandRole::Gain, 0.0);
        b.q.position = paintPosition(BandRole::Q, kFlatQ);
        at = now->bands.insert(now->bands.end(), std::move(b));
      }
      if (e.q) at->q.position = paintPosition(BandRole::Q, *e.q);
      for (const PaintStretch& s : e.stretches) write(at->frequency, s.frequency, ids), write(at->q, s.q, ids), write(at->gain, s.gain, ids);
    }
    any = true;
  }
  if (any) out.eq = std::move(now);
  return out;
}

namespace ops {

using namespace detail;

EditResult paintPath(const Project& p, IdSource& ids, const PaintTarget& target, const EqPath& path) {
  if (std::string why = paintRefusal(p, target); !why.empty()) return invalid(std::move(why));
  if (!pathType(path.type)) return invalid("this kind of filter is not drawn as a line");
  constexpr const char* kLabels[7] = {"Draw Low Pass", "Draw High Pass", "Draw Band Pass", "", "", "Draw Low Shelf", "Draw High Shelf"};
  Steps k(p);
  PaintTarget at = target;
  Edit out = makeEdit(kLabels[path.type]);
  std::vector<PaintedStroke::Part> maybeEmpty;
  for (const std::vector<EqPath::Point>& piece : path.pieces) {
    const std::vector<Side> sides = sidesOf(path, piece);
    if (sides.empty()) continue;
    const Result<Edits> edits = editsOf(paintEq(k.doc(), at), sides);
    if (!edits) return edits.error();
    const EditResult made = paintBands(k.doc(), ids, at, edits->bands, kLabels[path.type]);
    PQ_DOC_TRY(k.add(made));
    at = {target.track, made->devices.front()};
    if (out.devices.empty()) out.devices.push_back(at.eq);
    out.devices.insert(out.devices.end(), made->devices.begin() + 1, made->devices.end());
    maybeEmpty.insert(maybeEmpty.end(), edits->maybeEmpty.begin(), edits->maybeEmpty.end());
  }
  if (out.devices.empty()) return out;
  PQ_DOC_TRY(sweepStrokes(k, ids, at, maybeEmpty));
  PQ_DOC_TRY(markStrokes(k, p, at, true));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

}  // namespace ops
}  // namespace pq::doc
