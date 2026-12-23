// VS.11 (pq/document/edit_eq_brush.h "DYNAMIC"): brush strokes whose bands answer to the sound.
//   bands       a dynamic stroke and a static one never share a band, dynamic ones that do not meet do; the Threshold is written
//               over its stretch as Frequency and Q are, on the knob while the band has only that stroke
//   moved       it takes its Threshold along; the mark of a band, one undo step, saved and loaded as itself
//   turned      static, and dynamic with other thresholds: the gain, the frequency and the Q are what they were
//   refused     an endless one, a number of thresholds that does not fit
//   room        the free bands of its own kind and those that are not made yet
//   sidechain   a new stroke never goes into a band that has one; one that hears one keeps it, wherever it is moved
//   the panel   what else can be set there for a band: drawing never takes over what the user can't see in the strip, moving never changes
//               anything but place
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/edit_automation.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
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
  TrackId another(const char* name) {
    const auto t = ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, name);
    step(t);
    return t->tracks.at(0);
  }
  PaintBand band(DeviceId id) const {
    for (const PaintBand& b : eq().bands)
      if (b.id == id) return b;
    FAIL("the band is gone");
    return {};
  }
  // What the picker in the EQ's panel does.
  void listen(DeviceId id, TrackId to) {
    for (const ops::CableSource& s : ops::cableSources(doc(), track, band(id).sidechain))
      if (s.track == to && !s.post) return step(ops::setCableSource(doc(), store.ids(), nullptr, band(id).sidechain, std::string(kMainPort), s.ends));
    FAIL("no such source");
  }
  // The track a band hears instead of its own sound (invalid: none).
  TrackId heard(DeviceId id) const {
    const PaintBand b = band(id);
    REQUIRE(b.hears.size() <= 1);
    return b.hears.empty() ? TrackId{} : ops::sourceTrackOf(doc(), b.hears[0].cable)->id;
  }
  // The stroke that begins there, and its band.
  PaintedStroke at(Ticks beat) const {
    for (const PaintedStroke& s : strokes())
      if (s.from == beat * kBeat) return s;
    FAIL("no stroke there");
    return {};
  }
  DeviceId bandAt(Ticks beat) const { return at(beat).parts.at(0).band; }
  // The band's controls, as in the EQ's panel.
  void turn(DeviceId id, DeviceId BandInfo::*block, double units) {
    const DeviceId v = (*bandInfo(doc(), id)).*block;
    const Device* b = findDevice(doc(), v).device;
    REQUIRE(b != nullptr);
    const pq::dsp::Curve& c = *b->curve(kValueParam);
    step(ops::setDeviceParam(doc(), v, std::string(kValueParam), pq::dsp::curvePosition(c, pq::dsp::curveOutput(c, units))));
  }
  void mix(DeviceId id, double position) { step(ops::setDeviceParam(doc(), groupMixBlockOf(*findTrackPtr(doc(), track), id)->id, std::string(kValueParam), position)); }
  // One of them drawn at `units` from `a` to `b` beats.
  void automate(DeviceId id, std::vector<Breakpoint> ops::PaintStretch::*what, const pq::dsp::Curve& c, double units, Ticks a, Ticks b) {
    const auto at = static_cast<float>(pq::dsp::curvePosition(c, pq::dsp::curveOutput(c, units)));
    ops::PaintBandEdit e;
    e.band = id;
    e.stretches.emplace_back();
    e.stretches[0].*what = {{a * kBeat, at, 0.0f, {}}, {b * kBeat, at, 0.0f, {}}};
    step(ops::paintBands(doc(), store.ids(), track, std::span(&e, 1), "automation"));
  }
  void move(Ticks from, Ticks to) { step(ops::moveStroke(doc(), store.ids(), track, at(from), (to - from) * kBeat, 0.0)); }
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
  CHECK(no.error().message == noStrokeRoom(d.eq(), 9 * kBeat, 11 * kBeat));
  CHECK(no.error().message.find("sidechain") == std::string::npos);
  d.paint(dab({900.0}, -6.0, 9, 11), {-30.0});
  CHECK(d.eq().bands.size() == kMaxBandsPerChain);
}

