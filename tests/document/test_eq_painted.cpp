// A painted band's controls on the EQ's panel (pq/document/edit_modules.h "A PAINTED band"): its Frequency, Q, Gain and Threshold stand
// for all of its strokes, where the band does the most, and turned, their lanes turn as a whole.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/edit_automation.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

using namespace pq::doc;
using pq::kPpq;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);

struct Painted {
  DocumentStore store;
  TrackId track;
  DeviceId eq;
  Painted() {
    const auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A");
    REQUIRE(t.ok());
    REQUIRE(store.dispatch(t->command).ok());
    track = t->tracks.at(0);
    eq = test_blocks::addModule(store, track, "eq");
  }
  const Project& doc() const { return *store.current(); }
  void step(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  void paint(double beat, double from, double to, double db, std::optional<double> threshold = {}) {
    BrushMask m(EqBrush{kBeat, 1.0, 1.0, db});
    for (int k = 0; k <= 12; ++k) m.moveTo((beat + k / 3.0) * kBeat, from * std::pow(to / from, k / 12.0));
    const BrushFit f = fitBrush(m);
    const std::vector<double> t(threshold ? f.tracks.size() : 0, threshold.value_or(0.0));
    step(ops::paintStroke(doc(), store.ids(), {track, eq}, f, t));
  }
  std::vector<PaintedStroke> strokes() const { return paintedStrokes(*paintEq(doc(), {track, eq})); }
  BandInfo band(size_t stroke) const { return *bandInfo(doc(), strokes().at(stroke).parts.at(0).band); }
  double position(DeviceId block, double units) const {
    const dsp_curve& c = *findDevice(doc(), block).device->curve(kValueParam);
    return pq::dsp::curvePosition(c, pq::dsp::curveOutput(c, units), 0.5);
  }
  double units(DeviceId block) const {
    const std::optional<double> at = ops::strokesPosition(doc(), block);
    REQUIRE(at.has_value());
    return pq::dsp::evalCurveUnits(*findDevice(doc(), block).device->curve(kValueParam), *at);
  }
  using dsp_curve = pq::dsp::Curve;
};

// (the band and the numbers of every part, too)
bool alike(const std::vector<PaintedStroke>& a, const std::vector<PaintedStroke>& b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const PaintedStroke& x, const PaintedStroke& y) { return x.same(y) && x.parts == y.parts; });
}

}  // namespace

TEST_CASE("eq painted: a painted band's controls say what it does where it does the most; the user's own bands are knobs") {
  Painted s;
  s.paint(8.0, 300.0, 600.0, -9.0);
  s.paint(24.0, 500.0, 500.0, -3.0);
  const std::vector<PaintedStroke> all = s.strokes();
  REQUIRE(all.size() == 2);
  const BandInfo b = s.band(0);
  REQUIRE(all[1].parts[0].band == b.group);
  CHECK(s.units(b.gain) == doctest::Approx(all[0].parts[0].db));
  CHECK(s.units(b.frequency) == doctest::Approx(all[0].parts[0].hz));
  CHECK_FALSE(ops::strokesPosition(s.doc(), b.stages).has_value());
  const EqInfo now = *eqInfo(s.doc(), s.eq);
  for (const BandInfo& own : now.bands[0])
    if (!own.painted) {
      CHECK_FALSE(ops::strokesPosition(s.doc(), own.gain).has_value());
      CHECK_FALSE(ops::turnStrokes(s.doc(), own.gain, 0.7).ok());
    }
  // Its lane gone: at its knob again.
  for (const LanePtr& l : findTrackPtr(s.doc(), s.track)->lanes)
    if (l->param == ParamRef::device(b.gain, kValueParam)) {
      REQUIRE(s.store.dispatch(RemoveAutomationLane{s.track, l->id}).ok());
      break;
    }
  CHECK_FALSE(ops::strokesPosition(s.doc(), b.gain).has_value());
  CHECK_FALSE(ops::strokesPosition(s.doc(), b.frequency).has_value());
}

