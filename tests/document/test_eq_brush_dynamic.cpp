// VS.11 (pq/document/edit_eq_brush.h "DYNAMIC"): brush strokes whose bands answer to the sound.
//   bands       a dynamic stroke and a static one never share a band, dynamic ones that do not meet do; the Threshold is written
//               over its stretch as Frequency and Q are, on the knob while the band has only that stroke
//   moved       it takes its Threshold along; the mark of a band, one undo step, saved and loaded as itself
//   turned      static, and dynamic with other thresholds: the gain, the frequency and the Q are what they were
//   refused     an endless one, a number of thresholds that does not fit
//   room        the free bands of its own kind and those that are not made yet
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/edit_automation.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

using namespace pq::doc;
using pq::kPpq;
using pq::Ticks;

namespace {

constexpr Ticks kBeat = kPpq;

float pos(BandRole r, double units) { return static_cast<float>(paintPosition(r, units)); }

// One soft dab for each of `hz`, from `a` to `b` beats.
BrushFit dab(std::vector<double> hz, double db, Ticks a, Ticks b) {
  BrushFit f;
  f.from = a * kBeat, f.to = b * kBeat;
  for (const double x : hz) {
    BrushTrack t;
    t.frequency = {{f.from, pos(BandRole::Frequency, x), 0.0f, {}}};
    t.q = {{f.from, pos(BandRole::Q, 2.0), 0.0f, {}}};
    t.gain = {{f.from, 0.5f, 0.0f, {}}, {(f.from + f.to) / 2, pos(BandRole::Gain, db), 0.0f, {}}, {f.to, 0.5f, 0.0f, {}}};
    f.tracks.push_back(std::move(t));
  }
  return f;
}

struct Doc {
  DocumentStore store;
  TrackId track;
  Doc() {
    const auto t = ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A");
    REQUIRE(t.ok());
    REQUIRE(store.dispatch(t->command).ok());
    track = t->tracks.at(0);
  }
  const Project& doc() const { return *store.current(); }
  void step(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE_FALSE(e->empty());
    const Snapshot before = store.current();
    REQUIRE(store.dispatch(e->command).ok());
    const Snapshot after = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *after);
    const auto text = serializeProject(doc());
    REQUIRE(text.ok());
    const auto back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == doc());
  }
  void paint(const BrushFit& f, std::vector<double> thresholds = {}) { step(ops::paintStroke(doc(), store.ids(), track, f, thresholds)); }
  PaintEq eq() const {
    const auto e = paintEq(doc(), track);
    REQUIRE(e.has_value());
    return *e;
  }
  std::vector<PaintedStroke> strokes() const { return paintedStrokes(eq()); }
};

}  // namespace

TEST_CASE("VS.11 eq strokes: dynamic ones have bands of their own and write the Threshold over their stretch") {
  Doc d;
  d.paint(dab({500.0}, -6.0, 0, 4));
  d.paint(dab({500.0}, -6.0, 8, 12), {-32.0});  // (the static band is free there)
  PaintEq e = d.eq();
  REQUIRE(e.bands.size() == 2);
  CHECK_FALSE(e.bands[0].dynamic);
  CHECK(e.bands[1].dynamic);
  CHECK(e.bands[1].strokes);
  CHECK_FALSE(e.bands[1].moved);
  CHECK_FALSE(e.bands[1].known);
  CHECK(e.bands[1].threshold.lane == nullptr);
  CHECK(e.bands[1].threshold.at(0.0) == doctest::Approx(-32.0));

  d.paint(dab({500.0}, -6.0, 16, 20), {-20.0});
  e = d.eq();
  REQUIRE(e.bands.size() == 2);
  REQUIRE(e.bands[1].threshold.lane != nullptr);
  for (const double beat : {8.0, 10.0, 12.0}) CHECK(e.bands[1].threshold.at(beat * kBeat) == doctest::Approx(-32.0).epsilon(0.001));
  for (const double beat : {16.0, 18.0, 20.0}) CHECK(e.bands[1].threshold.at(beat * kBeat) == doctest::Approx(-20.0).epsilon(0.001));
  CHECK(e.bands[1].frequency.lane == nullptr);
  CHECK(e.bands[1].still() == false);
  d.paint(dab({500.0}, -6.0, 16, 20));  // a static one at the same time: the static band
  CHECK(d.eq().bands.size() == 2);
  d.paint(dab({500.0}, -6.0, 17, 19), {-25.0});  // … and one that meets the dynamic one: another band
  CHECK(d.eq().bands.size() == 3);

  const std::vector<PaintedStroke> all = d.strokes();
  REQUIRE(all.size() == 5);
  CHECK_FALSE(all[0].threshold().has_value());
  CHECK(all[1].threshold().value_or(0.0) == doctest::Approx(-32.0).epsilon(0.001));
  CHECK(std::count_if(all.begin(), all.end(), [](const PaintedStroke& s) { return s.threshold().has_value(); }) == 3);
}