TEST_CASE("VS.13 eq strokes: a new one never goes into a band with a sidechain, one that hears one keeps it") {
  Doc d;
  const TrackId kick = d.another("Kick"), hat = d.another("Hat");
  for (const Ticks at : {0, 8, 16}) d.paint(dab({500.0}, -6.0, at, at + 4), {-30.0});
  REQUIRE(d.eq().bands.size() == 1);
  const DeviceId a = d.bandAt(0);
  const PaintEq was = d.eq();
  CHECK(d.heard(a) == TrackId{});
  d.listen(a, kick);
  CHECK(d.heard(a) == kick);
  CHECK_FALSE(d.band(a).moved);
  CHECK_FALSE(d.eq() == was);  // (it does not sound the same)

  // Drawn: into one of its own, the next one too, and static ones do not care.
  CHECK(strokeRoom(d.eq(), 32 * kBeat, 36 * kBeat, true) == kMaxBandsPerChain - 1);
  d.paint(dab({500.0}, -6.0, 32, 36), {-30.0});
  const DeviceId plain = d.bandAt(32);
  CHECK(plain != a);
  CHECK(d.heard(plain) == TrackId{});
  CHECK(strokeRoom(d.eq(), 40 * kBeat, 44 * kBeat, true) == kMaxBandsPerChain - 1);
  d.paint(dab({500.0}, -6.0, 40, 44), {-30.0});
  CHECK(d.bandAt(40) == plain);
  CHECK(d.eq().bands.size() == 2);

  // Moved, louder, with another threshold: in its own band where that is free.
  d.move(0, 24);
  CHECK(d.bandAt(24) == a);
  d.step(ops::setStrokeThreshold(d.doc(), d.store.ids(), d.track, d.at(24), std::array{-20.0}));
  CHECK(d.bandAt(24) == a);
  CHECK(d.heard(a) == kick);
  // Where another stroke of that band is: not into the plain one, which is free there, but into a new one with the same sidechain.
  d.move(24, 8);
  CHECK(d.eq().bands.size() == 3);
  std::vector<DeviceId> there;
  for (const PaintedStroke& s : d.strokes())
    if (s.from == 8 * kBeat)
      for (const PaintedStroke::Part& p : s.parts) there.push_back(p.band);
  REQUIRE(there.size() == 2);
  const DeviceId second = there[0] == a ? there[1] : there[0];
  CHECK(second != plain);
  CHECK(d.heard(second) == kick);
  CHECK(sameHearing(d.band(second).hears, d.band(a).hears));
  CHECK_FALSE(d.band(second).moved);
  CHECK(d.band(second).strokes);
  // Bands that hear the same are shared, those that hear another track are not.
  d.paint(dab({500.0}, -6.0, 48, 52));
  d.move(16, 20);
  CHECK(d.bandAt(20) == a);
  d.listen(second, hat);
  CHECK_FALSE(sameHearing(d.band(second).hears, d.band(a).hears));
  const size_t bands = d.eq().bands.size();
  d.step(ops::deleteStroke(d.doc(), d.store.ids(), d.track, d.at(32)));
  d.move(40, 9);  // (over both: the plain one's own band)
  CHECK(d.bandAt(9) == plain);
  CHECK(d.eq().bands.size() == bands);
}

TEST_CASE("VS.13 eq strokes: moved out of the way of its own band into another one that hears the same") {
  Doc d;
  const TrackId kick = d.another("Kick");
  for (const Ticks at : {0, 8, 16}) d.paint(dab({500.0}, -6.0, at, at + 4), {-30.0});
  const DeviceId a = d.bandAt(0);
  d.listen(a, kick);
  d.move(0, 9);  // (meets the second one: a band of its own)
  const DeviceId second = d.bandAt(9);
  REQUIRE(second != a);
  REQUIRE(d.eq().bands.size() == 2);
  d.move(8, 17);  // (meets the third one: the second band is free there)
  CHECK(d.bandAt(17) == second);
  CHECK(d.eq().bands.size() == 2);
  CHECK(d.heard(second) == kick);
}

TEST_CASE("VS.13 eq strokes: one of whose bands one is given a sidechain is two from then on, each moved with what it hears") {
  Doc d;
  const TrackId kick = d.another("Kick");
  d.paint(dab({200.0, 2000.0}, 6.0, 4, 8), {-30.0, -50.0});
  REQUIRE(d.strokes().size() == 1);
  const DeviceId low = d.strokes()[0].parts[0].band, high = d.strokes()[0].parts[1].band;
  d.listen(high, kick);
  REQUIRE(d.strokes().size() == 2);
  for (const PaintedStroke& s : d.strokes()) CHECK(s.parts.size() == 1);
  d.listen(low, kick);
  CHECK(d.strokes().size() == 1);
  d.move(4, 12);
  CHECK(d.eq().bands.size() == 2);
  CHECK(d.heard(low) == kick);
  CHECK(d.heard(high) == kick);
}

