// Automation edit operations (T3.6).

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

#include "edit_common.h"
#include "pq/core/automation_curve.h"
#include "pq/document/groove.h"
#include "pq/document/edit_automation.h"
#include "pq/document/edit_clips.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

struct LaneFound {
  const Track* track;
  const AutomationLane* lane;
};

Result<LaneFound> lookupLane(const Project& p, TrackId track, LaneId lane) {
  const Track* t = findTrackPtr(p, track);
  if (!t) return notFound("track not found");
  const AutomationLane* l = findLane(*t, lane);
  if (!l) return notFound("lane not found on this track");
  return LaneFound{t, l};
}

float clampValue(const ParamRef& k, double v) {
  const ParamRange r = paramRange(k);
  return static_cast<float>(std::clamp(v, r.min, r.max));
}

const Breakpoint* findPoint(const AutomationLane& l, BreakpointId id) {
  for (const Breakpoint& b : l.points)
    if (b.id == id) return &b;
  return nullptr;
}

std::vector<BreakpointId> distinct(std::span<const BreakpointId> ids) {
  std::vector<BreakpointId> v(ids.begin(), ids.end());
  std::sort(v.begin(), v.end());
  v.erase(std::unique(v.begin(), v.end()), v.end());
  return v;
}

// The shape's breakpoints over [start, end] (fresh ids, increasing, so points on one tick keep their order).
Points shapePoints(const ShapeParams& s, const ParamRef& k, Ticks start, Ticks end, IdSource& ids) {
  const float lo = clampValue(k, s.low);
  const float hi = clampValue(k, s.high);
  const double len = static_cast<double>(end - start);
  const int32_t cycles = std::max(s.cycles, 1);
  Points out;
  auto at = [&](double x, double v) {
    const Ticks t = start + static_cast<Ticks>(std::llround(x * len));
    out.push_back(Breakpoint{t, static_cast<float>(v), 0.0f, ids.breakpoint()});
  };
  switch (s.kind) {
    case ShapeKind::RampUp:
      at(0.0, lo);
      at(1.0, hi);
      break;
    case ShapeKind::RampDown:
      at(0.0, hi);
      at(1.0, lo);
      break;
    case ShapeKind::Sine: {
      constexpr int kSegs = 16;
      const double mid = 0.5 * (static_cast<double>(lo) + hi);
      const double amp = 0.5 * (static_cast<double>(hi) - lo);
      const int total = kSegs * cycles;
      for (int i = 0; i <= total; ++i) {
        const double ph = 2.0 * std::numbers::pi * static_cast<double>(i % kSegs) / kSegs;
        at(static_cast<double>(i) / total, std::clamp(mid + amp * std::sin(ph), std::min<double>(lo, hi),
                                                       std::max<double>(lo, hi)));
      }
      break;
    }
    case ShapeKind::Triangle:
      for (int c = 0; c < cycles; ++c) {
        at(static_cast<double>(c) / cycles, lo);
        at((c + 0.5) / cycles, hi);
      }
      at(1.0, lo);
      break;
    case ShapeKind::Square:
      for (int c = 0; c < cycles; ++c) {
        at(static_cast<double>(c) / cycles, hi);
        at((c + 0.5) / cycles, hi);
        at((c + 0.5) / cycles, lo);
        at((c + 1.0) / cycles, lo);
      }
      break;
    case ShapeKind::Saw:
      for (int c = 0; c < cycles; ++c) {
        at(static_cast<double>(c) / cycles, lo);
        at((c + 1.0) / cycles, hi);
      }
      break;
  }
  return out;
}

}  // namespace

EditResult addBreakpoint(const Project& p, IdSource& ids, TrackId track, LaneId lane, Ticks tick, double value,
                         float curve) {
  Result<LaneFound> f = lookupLane(p, track, lane);
  if (!f) return std::move(f).error();
  PQ_DOC_TRY(checkTick(tick, "breakpoint"));
  if (!std::isfinite(value) || !std::isfinite(curve)) return invalid("value must be finite");
  const Breakpoint b{tick, clampValue(f->lane->param, value), std::clamp(curve, -1.0f, 1.0f), ids.breakpoint()};
  Edit e = makeEdit("Add Breakpoint");
  e.points.push_back(b.id);
  batchOf(e).commands.push_back(AddBreakpoints{track, lane, {b}});
  return e;
}

