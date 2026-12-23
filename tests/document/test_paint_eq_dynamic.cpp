// VS.11 (docs/plans/VS.md; pq/document/paint_eq.h, modules_eq.h "DYNAMIC BAND"): dynamic bands on the EQ the Visualizer paints on.
//   ops        Static | Dynamic, Threshold and a stroke of Threshold in the one undo step of an edit; refusals change nothing
//   reading    a dynamic band is not known, the ones beside it are; switched off it is known again, whatever still hangs on its part
//   place      what comes before a dynamic band is an estimate; before one that is switched off it is exact
//   without    an edit of a static band beside a dynamic one is told; one of the dynamic band is not
#include <doctest/doctest.h>

#include <cmath>
#include <span>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/model.h"
#include "pq/document/paint_eq.h"
#include "pq/document/store.h"

using namespace pq::doc;
using pq::kPpq;
using pq::Ticks;

namespace {

struct Doc {
  DocumentStore store;
  TrackId track;
  Doc() { track = step(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0); }
  const Project& doc() const { return *store.current(); }
  ops::Edit step(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE_FALSE(e->empty());
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    REQUIRE(store.dispatch(e->command).ok());
    CHECK(store.history().cursor() == cursor + 1);
    const Snapshot after = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *after);
    return *e;
  }
  ops::EditResult paint(const ops::PaintBandEdit& b, DeviceId eq = {}) {
    return ops::paintBands(doc(), store.ids(), PaintTarget(track, eq), std::span(&b, 1), "EQ Line");
  }
  DeviceId line(double hz, double db, bool dynamic = false, double threshold = -30.0) {
    ops::PaintBandEdit b;
    b.hz = hz, b.gainDb = db;
    if (dynamic) b.dynamic = true, b.thresholdDb = threshold;
    return step(paint(b)).devices.at(1);
  }
  void set(DeviceId band, bool dynamic) {
    ops::PaintBandEdit b;
    b.band = band, b.dynamic = dynamic;
    step(paint(b));
  }
  PaintEq eq(DeviceId of = {}) const {
    const std::optional<PaintEq> e = paintEq(doc(), PaintTarget(track, of));
    REQUIRE(e.has_value());
    return *e;
  }
  PaintBand band(DeviceId id, DeviceId of = {}) const {
    for (const PaintBand& b : eq(of).bands)
      if (b.id == id) return b;
    FAIL("no such band");
    return {};
  }
};

std::vector<Breakpoint> stretch(BandRole role, double from, double to) {
  return {{Ticks{4 * kPpq}, static_cast<float>(paintPosition(role, from)), 0.0f, {}}, {Ticks{8 * kPpq}, static_cast<float>(paintPosition(role, to)), 0.0f, {}}};
}

}  // namespace

TEST_CASE("VS.11 paint EQ: a dynamic line is one step; it is not known, the lines beside it are; a new one is static") {
  Doc d;
  const DeviceId still = d.line(200.0, 3.0), moves = d.line(2000.0, -9.0, true, -42.0);
  const PaintBand b = d.band(moves);
  CHECK(b.dynamic);
  CHECK_FALSE(b.known);
  CHECK(b.still());
  CHECK(b.gain.at(0.0) == doctest::Approx(-9.0));
  CHECK(b.threshold.at(0.0) == doctest::Approx(-42.0).epsilon(1e-6));
  const BandInfo info = *bandInfo(d.doc(), moves);
  CHECK(b.share == info.dynamics);
  CHECK(b.sidechain == info.sidechain);
  CHECK(b.threshold.block == info.threshold);
  CHECK_FALSE(d.band(still).dynamic);
  CHECK(d.band(still).known);
  CHECK_FALSE(d.band(still).threshold.block.valid());
  CHECK(d.eq().exact());
  CHECK_FALSE(d.eq().told());
  CHECK(d.eq().bands.size() == 2);
  // The curve is the block's own.
  for (const double db : {-80.0, -33.3, 0.0}) CHECK(paintUnits(BandRole::Threshold, paintPosition(BandRole::Threshold, db)) == doctest::Approx(db).epsilon(1e-6));
  // Its Threshold alone; then static, and known, again.
  ops::PaintBandEdit t;
  t.band = moves, t.thresholdDb = -120.0;
  d.step(d.paint(t));
  CHECK(d.band(moves).threshold.at(0.0) == doctest::Approx(kBandThresholdMinDb));
  d.set(moves, false);
  CHECK_FALSE(d.band(moves).dynamic);
  CHECK(d.band(moves).known);
  CHECK(d.eq().told());
}