TEST_CASE("VS.13 eq strokes: static turned dynamic hears its own sound, whatever free band there is; back and forth it loses the sidechain") {
  Doc d;
  const TrackId kick = d.another("Kick");
  d.paint(dab({500.0}, -6.0, 0, 4), {-30.0});
  const DeviceId a = d.bandAt(0);
  d.listen(a, kick);
  d.paint(dab({500.0}, -6.0, 8, 12));
  const auto turn = [&](Ticks at, std::vector<double> t) { d.step(ops::setStrokeThreshold(d.doc(), d.store.ids(), d.track, d.at(at), t)); };
  turn(8, {-40.0});
  CHECK(d.bandAt(8) != a);
  CHECK(d.heard(d.bandAt(8)) == TrackId{});
  CHECK(d.heard(a) == kick);
  turn(0, {});
  CHECK_FALSE(d.at(0).threshold().has_value());
  turn(0, {-40.0});
  CHECK(d.heard(d.bandAt(0)) == TrackId{});
}

TEST_CASE("VS.13 eq strokes: an EQ whose only free bands have a sidechain has no room, and says so") {
  Doc d;
  const TrackId kick = d.another("Kick");
  std::vector<ops::PaintBandEdit> lines(kMaxBandsPerChain - 1);
  for (size_t i = 0; i < lines.size(); ++i) lines[i].hz = 100.0 * static_cast<double>(i + 1), lines[i].gainDb = -1.0;
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, lines, "EQ Lines"));
  d.paint(dab({500.0}, -6.0, 0, 4), {-30.0});
  const DeviceId a = d.bandAt(0);
  CHECK(strokeRoom(d.eq(), 8 * kBeat, 12 * kBeat, true) == 1);
  d.listen(a, kick);
  CHECK(strokeRoom(d.eq(), 8 * kBeat, 12 * kBeat, true) == 0);
  const auto no = ops::paintStroke(d.doc(), d.store.ids(), d.track, dab({500.0}, -6.0, 8, 12), std::array{-30.0});
  REQUIRE_FALSE(no.ok());
  CHECK(no.error().message == noStrokeRoom(d.eq(), 8 * kBeat, 12 * kBeat, true));
  CHECK(no.error().message.find("another sidechain") != std::string::npos);
  CHECK(noStrokeRoom(d.eq(), 0, 4 * kBeat, true).find("sidechain") == std::string::npos);  // (it is in use there)
  d.move(0, 8);  // (its own)
  CHECK(d.bandAt(8) == a);
  CHECK(d.heard(a) == kick);
}