EditResult moveBreakpoints(const Project& p, TrackId track, LaneId lane, std::span<const BreakpointId> points,
                           Ticks dt, double dv) {
  Result<LaneFound> f = lookupLane(p, track, lane);
  if (!f) return std::move(f).error();
  if (!std::isfinite(dv)) return invalid("value must be finite");
  Edit e = makeEdit(points.size() == 1 ? "Move Breakpoint" : "Move Breakpoints");
  UpdateBreakpoints u{track, lane, {}};
  for (BreakpointId id : distinct(points)) {
    const Breakpoint* b = findPoint(*f->lane, id);
    if (!b) return notFound("breakpoint not found");
    Breakpoint m = *b;
    m.tick += dt;
    PQ_DOC_TRY(checkTick(m.tick, "breakpoint"));
    m.value = clampValue(f->lane->param, static_cast<double>(m.value) + dv);
    if (!(m == *b)) u.points.push_back(m);
    e.points.push_back(id);
  }
  if (!u.points.empty()) batchOf(e).commands.push_back(std::move(u));
  return e;
}

EditResult deleteBreakpoints(const Project& p, TrackId track, LaneId lane, std::span<const BreakpointId> points) {
  Result<LaneFound> f = lookupLane(p, track, lane);
  if (!f) return std::move(f).error();
  Edit e = makeEdit(points.size() == 1 ? "Delete Breakpoint" : "Delete Breakpoints");
  RemoveBreakpoints r{track, lane, distinct(points)};
  for (BreakpointId id : r.points)
    if (!findPoint(*f->lane, id)) return notFound("breakpoint not found");
  if (!r.points.empty()) batchOf(e).commands.push_back(std::move(r));
  return e;
}

EditResult setSegmentCurve(const Project& p, TrackId track, LaneId lane, BreakpointId point, float curve) {
  Result<LaneFound> f = lookupLane(p, track, lane);
  if (!f) return std::move(f).error();
  if (!std::isfinite(curve)) return invalid("curve must be finite");
  const Breakpoint* b = findPoint(*f->lane, point);
  if (!b) return notFound("breakpoint not found");
  Edit e = makeEdit("Curve Segment");
  e.points.push_back(point);
  Breakpoint m = *b;
  m.curve = std::clamp(curve, -1.0f, 1.0f);
  if (!(m == *b)) batchOf(e).commands.push_back(UpdateBreakpoints{track, lane, {m}});
  return e;
}

EditResult insertShape(const Project& p, IdSource& ids, TrackId track, LaneId lane, Ticks start, Ticks end,
                       const ShapeParams& shape) {
  Result<LaneFound> f = lookupLane(p, track, lane);
  if (!f) return std::move(f).error();
  PQ_DOC_TRY(checkTick(start, "start"));
  PQ_DOC_TRY(checkTick(end, "end"));
  if (end <= start) return invalid("the range is empty");
  if (!std::isfinite(shape.low) || !std::isfinite(shape.high)) return invalid("shape values must be finite");
  // Points are drawn in envelope order (left edge, shape, right edge), so same-tick jumps keep their order. The
  // shape keeps every point, even one that repeats a neighbour's value: simplify() treats its ids as existing.
  const uint32_t firstNew = ids.peek();
  const Points& pts = f->lane->points;
  Points r = envBefore(pts, start, ids, true);
  const uint32_t shapeLo = ids.peek();
  append(r, shapePoints(shape, f->lane->param, start, end, ids));
  const uint32_t shapeHi = ids.peek();
  append(r, envFrom(pts, end, ids));
  simplify(r, firstNew, ids, shapeLo, shapeHi);
  Edit e = makeEdit("Insert Shape");
  for (const Breakpoint& b : r)
    if (b.tick >= start && b.tick <= end && !findPoint(*f->lane, b.id)) e.points.push_back(b.id);
  emitLaneDiff(batchOf(e), track, *f->lane, std::move(r));
  return e;
}