TEST_CASE("VS.11 paint EQ: a stroke moves Gain and Threshold; refusals change nothing") {
  Doc d;
  const DeviceId moves = d.line(500.0, 0.0, true), still = d.line(5000.0, 0.0);
  ops::PaintBandEdit s;
  s.band = moves;
  s.stretches.emplace_back();
  s.stretches[0].gain = stretch(BandRole::Gain, -12.0, -6.0);
  s.stretches[0].threshold = stretch(BandRole::Threshold, -40.0, -20.0);
  d.step(d.paint(s));
  const PaintBand b = d.band(moves);
  CHECK_FALSE(b.still());
  CHECK(b.gain.at(6.0 * kPpq) == doctest::Approx(-9.0).epsilon(1e-3));
  CHECK(b.threshold.at(6.0 * kPpq) == doctest::Approx(-30.0).epsilon(1e-3));
  CHECK(b.threshold.at(20.0 * kPpq) == doctest::Approx(kBandThresholdDb).epsilon(1e-6));  // (the knob's, outside)
  // By hand: the knob's.
  std::vector<PaintEq> eqs = paintEqs(d.doc(), d.track);
  const ParamRef hand = ParamRef::device(b.threshold.block, kValueParam);
  playKnobs(eqs, std::span(&hand, 1));
  for (const PaintBand& x : eqs.at(0).bands)
    if (x.id == moves) CHECK(x.threshold.at(6.0 * kPpq) == doctest::Approx(kBandThresholdDb).epsilon(1e-6));
  // Off: the lane of its Threshold is not heard, that of its Gain is known.
  d.set(moves, false);
  CHECK(d.band(moves).known);
  CHECK_FALSE(d.band(moves).still());
  const Snapshot before = d.store.current();
  s.band = still, s.stretches[0].gain.clear();
  CHECK_FALSE(d.paint(s).ok());
  ops::PaintBandEdit t;
  t.band = still, t.thresholdDb = -20.0;
  CHECK_FALSE(d.paint(t).ok());
  t = {};
  t.type = 0u, t.dynamic = true;  // a low pass has no gain
  CHECK_FALSE(d.paint(t).ok());
  t = {};
  t.band = moves, t.thresholdDb = std::nan("");
  CHECK_FALSE(d.paint(t).ok());
  CHECK(*d.store.current() == *before);
}

TEST_CASE("VS.11 paint EQ: what comes before a dynamic band is an estimate, before one that is switched off it is exact") {
  Doc d;
  const DeviceId first = test_blocks::addModule(d.store, d.track, "eq"), second = test_blocks::addModule(d.store, d.track, "eq");
  CHECK(d.eq(first).place == EqPlace::Clear);
  const DeviceId band = d.eq(second).bands.at(1).id;
  ops::PaintBandEdit b;
  b.band = band, b.dynamic = true;
  d.step(d.paint(b, second));
  CHECK(d.eq(first).place == EqPlace::Under);
  CHECK(d.eq(second).place == EqPlace::Clear);
  b.dynamic = false;
  d.step(d.paint(b, second));
  CHECK(d.eq(first).place == EqPlace::Clear);
  CHECK(d.eq(second).told());
}

TEST_CASE("VS.11 paint EQ: without what is known, a static band's edit beside a dynamic one makes no difference, a dynamic one's does") {
  Doc d;
  const DeviceId still = d.line(200.0, 3.0), moves = d.line(2000.0, -9.0, true);
  const auto rest = [&] { return withoutPaintEqs(d.doc(), d.track); };
  const Project was = rest();
  ops::PaintBandEdit e;
  e.band = still, e.gainDb = -4.0, e.hz = 3000.0;
  d.step(d.paint(e));
  CHECK(rest() == was);
  (void)d.line(9000.0, 6.0);
  CHECK(rest() == was);
  for (const int what : {0, 1, 2, 3}) {
    CAPTURE(what);
    ops::PaintBandEdit m;
    m.band = moves;
    if (what == 0) m.thresholdDb = -50.0;
    if (what == 1) m.gainDb = -3.0;
    if (what == 2) m.hz = 2500.0;
    if (what == 3) m.dynamic = false;
    d.step(d.paint(m));
    CHECK_FALSE(rest() == was);
    REQUIRE(d.store.undo());
    CHECK(rest() == was);
  }
}