TEST_CASE("VS.11 eq strokes: a dynamic one moved takes its thresholds along, and one that is alone keeps them on the knobs") {
  Doc d;
  d.paint(dab({200.0, 2000.0}, 6.0, 4, 8), {-30.0, -50.0});
  REQUIRE(d.strokes().size() == 1);
  REQUIRE(d.strokes()[0].parts.size() == 2);
  d.step(ops::moveStroke(d.doc(), d.store.ids(), d.track, d.strokes()[0], 4 * kBeat, 1.0));
  const PaintEq e = d.eq();
  REQUIRE(e.bands.size() == 2);
  const PaintedStroke s = d.strokes().at(0);
  CHECK(s.from == 8 * kBeat);
  REQUIRE(s.parts.size() == 2);
  CHECK(s.parts[0].hz == doctest::Approx(400.0).epsilon(0.002));
  CHECK(s.parts[0].threshold.value_or(0.0) == doctest::Approx(-30.0).epsilon(0.001));
  CHECK(s.parts[1].threshold.value_or(0.0) == doctest::Approx(-50.0).epsilon(0.001));
  for (const PaintBand& b : e.bands) CHECK(b.threshold.lane == nullptr);
  // Its only stroke gone, its bands are gone too.
  d.step(ops::deleteStroke(d.doc(), d.store.ids(), d.track, s));
  CHECK(d.eq().bands.empty());
}

TEST_CASE("VS.11 eq strokes: turned static and dynamic, the paint is what it was") {
  Doc d;
  d.paint(dab({300.0, 3000.0}, -9.0, 4, 8));
  const auto looks = [&](std::optional<double> a, std::optional<double> b) {
    const std::vector<PaintedStroke> s = d.strokes();
    REQUIRE(s.size() == 1);
    REQUIRE(s[0].parts.size() == 2);
    CHECK(s[0].from == 4 * kBeat);
    CHECK(s[0].to == 8 * kBeat);
    CHECK(s[0].db() == doctest::Approx(-9.0).epsilon(0.001));
    CHECK(s[0].parts[0].hz == doctest::Approx(300.0).epsilon(0.002));
    CHECK(s[0].parts[1].q == doctest::Approx(2.0).epsilon(0.002));
    CHECK(s[0].parts[0].threshold.has_value() == a.has_value());
    if (a) CHECK(*s[0].parts[0].threshold == doctest::Approx(*a).epsilon(0.001));
    if (b) CHECK(*s[0].parts[1].threshold == doctest::Approx(*b).epsilon(0.001));
    CHECK(d.eq().bands.size() == 2);  // (the ones it left are removed)
  };
  looks({}, {});
  const auto set = [&](std::vector<double> t) { return ops::setStrokeThreshold(d.doc(), d.store.ids(), d.track, d.strokes().at(0), t); };
  d.step(set({-40.0, -48.0}));
  looks(-40.0, -48.0);
  d.step(set({-35.0, -43.0}));
  looks(-35.0, -43.0);
  d.step(set({}));
  looks({}, {});
  CHECK_FALSE(set({-40.0}).ok());
  CHECK_FALSE(ops::paintStroke(d.doc(), d.store.ids(), d.track, dab({300.0}, -9.0, 10, 12), std::array{-1.0, -2.0}).ok());

  // Its lane's end taken away: it has none, and stays what it is.
  const PaintEq e = d.eq();
  for (const PaintBand& b : e.bands) {
    std::vector<BreakpointId> last{b.gain.lane->points.back().id};
    REQUIRE(d.store.dispatch(RemoveBreakpoints{d.track, b.gain.lane->id, last}).ok());
  }
  REQUIRE(d.strokes().at(0).endless);
  const auto no = set({-40.0, -40.0});
  REQUIRE_FALSE(no.ok());
  CHECK(no.error().message.find("no end") != std::string::npos);
}