TEST_CASE("VS.13 eq strokes: drawing never takes over what the user can't see in the strip") {
  // The band of a dynamic stroke, changed; whether the next stroke goes into it.
  const auto taken = [](auto&& change) {
    Doc d;
    d.paint(dab({500.0}, -6.0, 0, 4), {-30.0});
    const DeviceId a = d.bandAt(0);
    change(d, a);
    const uint32_t room = strokeRoom(d.eq(), 8 * kBeat, 12 * kBeat, true);
    d.paint(dab({500.0}, -6.0, 8, 12), {-30.0});
    CHECK(d.eq().bands.size() == (d.bandAt(8) == a ? 1u : 2u));
    CHECK(room == (d.bandAt(8) == a ? kMaxBandsPerChain : kMaxBandsPerChain - 1));
    CHECK(d.band(d.bandAt(8)).ratio.at(10.0 * kBeat) == doctest::Approx(kBandRatio));
    return d.bandAt(8) == a;
  };
  const auto value = [](DeviceId BandInfo::*block, double units) { return [=](Doc& d, DeviceId a) { d.turn(a, block, units); }; };
  CHECK(taken([](Doc&, DeviceId) {}));
  CHECK_FALSE(taken(value(&BandInfo::ratio, 2.0)));
  CHECK(taken([](Doc& d, DeviceId a) { d.turn(a, &BandInfo::ratio, 2.0), d.turn(a, &BandInfo::ratio, kBandRatio); }));
  CHECK_FALSE(taken([](Doc& d, DeviceId a) { d.automate(a, &ops::PaintStretch::ratio, bandRatioCurve(), 2.0, 0, 2); }));  // (at 4 again where the new one is)
  CHECK_FALSE(taken([](Doc& d, DeviceId a) { d.mix(a, 0.5); }));
  CHECK_FALSE(taken([](Doc& d, DeviceId a) { d.step(ops::setBandType(d.doc(), a, 5)); }));
  CHECK_FALSE(taken([](Doc& d, DeviceId a) { d.step(ops::setBandType(d.doc(), a, 1)); }));
  CHECK_FALSE(taken([](Doc& d, DeviceId a) { d.step(ops::setBandBypass(d.doc(), a, true)); }));
  // The exception: when it acts, not what it does.
  CHECK(taken(value(&BandInfo::attack, 0.030)));
  CHECK(taken(value(&BandInfo::release, 0.400)));

  // Nothing but such a band is free: it says so.
  Doc d;
  std::vector<ops::PaintBandEdit> lines(kMaxBandsPerChain - 1);
  for (size_t i = 0; i < lines.size(); ++i) lines[i].hz = 100.0 * static_cast<double>(i + 1), lines[i].gainDb = -1.0;
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, lines, "EQ Lines"));
  d.paint(dab({500.0}, -6.0, 0, 4), {-30.0});
  d.turn(d.bandAt(0), &BandInfo::ratio, 2.0);
  CHECK(strokeRoom(d.eq(), 8 * kBeat, 12 * kBeat, true) == 0);
  const auto no = ops::paintStroke(d.doc(), d.store.ids(), d.track, dab({500.0}, -6.0, 8, 12), std::array{-30.0});
  REQUIRE_FALSE(no.ok());
  CHECK(no.error().message == noStrokeRoom(d.eq(), 8 * kBeat, 12 * kBeat, true));
  CHECK(no.error().message.find("set differently") != std::string::npos);
  CHECK(no.error().message.find("sidechain") == std::string::npos);
}

TEST_CASE("VS.13 eq strokes: moving never changes anything but place, in its own band, in a copy of it and in one that is set like it") {
  Doc d;
  const TrackId kick = d.another("Kick");
  for (const Ticks at : {0, 8, 16}) d.paint(dab({500.0}, -6.0, at, at + 4), {-30.0});
  const DeviceId a = d.bandAt(0);
  d.step(ops::setBandType(d.doc(), a, 5));  // a low shelf
  d.turn(a, &BandInfo::ratio, 2.0);
  d.turn(a, &BandInfo::attack, 0.030);
  d.turn(a, &BandInfo::release, 0.400);
  d.listen(a, kick);
  const auto kept = [&](Ticks beat) {
    const PaintedStroke s = d.at(beat);
    REQUIRE(s.parts.size() == 1);
    CHECK(s.to == (beat + 4) * kBeat);
    CHECK(s.db() == doctest::Approx(-6.0).epsilon(0.001));
    CHECK(s.parts[0].hz == doctest::Approx(500.0).epsilon(0.002));
    CHECK(s.threshold().value_or(0.0) == doctest::Approx(-30.0).epsilon(0.001));
    const PaintBand b = d.band(s.parts[0].band);
    CHECK(b.type == 5);
    CHECK(b.ratio.at(0.0) == doctest::Approx(2.0).epsilon(0.001));
    CHECK(b.attack.at(0.0) == doctest::Approx(0.030).epsilon(0.001));
    CHECK(b.release.at(0.0) == doctest::Approx(0.400).epsilon(0.001));
    CHECK(d.heard(b.id) == kick);
    CHECK(b.strokes);
    CHECK_FALSE(b.moved);
    return b.id;
  };
  d.move(0, 24);
  CHECK(kept(24) == a);
  d.step(ops::setStrokeThreshold(d.doc(), d.store.ids(), d.track, d.at(24), std::array{-20.0}));
  d.step(ops::setStrokeThreshold(d.doc(), d.store.ids(), d.track, d.at(24), std::array{-30.0}));
  CHECK(kept(24) == a);
  // Another one of that band is in the way: a copy, for all that need one.
  d.move(24, 9);
  const DeviceId copy = kept(9);
  CHECK(copy != a);
  CHECK(d.eq().bands.size() == 2);
  CHECK(findDevice(d.doc(), copy).device->name != findDevice(d.doc(), a).device->name);
  CHECK(kept(8) == a);
  d.move(8, 17);
  CHECK(kept(17) == copy);
  CHECK(kept(16) == a);
  CHECK(d.eq().bands.size() == 2);
  // The copy is a band of its own: turned, those in it do as it says, and it is not like the other any more.
  d.turn(copy, &BandInfo::attack, 0.001);
  CHECK(d.band(a).attack.at(0.0) == doctest::Approx(0.030).epsilon(0.001));
  d.move(16, 10);
  CHECK(kept(10) == a);
  d.paint(dab({500.0}, -6.0, 32, 36), {-30.0});  // (and new ones go into neither)
  CHECK(d.band(d.bandAt(32)).type == 4);
  CHECK(d.eq().bands.size() == 3);
}