EditResult drawAutomation(const Project& p, IdSource& ids, TrackId track, LaneId lane, std::span<const Breakpoint> stroke) {
  Result<LaneFound> f = lookupLane(p, track, lane);
  if (!f) return std::move(f).error();
  if (stroke.size() < 2) return invalid("a stroke needs two points");
  const Ticks start = stroke.front().tick, end = stroke.back().tick;
  PQ_DOC_TRY(checkTick(start, "start"));
  PQ_DOC_TRY(checkTick(end, "end"));
  if (end <= start) return invalid("the stroke is empty");
  for (size_t i = 0; i < stroke.size(); ++i) {
    if (!std::isfinite(stroke[i].value)) return invalid("values must be finite");
    if (i > 0 && stroke[i].tick < stroke[i - 1].tick) return invalid("the stroke goes back in time");
  }
  // As insertShape: the envelope before the stroke (cut at its start), the stroke, the envelope after it. simplify()
  // may drop stroke points that change nothing (a flat run's inner points).
  const uint32_t firstNew = ids.peek();
  const Points& pts = f->lane->points;
  Points r = envBefore(pts, start, ids, true);
  for (size_t i = 0; i < stroke.size(); ++i) {
    const Breakpoint& b = stroke[i];
    const float curve = i + 1 < stroke.size() && std::isfinite(b.curve) ? std::clamp(b.curve, -1.0f, 1.0f) : 0.0f;  // BR.AI
    r.push_back(Breakpoint{b.tick, clampValue(f->lane->param, b.value), curve, ids.breakpoint()});
  }
  append(r, envFrom(pts, end, ids));
  simplify(r, firstNew, ids);
  Edit e = makeEdit("Draw Automation");
  for (const Breakpoint& b : r)
    if (b.tick >= start && b.tick <= end && !findPoint(*f->lane, b.id)) e.points.push_back(b.id);
  emitLaneDiff(batchOf(e), track, *f->lane, std::move(r));
  return e;
}

// ---- BR.AI: the curve-aware fit ----------------------------------------------------------------------------------

namespace {

struct CurveFit {
  std::span<const Breakpoint> s;
  std::vector<double> shown;  // each sample through `display`
  const std::function<double(double)>& display;

  double show(double v) const { return display ? display(v) : v; }
  // The largest error of segment a → b with curvature c over the samples between them; stops once it exceeds `cap`.
  double error(size_t a, size_t b, double c, double cap) const {
    const double ta = static_cast<double>(s[a].tick), span = static_cast<double>(s[b].tick) - ta;
    const double va = s[a].value, dv = static_cast<double>(s[b].value) - va;
    double worst = 0.0;
    for (size_t i = a + 1; i < b; ++i) {
      const double x = span > 0.0 ? (static_cast<double>(s[i].tick) - ta) / span : 1.0;
      worst = std::max(worst, std::fabs(show(va + dv * automationShape(x, c)) - shown[i]));
      if (worst > cap) break;
    }
    return worst;
  }
  // The curvature in [−1, 1] with the least largest error (golden-section search: each sample's model value is
  // monotonic in c, so the largest error is quasi-convex in it). `enough` > 0: stop at the first curvature within it.
  // `precision`: of the curvature.
  std::pair<double, double> best(size_t a, size_t b, double enough, double precision) const {
    constexpr double kInf = std::numeric_limits<double>::infinity();
    if (b <= a + 1) return {0.0, 0.0};
    const double flat = error(a, b, 0.0, kInf);
    if (flat <= enough || s[a].value == s[b].value) return {0.0, flat};  // (equal ends: every curvature is the line)
    constexpr double g = 0.6180339887498949;
    double lo = -1.0, hi = 1.0;
    double x1 = hi - g * (hi - lo), x2 = lo + g * (hi - lo);
    double f1 = error(a, b, x1, kInf), f2 = error(a, b, x2, kInf);
    double bc = 0.0, be = flat;
    for (int it = 0; it < 48 && hi - lo > precision; ++it) {
      if (f1 < be) bc = x1, be = f1;
      if (f2 < be) bc = x2, be = f2;
      if (be <= enough) return {bc, be};
      if (f1 < f2) {
        hi = x2;
        x2 = x1;
        f2 = f1;
        x1 = hi - g * (hi - lo);
        f1 = error(a, b, x1, f2);  // (capped: it only has to beat f2)
      } else {
        lo = x1;
        x1 = x2;
        f1 = f2;
        x2 = lo + g * (hi - lo);
        f2 = error(a, b, x2, f1);
      }
    }
    return {bc, be};
  }
};

}  // namespace