TEST_CASE("VS.11 eq strokes: the room there is, is that of its own kind") {
  Doc d;
  std::vector<ops::PaintBandEdit> lines(kMaxBandsPerChain - 2);
  for (size_t i = 0; i < lines.size(); ++i) lines[i].hz = 100.0 * static_cast<double>(i + 1), lines[i].gainDb = -1.0;
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, lines, "EQ Lines"));
  CHECK(strokeRoom(d.eq(), 0, 4 * kBeat) == 2);
  CHECK(strokeRoom(d.eq(), 0, 4 * kBeat, true) == 2);  // (bands that are not made yet are of either kind)
  d.paint(dab({500.0}, -6.0, 0, 4));
  d.paint(dab({500.0}, -6.0, 0, 4), {-30.0});
  REQUIRE(d.eq().bands.size() == kMaxBandsPerChain);
  // Beside them: one each. Where only the static one is: a dynamic one again.
  CHECK(strokeRoom(d.eq(), 8 * kBeat, 12 * kBeat) == 1);
  CHECK(strokeRoom(d.eq(), 8 * kBeat, 12 * kBeat, true) == 1);
  d.paint(dab({500.0}, -6.0, 8, 12));
  CHECK(strokeRoom(d.eq(), 8 * kBeat, 12 * kBeat) == 0);
  CHECK(strokeRoom(d.eq(), 8 * kBeat, 12 * kBeat, true) == 1);
  const auto no = ops::paintStroke(d.doc(), d.store.ids(), d.track, dab({900.0}, -6.0, 9, 11));
  REQUIRE_FALSE(no.ok());
  CHECK(no.error().message == noStrokeRoom());
  d.paint(dab({900.0}, -6.0, 9, 11), {-30.0});
  CHECK(d.eq().bands.size() == kMaxBandsPerChain);
}

TEST_CASE("VS.11 eq strokes: a clip moved with its automation: every stroke keeps its Threshold, and what is left does nothing") {
  Doc d;
  const auto track = ops::createTrack(d.doc(), d.store.ids(), TrackKind::Midi, {}, "M");
  REQUIRE(track.ok());
  d.step(track);
  d.track = track->tracks.at(0);
  const auto made = ops::insertEmptyClip(d.doc(), d.store.ids(), d.track, 16 * kBeat, 32 * kBeat);
  d.step(made);
  const ClipRef clip = made->clips.at(0);
  d.paint(dab({500.0}, -6.0, 2, 6), {-32.0});
  d.paint(dab({500.0}, -6.0, 20, 24), {-20.0});
  d.paint(dab({500.0}, -6.0, 30, 34), {-26.0});  // across the clip's end
  REQUIRE(d.eq().bands.size() == 1);
  REQUIRE(d.eq().bands[0].threshold.lane != nullptr);
  d.step(ops::moveClipsBy(d.doc(), d.store.ids(), std::span(&clip, 1), 32 * kBeat, {.copy = false, .moveAutomation = true}));
  const PaintBand b = d.eq().bands.at(0);
  const auto gain = [&](double beat) { return b.gain.at(beat * kBeat); };
  const auto threshold = [&](double beat) { return b.threshold.at(beat * kBeat); };
  for (double beat = 16.1; beat < 31.9; beat += 0.5) CHECK(std::fabs(gain(beat)) < 0.05);  // where the clip was
  CHECK(gain(4.0) == doctest::Approx(-6.0).epsilon(0.001));
  CHECK(threshold(4.0) == doctest::Approx(-32.0).epsilon(0.001));
  CHECK(gain(54.0) == doctest::Approx(-6.0).epsilon(0.001));
  for (const double beat : {52.0, 54.0, 56.0}) CHECK(threshold(beat) == doctest::Approx(-20.0).epsilon(0.001));
  // The two halves of the one across the edge: each where its part of the song is, with its Threshold.
  CHECK(gain(63.9) == doctest::Approx(-5.7).epsilon(0.02));
  CHECK(threshold(63.0) == doctest::Approx(-26.0).epsilon(0.001));
  CHECK(gain(32.1) == doctest::Approx(-5.7).epsilon(0.02));
  CHECK(threshold(33.0) == doctest::Approx(-26.0).epsilon(0.001));
}