TEST_CASE("VS.13 eq strokes: moving never changes anything but place, of a static one either") {
  Doc d;
  for (const Ticks at : {0, 8}) d.paint(dab({500.0}, -6.0, at, at + 4));
  const DeviceId a = d.bandAt(0);
  d.step(ops::setBandType(d.doc(), a, 6));
  d.step(ops::setBandStages(d.doc(), a, 3));
  d.step(ops::moveStroke(d.doc(), d.store.ids(), d.track, d.at(0), 16 * kBeat, 1.0));
  CHECK(d.bandAt(16) == a);
  CHECK(d.at(16).parts[0].hz == doctest::Approx(1000.0).epsilon(0.002));
  d.move(16, 9);
  const PaintBand copy = d.band(d.bandAt(9));
  CHECK(copy.id != a);
  CHECK(copy.type == 6);
  CHECK(copy.stages == 3);
  CHECK(d.at(9).parts[0].hz == doctest::Approx(1000.0).epsilon(0.002));
  CHECK(d.at(8).parts[0].hz == doctest::Approx(500.0).epsilon(0.002));
  // Turned dynamic it is a new one of its Type (one stage: modules_eq.h kBandOneStage).
  d.step(ops::setStrokeThreshold(d.doc(), d.store.ids(), d.track, d.at(9), std::array{-30.0}));
  const PaintBand turned = d.band(d.bandAt(9));
  CHECK(turned.dynamic);
  CHECK(turned.type == 6);
  CHECK(turned.stages == 1);
  CHECK(turned.ratio.at(0.0) == doctest::Approx(kBandRatio));
}

TEST_CASE("VS.13 eq strokes: moving never changes anything but place: the automation of its band") {
  Doc d;
  for (const Ticks at : {0, 8, 16}) d.paint(dab({500.0}, -6.0, at, at + 4), {-30.0});
  const DeviceId a = d.bandAt(0);
  d.automate(a, &ops::PaintStretch::ratio, bandRatioCurve(), 2.0, 0, 4);
  d.automate(a, &ops::PaintStretch::attack, bandAttackCurve(), 0.050, 0, 4);
  d.automate(a, &ops::PaintStretch::release, bandReleaseCurve(), 1.0, 8, 12);
  CHECK_FALSE(d.band(a).moved);
  const auto kept = [&](Ticks beat, double ratio, double attack, double release) {
    const PaintBand b = d.band(d.bandAt(beat));
    for (const double at : {0.0, 2.0, 3.99}) {  // (at the end itself the lane may be back at the knob's)
      const double t = (static_cast<double>(beat) + at) * kBeat;
      CHECK(b.ratio.at(t) == doctest::Approx(ratio).epsilon(0.001));
      CHECK(b.attack.at(t) == doctest::Approx(attack).epsilon(0.001));
      CHECK(b.release.at(t) == doctest::Approx(release).epsilon(0.001));
    }
    return b.id;
  };
  CHECK(kept(0, 2.0, 0.050, kBandReleaseSeconds) == a);
  d.move(0, 24);
  CHECK(kept(24, 2.0, 0.050, kBandReleaseSeconds) == a);
  CHECK(kept(8, kBandRatio, kBandAttackSeconds, 1.0) == a);
  CHECK(kept(16, kBandRatio, kBandAttackSeconds, kBandReleaseSeconds) == a);
  d.move(24, 9);
  CHECK(kept(9, 2.0, 0.050, kBandReleaseSeconds) != a);
  CHECK(kept(8, kBandRatio, kBandAttackSeconds, 1.0) == a);
  d.move(8, 32);
  CHECK(kept(32, kBandRatio, kBandAttackSeconds, 1.0) == a);

  // (Of a band that is not dynamic there is none.)
  d.paint(dab({500.0}, -6.0, 40, 44));
  ops::PaintBandEdit e;
  e.band = d.bandAt(40);
  e.stretches.emplace_back();
  e.stretches[0].ratio = {{0, 0.5f, 0.0f, {}}, {kBeat, 0.5f, 0.0f, {}}};
  const auto no = ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&e, 1), "no");
  REQUIRE_FALSE(no.ok());
  CHECK(no.error().message.find("Ratio") != std::string::npos);
}