TEST_CASE("eq painted: Gain, Frequency, Q and Threshold turn all strokes of the band by the same, in place, without a compile") {
  Painted s;
  s.paint(8.0, 300.0, 600.0, -9.0, -40.0);
  s.paint(24.0, 500.0, 500.0, -3.0, -30.0);
  s.paint(40.0, 500.0, 700.0, 5.0, -30.0);
  const Snapshot start = s.store.current();
  const std::vector<PaintedStroke> was = s.strokes();
  REQUIRE(was.size() == 3);
  const BandInfo b = s.band(0);
  for (const PaintedStroke& x : was) REQUIRE(x.parts[0].band == b.group);
  const auto turned = [&](DeviceId block, double units, auto&& compare) {
    s.step(ops::turnStrokes(s.doc(), block, s.position(block, units)));
    CHECK_FALSE(s.store.lastChanges().structural());
    CHECK(s.units(block) == doctest::Approx(units).epsilon(1e-4));
    const std::vector<PaintedStroke> is = s.strokes();
    REQUIRE(is.size() == was.size());
    for (size_t i = 0; i < is.size(); ++i) {
      CHECK(is[i].from == was[i].from);
      CHECK(is[i].to == was[i].to);
      compare(is[i].parts[0], was[i].parts[0]);
    }
    const auto text = serializeProject(s.doc());
    REQUIRE(text.ok());
    CHECK(*parseProject(*text)->project == s.doc());
    REQUIRE(s.store.undo());
    CHECK(s.store.current() == start);
  };
  using Part = PaintedStroke::Part;
  const double db = was[0].parts[0].db;  // (about -9)
  turned(b.gain, 0.5 * db, [&](const Part& is, const Part& w) {
    CHECK(is.db == doctest::Approx(0.5 * w.db).epsilon(1e-4));
    CHECK(is.hz == w.hz);
  });
  turned(b.gain, 6.0, [&](const Part& is, const Part& w) { CHECK(is.db == doctest::Approx(6.0 / db * w.db).epsilon(1e-4)); });
  turned(b.threshold, -45.0, [&](const Part& is, const Part& w) { CHECK(*is.threshold == doctest::Approx(*w.threshold - 5.0).epsilon(1e-4)); });
  const double hz = was[0].parts[0].hz;
  turned(b.frequency, 2.0 * hz, [&](const Part& is, const Part& w) { CHECK(is.hz == doctest::Approx(2.0 * w.hz).epsilon(2e-3)); });
  if (ops::strokesPosition(s.doc(), b.q)) turned(b.q, 1.3 * s.units(b.q), [&](const Part& is, const Part& w) { CHECK(is.q == doctest::Approx(1.3 * w.q).epsilon(1e-3)); });
}

TEST_CASE("eq painted: a drag to the ends of a control and back leaves the strokes as they were; 0 dB does not remove them") {
  Painted s;
  s.paint(8.0, 300.0, 3000.0, -9.0);
  s.paint(24.0, 900.0, 900.0, 3.0);
  const Snapshot start = s.store.current();
  const std::vector<PaintedStroke> was = s.strokes();
  const BandInfo b = s.band(0);
  // As the panel does it: every step from the document the drag began on.
  const double hz0 = *ops::strokesPosition(*start, b.frequency), db0 = *ops::strokesPosition(*start, b.gain);
  REQUIRE(s.store.beginGesture("Move Band").ok());
  for (const double to : {0.0, 1.0, 0.5, 0.2}) {
    s.step(ops::turnStrokes(*start, b.frequency, to));
    s.step(ops::turnStrokes(*start, b.gain, to));
    const std::vector<PaintedStroke> is = s.strokes();
    REQUIRE(is.size() == was.size());  // (at 0.5, 0 dB, too)
    for (const LanePtr& l : findTrackPtr(s.doc(), s.track)->lanes)
      for (const Breakpoint& p : l->points) {
        CHECK(p.value >= 0.0f);
        CHECK(p.value <= 1.0f);
      }
    double lo = 1e9, hi = 0.0;
    const PaintEq e = *paintEq(s.doc(), {s.track, s.eq});
    for (const PaintBand& x : e.bands)
      if (x.id == b.group && x.frequency.lane)
        for (const Breakpoint& p : x.frequency.lane->points) {
          const double at = x.frequency.at(static_cast<double>(p.tick));
          lo = std::min(lo, at), hi = std::max(hi, at);
        }
    CHECK(lo > 19.9);
    CHECK(hi < 20010.0);
    for (const PaintedStroke& x : is) CHECK(std::fabs(x.db()) < 24.01);
  }
  CHECK(std::fabs(s.units(b.gain)) >= 0.49);
  s.step(ops::turnStrokes(*start, b.frequency, hz0));
  s.step(ops::turnStrokes(*start, b.gain, db0));
  CHECK(alike(s.strokes(), was));
  CHECK(s.doc() == *start);
  REQUIRE(s.store.commitGesture().ok());
}