std::vector<Breakpoint> fitAutomation(std::span<const Breakpoint> samples, double tolerance, const std::function<double(double)>& display) {
  const size_t n = samples.size();
  if (n <= 2) return {samples.begin(), samples.end()};
  CurveFit f{samples, {}, display};
  f.shown.resize(n);
  for (size_t i = 0; i < n; ++i) f.shown[i] = f.show(samples[i].value);
  const double tol = std::max(0.0, tolerance);
  std::vector<Breakpoint> out;
  size_t a = 0;
  while (a + 1 < n) {
    // The furthest end b whose segment fits (b = a + 1 always does: no sample between). Galloping (a + 2, a + 4,
    // a + 8 …) to the first end that does not fit, then a binary search below it: the cost follows the segments'
    // lengths, not the stroke's (a long stroke's first tries are not whole-stroke fits).
    // AQ.21: the curvature as finely as the tolerance asks (it moves the segment by at most 0.75 of its height per unit):
    // about half the evaluations, most of which went into the ends that do not fit.
    const auto fits = [&](size_t m) {
      const double rise = std::max(tol, std::fabs(f.shown[m] - f.shown[a]));
      return f.best(a, m, tol, std::clamp(0.25 * tol / std::max(rise, 1e-300), 1e-7, 1e-2)).second <= tol;
    };
    size_t b = a + 1, step = 1, lo = a + 2, hi = n - 1;
    while (true) {
      const size_t m = std::min(a + 2 * step, n - 1);
      if (!fits(m)) {
        hi = m - 1;
        break;
      }
      b = m;
      lo = m + 1;
      if (m == n - 1) break;
      step *= 2;
    }
    while (lo <= hi) {
      const size_t m = lo + (hi - lo) / 2;
      if (fits(m)) {
        b = m;
        lo = m + 1;
      } else {
        hi = m - 1;
      }
    }
    Breakpoint p = samples[a];
    p.curve = static_cast<float>(f.best(a, b, 0.0, 1e-7).first);
    out.push_back(p);
    a = b;
  }
  out.push_back(samples[n - 1]);
  return out;
}

std::optional<Command> paramValueCommand(const Project& p, const ParamRef& r, std::string_view param, double value) {  // MM.1
  if (!paramTargetExists(p, r) || !std::isfinite(value)) return std::nullopt;
  const auto f = static_cast<float>(value);
  switch (r.kind) {
    case ParamKind::DeviceParam: return SetDeviceParam{DeviceId{r.owner}, std::string(param), value};
    case ParamKind::WireAmount: return SetWireAmount{WireId{r.owner}, value};
    case ParamKind::TrackVolume: return SetTrackVolume{TrackId{r.owner}, f};
    case ParamKind::TrackPan: return SetTrackPan{TrackId{r.owner}, f};
    case ParamKind::TrackMute: return SetTrackMute{TrackId{r.owner}, value >= 0.5};
    case ParamKind::TrackSend: return SetSendLevel{TrackId{r.owner}, TrackId{r.target}, f};
    case ParamKind::TuningReference:
    case ParamKind::TuningEquave:
    case ParamKind::MosGenerator:
    case ParamKind::MosPeriod:
    case ParamKind::MosStretch: return SetTuningParam{TuningId{r.owner}, r.kind, value};
    case ParamKind::GrooveHardness:
    case ParamKind::GrooveSwing:
    case ParamKind::GrooveMode: {
      GrooveSlot g = *findGroove(p, GrooveId{r.owner});
      const auto layer = static_cast<GrooveLayer>(r.target);
      for (GrooveSection& s : g.sections) {
        Groove& l = grooveLayer(s.groove, layer);
        l = r.kind == ParamKind::GrooveHardness ? grooveSetHardness(l, std::clamp(value, -1.0, 1.0))
            : r.kind == ParamKind::GrooveSwing  ? grooveSwing(l, std::clamp(value, -1.0, 1.0))
                                                : grooveSetRotation(l, static_cast<int32_t>(std::lround(value)));
      }
      return SetGroove{std::move(g)};
    }
    default: return std::nullopt;
  }
}

}  // namespace pq::doc::ops