TEST_CASE("VS.13 eq strokes: moving never changes anything but place: what else is in its band, or moves it") {
  Doc d;
  for (const Ticks at : {0, 8}) d.paint(dab({500.0}, -6.0, at, at + 4), {-30.0});
  const DeviceId a = d.bandAt(0);
  d.mix(a, 0.5);
  const DeviceId lfo = test_blocks::addModule(d.store, d.track, "lfo", ops::kOffPath);
  const auto cable = ops::connectDepthWire(d.doc(), d.store.ids(), lfo, "y", d.band(a).q.block, std::string(kValueParam), 0.25);
  d.step(cable);
  const auto lane = [&](ParamRef on, std::string name, std::vector<float> values) {
    auto l = std::make_shared<AutomationLane>();
    l->id = d.store.ids().lane();
    l->param = on;
    l->paramName = std::move(name);
    for (size_t i = 0; i < values.size(); ++i) l->points.push_back({static_cast<Ticks>(i) * 4 * kBeat, values[i], 0.0f, d.store.ids().breakpoint()});
    REQUIRE(d.store.dispatch(AddAutomationLane{d.track, std::move(l)}).ok());
  };
  lane(ParamRef::wireAmount(cable->wires.at(0)), "", {0.1f, 0.3f});
  lane(ParamRef::device(groupMixBlockOf(*findTrackPtr(d.doc(), d.track), a)->id, kValueParam), std::string(kValueParam), {0.5f, 0.75f, 0.25f});
  CHECK(d.band(a).moved);
  d.move(0, 24);
  CHECK(d.bandAt(24) == a);
  CHECK(d.eq().bands.size() == 1);
  d.move(24, 9);
  const DeviceId copy = d.bandAt(9);
  REQUIRE(copy != a);
  CHECK(d.band(copy).moved);
  // What is in it, with the automation, and the cable from outside, with its own.
  const Track& t = *findTrackPtr(d.doc(), d.track);
  const auto of = [&](DeviceId band) {
    struct Has {
      double mix = 0.0;
      std::vector<Breakpoint> mixLane, depthLane;
      std::vector<std::pair<DeviceId, double>> cables;
    } out;
    const Device* m = groupMixBlockOf(t, band);
    REQUIRE(m != nullptr);
    out.mix = m->param(kValueParam)->value;
    WireId into;
    for (const Wire& w : wiresOf(d.doc()))
      if (w.to == d.band(band).q.block && w.from.valid()) out.cables.emplace_back(w.from, w.amount), into = w.id;
    for (const LanePtr& l : t.lanes) {
      if (l->param == ParamRef::device(m->id, kValueParam)) out.mixLane = l->points;
      if (l->param == ParamRef::wireAmount(into)) out.depthLane = l->points;
    }
    return out;
  };
  const auto same = [](const std::vector<Breakpoint>& x, const std::vector<Breakpoint>& y) {
    return std::equal(x.begin(), x.end(), y.begin(), y.end(), [](const Breakpoint& p, const Breakpoint& q) { return p.tick == q.tick && p.value == q.value && p.id != q.id; });
  };
  const auto was = of(a), is = of(copy);
  CHECK(was.mix == is.mix);
  REQUIRE(is.cables.size() == 1);
  CHECK(is.cables == was.cables);
  CHECK(is.mixLane.size() == 3);
  CHECK(same(was.mixLane, is.mixLane));
  CHECK(is.depthLane.size() == 2);
  CHECK(same(was.depthLane, is.depthLane));
  // Its own band is where the other one is; the copy stays when its stroke goes (the user made something of it).
  CHECK(d.bandAt(8) == a);
  d.move(9, 8 + 8);
  CHECK(d.bandAt(16) == copy);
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