TEST_CASE("eq painted: a stroke that ends in a step, after Delete Time or by hand, turns like any other") {
  Painted s;
  s.paint(8.0, 500.0, 500.0, -3.0);
  s.paint(24.0, 900.0, 900.0, -4.0);
  const BandInfo b = s.band(0);
  REQUIRE(s.strokes().at(1).parts.at(0).band == b.group);
  const auto lane = [&](DeviceId knob) {
    for (const LanePtr& l : findTrackPtr(s.doc(), s.track)->lanes)
      if (l->param == ParamRef::device(knob, kValueParam)) return l;
    return LanePtr{};
  };
  // The first one goes down to -12 dB at beat 10 and is back at 0 there; its frequency jumps to the next one's at the same place.
  const auto redraw = [&](DeviceId knob, std::vector<Breakpoint> points) {
    RemoveBreakpoints out{s.track, lane(knob)->id, {}};
    for (const Breakpoint& p : lane(knob)->points)
      if (p.tick < 20 * kPpq) out.points.push_back(p.id);
    if (!out.points.empty()) REQUIRE(s.store.dispatch(out).ok());
    for (Breakpoint& p : points) p.id = s.store.ids().breakpoint();
    REQUIRE(s.store.dispatch(AddBreakpoints{s.track, lane(knob)->id, std::move(points)}).ok());
  };
  const auto hz = [&](double x) { return static_cast<float>(s.position(b.frequency, x)); };
  redraw(b.gain, {{6 * kPpq, 0.5f, 0.0f, {}}, {10 * kPpq, 0.25f, 0.0f, {}}, {10 * kPpq, 0.5f, 0.0f, {}}});
  redraw(b.frequency, {{6 * kPpq, hz(500.0), 0.0f, {}}, {10 * kPpq, hz(500.0), 0.0f, {}}, {10 * kPpq, hz(900.0), 0.0f, {}}});
  CHECK(s.units(b.gain) == doctest::Approx(-12.0));
  CHECK(s.units(b.frequency) == doctest::Approx(500.0).epsilon(1e-3));
  const LanePtr was = lane(b.gain);
  s.step(ops::turnStrokes(s.doc(), b.gain, s.position(b.gain, -6.0)));  // half as much
  CHECK(s.units(b.gain) == doctest::Approx(-6.0));
  const LanePtr is = lane(b.gain);
  REQUIRE(is->points.size() == was->points.size());
  for (size_t i = 0; i < is->points.size(); ++i) CHECK(is->points[i].value - 0.5f == doctest::Approx(0.5f * (was->points[i].value - 0.5f)).epsilon(1e-4));
  s.step(ops::turnStrokes(s.doc(), b.frequency, s.position(b.frequency, 1000.0)));  // an octave up
  CHECK(s.units(b.frequency) == doctest::Approx(1000.0).epsilon(1e-3));
}

TEST_CASE("eq painted: a drag over a lane of thousands of points stays quick") {
  Painted s;
  s.paint(8.0, 300.0, 600.0, -9.0);
  const BandInfo b = s.band(0);
  for (const LanePtr& l : findTrackPtr(s.doc(), s.track)->lanes)
    if (l->param == ParamRef::device(b.gain, kValueParam)) {
      AddBreakpoints more{s.track, l->id, {}};
      for (int k = 0; k < 8000; ++k) more.points.push_back({kPpq * 100 + kPpq / 8 * k, k % 8 == 0 ? 0.5f : 0.4f, 0.0f, s.store.ids().breakpoint()});
      REQUIRE(s.store.dispatch(std::move(more)).ok());
      break;
    }
  const auto t0 = std::chrono::steady_clock::now();
  constexpr int kSteps = 20;
  for (int k = 0; k < kSteps; ++k) s.step(ops::turnStrokes(s.doc(), b.gain, 0.2 + 0.01 * k));
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / kSteps;
  MESSAGE("8000 points: " << ms << " ms a step");
#ifdef PQ_OPTIMIZED
  CHECK(ms < 30.0);  // (one by one through the whole lane it was several times that)
#endif
}

TEST_CASE("eq painted: where all controls of a chain full of painted bands stand is found within a frame") {
  Painted s;
  for (int k = 0; k < 28; ++k) s.paint(8.0, 60.0 * std::pow(1.2, k), 60.0 * std::pow(1.2, k), -6.0, -40.0);
  const EqInfo e = *eqInfo(s.doc(), s.eq);
  size_t found = 0, controls = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (const BandInfo& b : e.bands[0])
    for (const DeviceId knob : {b.frequency, b.q, b.gain, b.threshold}) {
      ++controls;
      if (knob.valid() && ops::strokesPosition(s.doc(), knob)) ++found;
    }
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  MESSAGE(e.bands[0].size() << " bands, " << found << " of " << controls << " controls painted: " << ms << " ms");
  CHECK(found >= 28);  // (at least the Gain of each)
#ifdef PQ_OPTIMIZED
  CHECK(ms < 8.0);
#endif
}
