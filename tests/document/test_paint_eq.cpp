// VS.4 / VS.4b / VS.5 (docs/plans/VS.md; pq/document/paint_eq.h): the EQ the Visualizer paints on.
//   which       the chosen one; else the last that was drawn on, whatever comes after it (VS.49); else the last of the chain that is exact, also
//               the user's own; else a new one at the end (after chains side by side), before a limiter that ends it: on a track, a group and
//               the master
//   where       what follows it: gains, filters and EQs leave it exact, what answers to a level makes it an estimate
//   ops         lines and strokes: one undo step each, undone exactly, saved and loaded; refusals change nothing
//   lanes       a stroke's points as they were given, what was outside it kept; a new lane holds the knob outside
//   reading     what the bands are at a tick; a band, the Output and the Mix are each known or not; overridden lanes
//   moved       VS.27: a track that is the same object and has no end of a cable that differs has the same EQs, unless what moves one of
//               its controls comes from another track
//   without     two documents that differ in what is known of exact EQs alone are equal without it
#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/document/model.h"
#include "pq/document/paint_eq.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

using namespace pq::doc;
using pq::kPpq;
using pq::Ticks;

namespace {

struct Doc {
  DocumentStore store;
  TrackId track;
  explicit Doc(TrackKind kind = TrackKind::Audio) { track = step(ops::createTrack(doc(), store.ids(), kind, {}, "A")).tracks.at(0); }
  const Project& doc() const { return *store.current(); }
  // One undo step that undoes exactly, and whose document saves and loads as itself.
  ops::Edit step(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE_FALSE(e->empty());
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    CHECK(store.history().cursor() == cursor + 1);
    const Snapshot after = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *after);
    const auto text = serializeProject(doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    const auto back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == doc());
    return *e;
  }
  DeviceId line(double hz, double db, double q = 1.0) {
    ops::PaintBandEdit b;
    b.hz = hz, b.gainDb = db, b.q = q;
    return step(ops::paintBands(doc(), store.ids(), track, std::span(&b, 1), "EQ Line")).devices.at(1);
  }
  DeviceId line(const PaintTarget& at, double hz, double db) {
    ops::PaintBandEdit b;
    b.hz = hz, b.gainDb = db;
    return step(ops::paintBands(doc(), store.ids(), at, std::span(&b, 1), "EQ Line")).devices.at(0);
  }
  PaintEq eq() const {
    std::optional<PaintEq> e = paintEq(doc(), track);
    REQUIRE(e.has_value());
    return *e;
  }
  const PaintBand band(DeviceId id) const {
    for (const PaintBand& b : eq().bands)
      if (b.id == id) return b;
    FAIL("no such band");
    return {};
  }
  const Track& t() const { return *findTrackPtr(doc(), track); }
};

Breakpoint at(Ticks tick, BandRole role, double units, float curve = 0.0f) {
  return {tick, static_cast<float>(paintPosition(role, units)), curve, {}};
}

}  // namespace

TEST_CASE("VS.4 paint EQ: the first line adds it, last in the chain and without bands of its own; later ones use it") {
  Doc d;
  const DeviceId squash = test_blocks::addModule(d.store, d.track, "compressor");
  const DeviceId users = test_blocks::addModule(d.store, d.track, "eq", 0);  // before the compressor: not the end of the chain
  const Snapshot before = d.store.current();
  CHECK_FALSE(paintEqOf(d.doc(), d.track).valid());
  CHECK(paintRefusal(d.doc(), d.track).empty());
  const DeviceId a = d.line(1000.0, -6.0, 2.0);
  const PaintEq e = d.eq();
  CHECK(e.exact());
  CHECK(e.active);
  CHECK_FALSE(e.nested);
  CHECK_FALSE(e.next.valid());
  CHECK(e.outputDb == doctest::Approx(0.0).epsilon(1e-9));
  REQUIRE(e.bands.size() == 1);
  CHECK(e.bands[0].id == a);
  CHECK(e.bands[0].type == 4);
  CHECK(e.bands[0].still());
  CHECK(e.bands[0].frequency.at(0.0) == doctest::Approx(1000.0));
  CHECK(e.bands[0].q.at(12345.0) == doctest::Approx(2.0));
  CHECK(e.bands[0].gain.at(1e7) == doctest::Approx(-6.0));
  const MainPath path = mainPath(d.doc(), d.t());
  REQUIRE(path.complete);
  REQUIRE(path.blocks.size() == 3);
  CHECK(path.blocks[0]->id == users);
  CHECK(path.blocks[1]->id == squash);
  CHECK(path.blocks[2]->id == e.id);
  // The user's EQ is what it was: the same objects.
  for (const DevicePtr& x : findTrackPtr(*before, d.track)->devices)
    CHECK(findDevice(d.doc(), x->id).device == x.get());

  const DeviceId b = d.line(200.0, 3.0);
  CHECK(d.eq().id == e.id);
  REQUIRE(d.eq().bands.size() == 2);
  CHECK(d.eq().bands[0].id == b);  // (in series by frequency)
  CHECK(d.eq().exact());
  CHECK(ops::ensurePaintEq(d.doc(), d.store.ids(), d.track)->empty());

  // Both, in the order of the signal.
  const std::vector<PaintEq> all = paintEqs(d.doc(), d.track);
  REQUIRE(all.size() == 2);
  CHECK(all[0].id == users);
  CHECK(all[0].place == EqPlace::Under);
  CHECK(all[0].next == squash);
  CHECK(all[0].known);
  CHECK(all[0].bands.size() == 4);
  CHECK(all[1] == d.eq());
}

TEST_CASE("VS.4b paint EQ: the user's own EQ at the end is used; a chosen one before it, a fresh one after it") {
  Doc d;
  const DeviceId first = test_blocks::addModule(d.store, d.track, "eq");
  const DeviceId second = test_blocks::addModule(d.store, d.track, "eq");
  CHECK(paintEqOf(d.doc(), d.track) == second);
  CHECK(d.line(d.track, 700.0, -4.0) == second);
  CHECK(paintEq(d.doc(), d.track)->bands.size() == 5);  // its own four, untouched, and the line
  CHECK(d.line({d.track, first}, 700.0, -4.0) == first);
  CHECK(paintEq(d.doc(), {d.track, first})->bands.size() == 5);
  // One that is gone, or never was there: the track's own choice again.
  CHECK(paintEqOf(d.doc(), {d.track, DeviceId{999999}}) == second);
  const PaintTarget fresh{d.track, {}, true};
  CHECK_FALSE(paintEqOf(d.doc(), fresh).valid());
  const DeviceId third = d.line(fresh, 700.0, -4.0);
  CHECK(third != first);
  CHECK(third != second);
  CHECK(mainPath(d.doc(), d.t()).blocks.back()->id == third);
  CHECK(paintEqOf(d.doc(), {d.track, third, true}) == third);
  CHECK(paintEqOf(d.doc(), d.track) == third);
  CHECK(d.eq().bands.size() == 1);
  // Switched off it is not taken by itself, only when it was chosen.
  REQUIRE(d.store.dispatch(SetDeviceActive{third, false}).ok());
  CHECK(paintEqOf(d.doc(), d.track) == second);
  CHECK(paintEqOf(d.doc(), {d.track, third}) == third);
}

TEST_CASE("VS.4b paint EQ: one in M/S, L/R or rebuilt inside is refused when it was chosen, and passed over when not") {
  Doc d;
  const DeviceId eq = test_blocks::addModule(d.store, d.track, "eq");
  d.step(ops::setEqMode(d.doc(), d.store.ids(), eq, EqMode::MidSide));
  CHECK(paintEq(d.doc(), {d.track, eq})->form == EqForm::Split);
  CHECK(paintRefusal(d.doc(), {d.track, eq}).find("Stereo") != std::string::npos);
  CHECK(paintRefusal(d.doc(), d.track).empty());
  ops::PaintBandEdit b;
  b.hz = 500.0, b.gainDb = -3.0;
  CHECK_FALSE(ops::paintBands(d.doc(), d.store.ids(), {d.track, eq}, std::span(&b, 1), "EQ Line").ok());
  const DeviceId made = d.line(d.track, 500.0, -3.0);
  CHECK(made != eq);
  CHECK(mainPath(d.doc(), d.t()).blocks.back()->id == made);

  Doc r;
  const DeviceId other = test_blocks::addModule(r.store, r.track, "eq");
  const BandInfo band = eqInfo(r.doc(), other)->bands[0][1];
  std::vector<WireId> cut;  // the second band out of the series
  for (const Wire& w : wiresOf(r.doc()))
    if (w.to == band.group && w.param == kMainPort) cut.push_back(w.id);
  REQUIRE(cut.size() == 1);
  REQUIRE(r.store.dispatch(RemoveWire{cut[0]}).ok());
  CHECK(paintEq(r.doc(), {r.track, other})->form == EqForm::Rebuilt);
  CHECK_FALSE(paintRefusal(r.doc(), {r.track, other}).empty());
  CHECK_FALSE(paintEqOf(r.doc(), r.track).valid());
}

TEST_CASE("VS.4b paint EQ: what follows it decides whether it is exact: by what the signal runs through") {
  struct Follower {
    const char* key;
    EqPlace place;
  };
  for (const Follower f : {Follower{"utility", EqPlace::Clear}, Follower{"eq", EqPlace::Clear}, Follower{"multiband_split", EqPlace::Clear},
                           Follower{"auto_filter", EqPlace::Under} /* (its envelope follower) */, Follower{"compressor", EqPlace::Under}, Follower{"limiter", EqPlace::Under}, Follower{"saturator", EqPlace::Under},
                           Follower{"reverb", EqPlace::Under}, Follower{"delay_tap", EqPlace::Under}, Follower{"spectrum", EqPlace::Clear}, Follower{"lufs_meter", EqPlace::Clear},
                           Follower{"tuner", EqPlace::Clear}, Follower{"level_meter", EqPlace::Clear}, Follower{"stereo_imager", EqPlace::Clear},
                           Follower{"auto_pan", EqPlace::Under}, Follower{"chorus", EqPlace::Under}, Follower{"phaser", EqPlace::Under} /* (VS.46: an oscillator moves them) */}) {
    CAPTURE(f.key);
    Doc d;
    const DeviceId eq = test_blocks::addModule(d.store, d.track, "eq");
    CHECK(paintEq(d.doc(), {d.track, eq})->place == EqPlace::Clear);
    const DeviceId after = test_blocks::addModule(d.store, d.track, f.key);
    const PaintEq e = *paintEq(d.doc(), {d.track, eq});
    CHECK(e.place == f.place);
    CHECK(e.known);
    CHECK(e.next == after);
  }
  // An EQ in M/S after it, an envelope follower on a filter after it, chains side by side.
  Doc d;
  const DeviceId eq = test_blocks::addModule(d.store, d.track, "eq"), ms = test_blocks::addModule(d.store, d.track, "eq");
  d.step(ops::setEqMode(d.doc(), d.store.ids(), ms, EqMode::MidSide));
  CHECK(paintEq(d.doc(), {d.track, eq})->exact());
  CHECK(paintEqOf(d.doc(), d.track) == eq);  // the last one that can be drawn on, and nothing but an EQ after it
  Wire dry;
  dry.id = d.store.ids().wire();
  dry.noteSource = d.track;
  dry.mixer = d.track;
  REQUIRE(d.store.dispatch(AddWire{dry}).ok());
  CHECK(paintEq(d.doc(), {d.track, eq})->place == EqPlace::Beside);
  CHECK(paintEq(d.doc(), {d.track, eq})->known);
  CHECK_FALSE(paintEqOf(d.doc(), d.track).valid());
  // A new one takes both.
  (void)d.line(d.track, 500.0, -3.0);
  CHECK(d.eq().exact());
  REQUIRE(d.store.undo());

  Doc v;
  const DeviceId before = test_blocks::addModule(v.store, v.track, "eq"), filter = test_blocks::addModule(v.store, v.track, "utility");
  const DeviceId follow = test_blocks::addModule(v.store, v.track, "envelope_follower", ops::kOffPath);
  DeviceId gain;
  for (const DevicePtr& x : v.t().devices)
    if (x->group == filter && isValueDevice(*x) && x->name == "Gain") gain = x->id;
  REQUIRE(gain.valid());
  REQUIRE(v.store.dispatch(ops::connectDepthWire(v.doc(), v.store.ids(), follow, "", gain, std::string(kValueParam))->command).ok());
  CHECK(paintEq(v.doc(), {v.track, before})->place == EqPlace::Under);
}

TEST_CASE("VS.4b paint EQ: inside a group: listed where the group is, exact when all of the group comes out of it") {
  Doc d;
  const DeviceId eq = test_blocks::addModule(d.store, d.track, "eq"), pan = test_blocks::addModule(d.store, d.track, "utility");
  const DeviceId last = test_blocks::addModule(d.store, d.track, "eq");
  const DeviceId both[] = {eq, pan};
  d.step(ops::groupDevices(d.doc(), d.store.ids(), both));
  const std::vector<PaintEq> all = paintEqs(d.doc(), d.track);
  REQUIRE(all.size() == 2);
  CHECK(all[0].id == eq);
  CHECK(all[0].nested);
  CHECK(all[0].exact());
  CHECK(all[0].next == pan);
  CHECK(all[1].id == last);
  // It is not taken by itself: it is a part of something.
  const DeviceId gone[] = {last};
  d.step(ops::dissolveDevices(d.doc(), d.store.ids(), nullptr, gone));
  CHECK_FALSE(paintEqOf(d.doc(), d.track).valid());
  CHECK(d.line({d.track, eq}, 400.0, -2.0) == eq);
  // The group runs at twice the rate: so does the EQ. Its Mix lets some of the sound by.
  const DeviceId group = findDevice(d.doc(), eq).device->group;
  REQUIRE(d.store.dispatch(SetDeviceSetting{group, std::string(kGroupOversample), 1.0}).ok());
  CHECK(paintEq(d.doc(), {d.track, eq})->oversample == 2);
  REQUIRE(d.store.dispatch(SetDeviceActive{group, false}).ok());
  CHECK(paintEq(d.doc(), {d.track, eq})->place == EqPlace::Beside);
}

// VS.49: a boost has no end, so the limiter that is to catch it comes after it: on a track as on the master.
TEST_CASE("VS.4b paint EQ: at the end, but before a limiter that ends the chain: the master's, a track's") {
  for (const bool ofTrack : {false, true}) {
  CAPTURE(ofTrack);
  Doc d;
  REQUIRE(d.doc().master);
  const TrackId master = ofTrack ? d.track : d.doc().master->id;
  const auto path = [&] { return mainPath(d.doc(), ofTrack ? d.t() : *d.doc().master); };
  CHECK(paintRefusal(d.doc(), master).empty());
  CHECK(paintEqs(d.doc(), master).empty());
  const DeviceId glue = test_blocks::addModule(d.store, master, "compressor");
  const DeviceId last = d.line(master, 3000.0, -2.0);  // no limiter: at the end
  CHECK(path().blocks.back()->id == last);
  CHECK(paintEq(d.doc(), master)->exact());
  CHECK(paintEqs(withoutPaintEqs(d.doc(), master), master).empty());
  // One comes after it: it is still the one at the end, now an estimate. A meter between them or behind changes nothing.
  const DeviceId limiter = test_blocks::addModule(d.store, master, "limiter");
  (void)test_blocks::addModule(d.store, master, "spectrum", 2);
  (void)test_blocks::addModule(d.store, master, "level_meter");
  REQUIRE(paintEqOf(d.doc(), master) == last);
  CHECK(paintEq(d.doc(), master)->limited);
  CHECK_FALSE(paintEq(d.doc(), master)->exact());
  CHECK(paintEq(d.doc(), master)->tells());
  CHECK(d.line(master, 300.0, 1.0) == last);
  // Without it a new one goes there, whatever comes into the limiter.
  const DeviceId gone[] = {last};
  d.step(ops::dissolveDevices(d.doc(), d.store.ids(), nullptr, gone));
  CHECK_FALSE(paintEqOf(d.doc(), master).valid());
  const DeviceId made = d.line(master, 3000.0, -2.0);
  const MainPath now = path();
  REQUIRE(now.complete);
  REQUIRE(now.blocks.size() == 5);
  CHECK(now.blocks[0]->id == glue);
  CHECK(now.blocks[2]->id == made);
  CHECK(now.blocks[3]->id == limiter);
  CHECK(paintEqOf(d.doc(), master) == made);
  // Switched off it limits nothing; with something behind it the chain ends there.
  REQUIRE(d.store.dispatch(SetDeviceActive{limiter, false}).ok());
  CHECK(paintEq(d.doc(), master)->exact());
  REQUIRE(d.store.undo());
  (void)test_blocks::addModule(d.store, master, "utility");
  CHECK(paintEqOf(d.doc(), master) == made);  // (VS.49: it was drawn on. Before that a new one was made behind it all)
  CHECK(d.line(master, 300.0, 2.0) == made);
  CHECK(paintEq(d.doc(), master)->place == EqPlace::Under);
  CHECK_FALSE(paintEq(d.doc(), master)->limited);
  const DeviceId behind = d.line({master, {}, true}, 3000.0, -2.0);  // (one more is asked for: after a limiter that does not end the chain)
  CHECK(behind != made);
  CHECK(path().blocks.back()->id == behind);
  CHECK(paintEqOf(d.doc(), master) == behind);
  }
}

TEST_CASE("VS.49 paint EQ: the one that was drawn on stays the one, whatever is put behind it; not one that nobody drew on, nor one that is off") {
  for (const std::string_view key : {"limiter", "compressor", "saturator", "reverb", "eq"}) {
    CAPTURE(key);
    Doc d;
    const DeviceId line = d.line(1000.0, 12.0);
    const DeviceId mine = d.eq().id, behind = test_blocks::addModule(d.store, d.track, std::string(key));
    REQUIRE(mainPath(d.doc(), d.t()).blocks.back()->id == behind);
    CHECK(paintEqOf(d.doc(), d.track) == mine);
    const DeviceId more = d.line(1000.0, 9.0);
    REQUIRE(d.eq().id == mine);
    CHECK(d.eq().bands.size() == 2);
    CHECK(std::any_of(d.eq().bands.begin(), d.eq().bands.end(), [&](const PaintBand& b) { return b.id == line; }));
    CHECK(std::any_of(d.eq().bands.begin(), d.eq().bands.end(), [&](const PaintBand& b) { return b.id == more; }));
    CHECK(mainPath(d.doc(), d.t()).blocks.back()->id == behind);
    REQUIRE(d.store.dispatch(SetDeviceActive{mine, false}).ok());
    CHECK(paintEqOf(d.doc(), d.track) == (key == "eq" ? behind : DeviceId{}));
  }
}

TEST_CASE("VS.4 paint EQ: a band is moved, widened, deepened and removed; the EQ stays") {
  Doc d;
  const DeviceId a = d.line(1000.0, -6.0), b = d.line(3000.0, 4.0);
  ops::PaintBandEdit m;
  m.band = a;
  m.hz = 1500.0, m.q = 8.0, m.gainDb = -12.0;
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&m, 1), "EQ Line"));
  CHECK(d.band(a).frequency.at(0.0) == doctest::Approx(1500.0));
  CHECK(d.band(a).q.at(0.0) == doctest::Approx(8.0));
  CHECK(d.band(a).gain.at(0.0) == doctest::Approx(-12.0));
  // Moving it is param writes only: no compile while it is dragged.
  m.hz = 1600.0;
  const auto e = ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&m, 1), "EQ Line");
  REQUIRE(e.ok());
  REQUIRE(e->batch().commands.size() == 1);
  CHECK(std::holds_alternative<SetDeviceParam>(e->batch().commands[0].v));
  // Out of range: the nearest there is.
  m = {};
  m.band = a;
  m.gainDb = 90.0, m.q = 1000.0, m.hz = 1e6;
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&m, 1), "EQ Line"));
  CHECK(d.band(a).gain.at(0.0) == doctest::Approx(24.0));
  CHECK(d.band(a).q.at(0.0) == doctest::Approx(40.0));
  CHECK(d.band(a).frequency.at(0.0) == doctest::Approx(20000.0));
  m = {};
  m.band = a;
  m.remove = true;
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&m, 1), "Remove EQ Line"));
  REQUIRE(d.eq().bands.size() == 1);
  CHECK(d.eq().bands[0].id == b);
  CHECK(d.eq().exact());
}

TEST_CASE("VS.4 paint EQ: chains side by side all go through it; an empty track's own signal does") {
  Doc d;
  const DeviceId one = test_blocks::addModule(d.store, d.track, "utility"), two = test_blocks::addModule(d.store, d.track, "utility", ops::kOffPath);
  Wire w;
  w.id = d.store.ids().wire();
  w.noteSource = d.track;
  w.to = two;
  REQUIRE(d.store.dispatch(AddWire{w}).ok());
  w = {};
  w.id = d.store.ids().wire();
  w.from = two;
  w.mixer = d.track;
  REQUIRE(d.store.dispatch(AddWire{w}).ok());
  (void)d.line(500.0, -3.0);
  CHECK(d.eq().exact());
  size_t into = 0, mixer = 0;
  for (const Wire& x : wiresOf(d.doc())) {
    if (x.toMixer() && x.mixer == d.track) ++mixer;
    if (x.to != d.eq().id || !x.param.empty()) continue;
    ++into;
    CHECK((x.from == one || x.from == two));
  }
  CHECK(into == 2);
  CHECK(mixer == 1);

  Doc empty;
  (void)empty.line(500.0, -3.0);
  CHECK(empty.eq().exact());
  CHECK(mainPath(empty.doc(), empty.t()).blocks.size() == 1);
  Doc group(TrackKind::Group);
  (void)group.line(500.0, -3.0);
  CHECK(group.eq().exact());
}

TEST_CASE("VS.4 paint EQ: refusals: a frozen track, no instrument, a band too many, a band that is not its") {
  Doc midi(TrackKind::Midi);
  CHECK(paintRefusal(midi.doc(), midi.track).empty());  // (a new MIDI track has the default instrument)
  (void)midi.line(300.0, -3.0);
  CHECK(midi.eq().exact());
  Doc bare(TrackKind::Midi);
  std::vector<DeviceId> all;
  for (const DevicePtr& x : bare.t().devices)
    if (!x->group.valid()) all.push_back(x->id);
  REQUIRE(bare.store.dispatch(ops::dissolveDevices(bare.doc(), bare.store.ids(), nullptr, all)->command).ok());
  CHECK_FALSE(paintRefusal(bare.doc(), bare.track).empty());
  CHECK_FALSE(ops::ensurePaintEq(bare.doc(), bare.store.ids(), bare.track).ok());

  Doc d;
  std::vector<ops::PaintBandEdit> many(kMaxBandsPerChain + 1);
  for (size_t i = 0; i < many.size(); ++i) many[i].hz = 40.0 * std::exp2(8.0 * static_cast<double>(i) / static_cast<double>(many.size())), many[i].gainDb = -1.0;
  const auto refused = ops::paintBands(d.doc(), d.store.ids(), d.track, many, "EQ Lines");
  REQUIRE_FALSE(refused.ok());
  CHECK(refused.error().message.find(std::to_string(kMaxBandsPerChain)) != std::string::npos);
  const auto made = d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(many).first(kMaxBandsPerChain), "EQ Lines"));
  CHECK(made.devices.size() == kMaxBandsPerChain + 1);
  CHECK(d.eq().bands.size() == kMaxBandsPerChain);
  CHECK(d.eq().exact());
  CHECK_FALSE(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(many).first(1), "EQ Line").ok());

  const DeviceId users = test_blocks::addModule(d.store, d.track, "eq", 0);  // (another EQ than the target's)
  ops::PaintBandEdit theirs;
  theirs.band = eqInfo(d.doc(), users)->bands[0].front().group;
  theirs.gainDb = 6.0;
  CHECK_FALSE(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&theirs, 1), "EQ Line").ok());

  REQUIRE(d.store.dispatch(SetTrackFrozen{d.track, true}).ok());
  CHECK(paintRefusal(d.doc(), d.track).find("frozen") != std::string::npos);
  ops::PaintBandEdit m;
  m.band = d.eq().bands[0].id;
  m.gainDb = 3.0;
  CHECK_FALSE(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&m, 1), "EQ Line").ok());
}

TEST_CASE("VS.4 paint EQ: moved, buried, taken off the path, deleted") {
  Doc d;
  const DeviceId a = d.line(1000.0, -6.0);
  const DeviceId eq = d.eq().id;
  const DeviceId after = test_blocks::addModule(d.store, d.track, "limiter");
  // A limiter comes after it now: it goes on with it, whoever has it in hand (VS.49: who had not got a new one, after the limiter).
  CHECK(paintEq(d.doc(), {d.track, eq})->place == EqPlace::Under);
  CHECK(paintEqOf(d.doc(), d.track) == eq);
  CHECK(d.line({d.track, eq}, 300.0, 2.0) == eq);
  const DeviceId both[] = {eq, after};
  d.step(ops::groupDevices(d.doc(), d.store.ids(), both));
  CHECK(paintEqOf(d.doc(), {d.track, eq}) == eq);
  CHECK(paintEq(d.doc(), {d.track, eq})->bands.size() == 2);
  CHECK(paintEq(d.doc(), {d.track, eq})->bands[1].id == a);

  Doc o;
  (void)o.line(1000.0, -6.0);
  const DeviceId was = o.eq().id;
  const DeviceId one[] = {was};
  o.step(ops::takeOffPath(o.doc(), o.store.ids(), nullptr, one));
  CHECK_FALSE(paintEqOf(o.doc(), o.track).valid());  // it does nothing there
  CHECK(paintEq(o.doc(), {o.track, was})->place == EqPlace::Beside);
  (void)o.line(1000.0, -3.0);
  CHECK(o.eq().id != was);
  const DeviceId now[] = {o.eq().id};
  o.step(ops::dissolveDevices(o.doc(), o.store.ids(), nullptr, now));
  CHECK_FALSE(paintEq(o.doc(), o.track).has_value());
  CHECK(mainPath(o.doc(), o.t()).complete);
}

TEST_CASE("VS.5 paint EQ: strokes are lanes, as given inside and unchanged outside") {
  Doc d;
  ops::PaintBandEdit b;
  b.hz = 800.0, b.q = 1.5;
  ops::PaintStretch s;
  const Ticks t0 = 4 * kPpq, t1 = 8 * kPpq;
  s.gain = {at(t0, BandRole::Gain, 0.0, 0.5f), at(t0 + kPpq, BandRole::Gain, -12.0), at(t1, BandRole::Gain, 0.0)};
  b.stretches = {s};
  const DeviceId id = d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&b, 1), "EQ Brush")).devices.at(1);
  CHECK(d.eq().exact());
  PaintBand r = d.band(id);
  CHECK_FALSE(r.still());
  CHECK_FALSE(r.frequency.lane);  // it does not move: no lane
  REQUIRE(r.gain.lane);
  CHECK(r.gain.lane->points.size() == 3);
  CHECK(r.gain.at(0.0) == doctest::Approx(0.0).epsilon(1e-5));
  CHECK(r.gain.at(static_cast<double>(t0 + kPpq)) == doctest::Approx(-12.0).epsilon(1e-5));
  CHECK(r.gain.at(static_cast<double>(t0) + 2.5 * static_cast<double>(kPpq)) == doctest::Approx(-6.0).epsilon(1e-4));
  CHECK(r.gain.at(1e9) == doctest::Approx(0.0).epsilon(1e-5));

  // A second stroke later, at another frequency, on the same band: the frequency gets a lane that jumps there.
  ops::PaintBandEdit more;
  more.band = id;
  ops::PaintStretch s2;
  const Ticks u0 = 12 * kPpq, u1 = 14 * kPpq;
  s2.gain = {at(u0, BandRole::Gain, 0.0), at(u0 + kPpq, BandRole::Gain, 6.0), at(u1, BandRole::Gain, 0.0)};
  s2.frequency = {at(u0, BandRole::Frequency, 5000.0), at(u1, BandRole::Frequency, 6000.0)};
  s2.q = {at(u0, BandRole::Q, 4.0), at(u1, BandRole::Q, 4.0)};
  more.stretches = {s2};
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&more, 1), "EQ Brush"));
  r = d.band(id);
  CHECK(r.gain.at(static_cast<double>(t0 + kPpq)) == doctest::Approx(-12.0).epsilon(1e-5));  // the first one is as it was
  CHECK(r.frequency.at(static_cast<double>(t0 + kPpq)) == doctest::Approx(800.0).epsilon(1e-5));
  CHECK(r.q.at(static_cast<double>(u0 - 1)) == doctest::Approx(1.5).epsilon(1e-5));
  CHECK(r.frequency.at(static_cast<double>(u0)) == doctest::Approx(5000.0).epsilon(1e-5));
  CHECK(r.q.at(static_cast<double>(u0 + kPpq)) == doctest::Approx(4.0).epsilon(1e-5));
  CHECK(r.gain.at(static_cast<double>(u0 + kPpq)) == doctest::Approx(6.0).epsilon(1e-5));
  CHECK(r.frequency.at(static_cast<double>(u1 + 1)) == doctest::Approx(800.0).epsilon(1e-5));
  // The band goes, its lanes with it.
  ops::PaintBandEdit gone;
  gone.band = id;
  gone.remove = true;
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&gone, 1), "Delete Stroke"));
  CHECK(d.t().lanes.empty());
}

TEST_CASE("VS.4b paint EQ: what is not known of one of its parts leaves the others known") {
  Doc d;
  const DeviceId a = d.line(1000.0, -6.0), b = d.line(4000.0, 3.0);
  const DeviceId eq = d.eq().id;
  const Snapshot start = d.store.current();
  auto again = [&] { while (d.store.current() != start && d.store.undo()) {} };
  auto it = [&] { return *paintEq(d.doc(), {d.track, eq}); };
  auto knows = [&](DeviceId band) {
    for (const PaintBand& x : it().bands)
      if (x.id == band) return x.known;
    FAIL("no such band");
    return false;
  };
  const auto automate = [&](DeviceId block) {
    auto lane = std::make_shared<AutomationLane>();
    lane->id = d.store.ids().lane();
    lane->param = ParamRef::device(block, kValueParam);
    lane->paramName = std::string(kValueParam);
    lane->points = {{0, 0.3f, 0.0f, d.store.ids().breakpoint()}};
    REQUIRE(d.store.dispatch(AddAutomationLane{d.track, lane}).ok());
  };
  const EqInfo info = *eqInfo(d.doc(), eq);
  CHECK(it().told());
  d.step(ops::setEqMode(d.doc(), d.store.ids(), eq, EqMode::MidSide));
  CHECK_FALSE(it().known);
  again();
  // An LFO on one band's gain: the other one is what it was, and what can be drawn on.
  const DeviceId lfo = test_blocks::addModule(d.store, d.track, "lfo", ops::kOffPath);
  REQUIRE(d.store.dispatch(ops::connectDepthWire(d.doc(), d.store.ids(), lfo, "", bandInfo(d.doc(), a)->gain, std::string(kValueParam))->command).ok());
  CHECK_FALSE(knows(a));
  CHECK(knows(b));
  CHECK(it().exact());
  CHECK_FALSE(it().told());
  CHECK(it().outputKnown);
  CHECK(paintEqOf(d.doc(), d.track) == eq);
  const DeviceId more = d.line(400.0, -2.0);
  CHECK(knows(more));
  again();
  // Automation of one band's Type, of the Output.
  automate(bandInfo(d.doc(), b)->type);
  CHECK_FALSE(knows(b));
  CHECK(knows(a));
  again();
  automate(info.output);
  CHECK_FALSE(it().outputKnown);
  CHECK(knows(a));
  CHECK(it().exact());
  again();
  // A Mix: how much of it is known, or that it moves.
  d.step(ops::setGroupMix(d.doc(), d.store.ids(), eq, 0.4));
  CHECK(it().mix == doctest::Approx(0.4));
  CHECK(it().told());
  CHECK_FALSE(it() == *paintEq(*start, {d.track, eq}));
  DeviceId mix;
  for (const DevicePtr& x : d.t().devices)
    if (x->group == eq && isGroupMixBlock(*x)) mix = x->id;
  REQUIRE(mix.valid());
  automate(mix);
  CHECK_FALSE(it().mixKnown);
  CHECK(it().exact());
  again();
  REQUIRE(d.store.dispatch(SetDeviceActive{eq, false}).ok());
  CHECK(it().exact());  // (switched off, it does nothing: that is known)
  CHECK_FALSE(it().active);
}

TEST_CASE("VS.4b paint EQ: a lane that is overridden by hand plays the knob") {
  Doc d;
  const DeviceId a = d.line(1000.0, -6.0);
  ops::PaintBandEdit b;
  b.band = a;
  ops::PaintStretch s;
  s.gain = {at(0, BandRole::Gain, -6.0), at(kPpq, BandRole::Gain, -18.0)};
  s.q = {at(0, BandRole::Q, 1.0), at(kPpq, BandRole::Q, 4.0)};
  b.stretches = {s};
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&b, 1), "EQ Brush"));
  std::vector<PaintEq> eqs = paintEqs(d.doc(), d.track);
  REQUIRE(eqs.size() == 1);
  CHECK(eqs[0].bands[0].gain.at(kPpq - 1) == doctest::Approx(-18.0).epsilon(0.02));
  const ParamRef by[] = {ParamRef::device(eqs[0].bands[0].gain.block, kValueParam)};
  playKnobs(eqs, by);
  CHECK_FALSE(eqs[0].bands[0].gain.lane);
  CHECK(eqs[0].bands[0].gain.at(kPpq - 1) == doctest::Approx(-6.0));
  CHECK(eqs[0].bands[0].q.at(kPpq - 1) == doctest::Approx(4.0).epsilon(0.02));
  CHECK_FALSE(eqs[0] == paintEqs(d.doc(), d.track)[0]);
}

TEST_CASE("VS.4b paint EQ: a new band releases another one's solo, in the same step") {
  Doc d;
  const DeviceId a = d.line(1000.0, -6.0), b = d.line(4000.0, 3.0);
  d.step(ops::setBandBypass(d.doc(), b, true));
  d.step(ops::setBandSolo(d.doc(), a, true));
  ops::PaintBandEdit move;
  move.band = a, move.hz = 1200.0;
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&move, 1), "Move"));
  CHECK(findDevice(d.doc(), a).device->setting(kBandSoloSetting) != nullptr);  // (it is heard: nothing to release)
  const DeviceId c = d.line(300.0, -3.0);  // (one step: Doc::step)
  CHECK(findDevice(d.doc(), a).device->setting(kBandSoloSetting) == nullptr);
  CHECK(findDevice(d.doc(), a).device->active);
  CHECK(findDevice(d.doc(), c).device->active);
  CHECK_FALSE(findDevice(d.doc(), b).device->active);  // (as it was before)
}

TEST_CASE("VS.27 paint EQ: an edit moves the EQs of no track that is the same object and has no end of a cable that differs") {
  Doc d;
  std::vector<TrackId> tracks{d.track};
  for (int i = 0; i < 3; ++i) tracks.push_back(d.step(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "B")).tracks.at(0));
  tracks.push_back(d.doc().master->id);
  std::mt19937 rng(27);
  const auto below = [&](size_t n) { return static_cast<size_t>(rng() % n); };
  size_t cables = 0, others = 0, found = 0, elsewhere = 0;
  const auto edit = [&](const Command& c) {
    const Snapshot was = d.store.current();
    if (!d.store.dispatch(c).ok()) return;  // (what a random one may not do)
    if (below(4) == 0) (void)d.store.undo();
    const Snapshot is = d.store.current();
    const MovedCables moved(*was, *is);
    const bool rewired = !(wiresOf(*was) == wiresOf(*is));
    if (was->wires != is->wires) ++cables;
    forEachTrack(*is, [&](const Track& t, const Track*) {
      const TrackEqs old = trackEqs(*was, t.id), fresh = trackEqs(*is, t.id);
      const std::vector<PaintEq>& then = old.eqs;
      const std::vector<PaintEq>& now = fresh.eqs;
      const bool beyond = old.beyond, still = fresh.beyond;
      CHECK(now == paintEqs(*is, t.id));
      const bool same = now == then && std::equal(now.begin(), now.end(), then.begin(), [](const PaintEq& x, const PaintEq& y) { return x.id == y.id; });
      if (findTrackPtr(*was, t.id) == &t && !moved.at(t, beyond)) {
        CHECK(same);
        CHECK(still == beyond);
        if (was->wires != is->wires && !now.empty()) ++others;
      } else if (!same) {
        ++found;
        if (findTrackPtr(*was, t.id) == &t && !moved.at(t, false)) ++elsewhere;
      }
      if (!rewired) CHECK(moved.at(t, true) == false);
    });
  };
  const auto wire = [&](DeviceId from, DeviceId to, std::string_view param, WireLaw law) {
    Wire n;
    n.id = d.store.ids().wire(), n.from = from, n.to = to, n.param = std::string(param), n.law = law;
    if (law == WireLaw::Depth) n.amount = 0.25;
    return n;
  };
  // On one track an EQ and a gain after it, which a block of another track moves: what plays into that block decides whether it moves as a
  // knob does, or as a sound.
  const TrackId told = d.step(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "Told")).tracks.at(0);
  (void)test_blocks::addModule(d.store, told, "eq");
  const DeviceId after = test_blocks::member(d.doc(), test_blocks::addModule(d.store, told, "utility"), "Gain");
  const DeviceId times = d.step(ops::addDevice(d.doc(), d.store.ids(), tracks[1], std::string(kAtomDevicePrefix) + "mul", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  const DeviceId sound = test_blocks::addModule(d.store, tracks[2], "eq", ops::kOffPath);
  REQUIRE(d.store.dispatch(AddWire{wire(times, after, kValueParam, WireLaw::Depth)}).ok());
  CHECK(paintEqs(d.doc(), told).at(0).place == EqPlace::Clear);
  const Wire plays = wire(sound, times, "a", WireLaw::Raw);
  {
    const Snapshot was = d.store.current();
    const bool beyond = trackEqs(*was, told).beyond;
    CHECK(beyond);
    REQUIRE(d.store.dispatch(AddWire{plays}).ok());
    CHECK(paintEqs(d.doc(), told).at(0).place == EqPlace::Under);
    const Track& t = *findTrackPtr(d.doc(), told);
    CHECK(findTrackPtr(*was, told) == &t);
    CHECK_FALSE(MovedCables(*was, d.doc()).at(t, false));
    CHECK(MovedCables(*was, d.doc()).at(t, beyond));
  }
  for (int i = 0; i < 400; ++i) {
    if (below(8) == 0) {
      if (const Wire* there = findWire(d.doc(), plays.id)) edit(RemoveWire{there->id});
      else edit(AddWire{plays});
    }
    const TrackId t = tracks[below(tracks.size())], u = tracks[below(tracks.size())];
    const std::vector<PaintEq> eqs = paintEqs(d.doc(), t);
    const WireList& wires = wiresOf(d.doc());
    const Wire* w = wires.empty() ? nullptr : &wires[below(wires.size())];
    switch (below(8)) {
      case 0: case 1: {  // a line: into an EQ that is there, or a new one
        ops::PaintBandEdit b;
        b.hz = 100.0 + 50.0 * static_cast<double>(below(100)), b.gainDb = -1.0 - static_cast<double>(below(12));
        if (!eqs.empty() && eqs.back().bands.size() > 6) break;
        const ops::EditResult e = ops::paintBands(d.doc(), d.store.ids(), t, std::span(&b, 1), "EQ Line");
        if (e.ok() && !e->empty()) edit(e->command);
        break;
      }
      case 2: case 3: {  // a cable from anywhere into a control of a band, its depth
        const Track& from = *findTrackPtr(d.doc(), u);
        if (eqs.empty() || eqs[0].bands.empty() || from.devices.empty()) break;
        Wire n;
        n.id = d.store.ids().wire(), n.from = from.devices[below(from.devices.size())]->id;
        n.to = eqs[0].bands[below(eqs[0].bands.size())].gain.block, n.param = std::string(kValueParam);
        n.law = WireLaw::Depth, n.amount = 0.25;
        edit(AddWire{n});
        break;
      }
      case 4: if (w != nullptr) edit(SetWireAmount{w->id, 0.01 * static_cast<double>(below(100))}); break;
      case 5: if (w != nullptr) edit(RemoveWire{w->id}); break;
      case 6: edit(SetTrackVolume{t, -1.0f * static_cast<float>(below(20))}); break;
      default:
        if (!eqs.empty() && below(3) == 0) edit(RemoveDevice{eqs[0].id});
        else (void)test_blocks::addModule(d.store, t, below(2) == 0 ? "utility" : "eq");
    }
  }
  CHECK(cables > 100);
  CHECK(others > 100);
  CHECK(found > 50);
  CHECK(elsewhere > 20);
}

TEST_CASE("VS.4 paint EQ: without them two documents that differ in exact EQs alone are equal") {
  Doc d;
  (void)test_blocks::addModule(d.store, d.track, "utility");
  const Project none = withoutPaintEqs(d.doc(), d.track);
  CHECK(none.tracks.front()->devices.size() == d.t().devices.size());
  const DeviceId a = d.line(1000.0, -6.0);
  CHECK(withoutPaintEqs(d.doc(), d.track) == none);
  ops::PaintBandEdit b;
  b.band = a;
  ops::PaintStretch s;
  s.gain = {at(0, BandRole::Gain, 0.0), at(kPpq, BandRole::Gain, -9.0), at(2 * kPpq, BandRole::Gain, 0.0)};
  b.stretches = {s};
  d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, std::span(&b, 1), "EQ Brush"));
  CHECK(withoutPaintEqs(d.doc(), d.track) == none);
  // Another one behind it.
  (void)d.line({d.track, {}, true}, 200.0, 3.0);
  REQUIRE(paintEqs(d.doc(), d.track).size() == 2);
  CHECK(withoutPaintEqs(d.doc(), d.track) == none);
  // One in front of the utility: exact too. (Added there it counts as an edit: the utility's link is another one.)
  const DeviceId front = test_blocks::addModule(d.store, d.track, "eq", 0);
  const Project with = withoutPaintEqs(d.doc(), d.track);
  CHECK(paintEqs(with, d.track).empty());
  (void)d.line({d.track, front}, 200.0, 3.0);
  CHECK(withoutPaintEqs(d.doc(), d.track) == with);
  // Something else changed too.
  REQUIRE(d.store.dispatch(SetTrackVolume{d.track, -3.0f}).ok());
  CHECK_FALSE(withoutPaintEqs(d.doc(), d.track) == with);
  // Under a compressor it is not one of them.
  (void)test_blocks::addModule(d.store, d.track, "compressor");
  const Project under = withoutPaintEqs(d.doc(), d.track);
  CHECK(paintEqs(under, d.track).size() == 3);
  (void)d.line({d.track, front}, 300.0, 3.0);
  CHECK_FALSE(withoutPaintEqs(d.doc(), d.track) == under);
}

TEST_CASE("VS.4b paint EQ: without them: of one that is not told the known bands go, the Mix, the Output; the rest counts") {
  Doc d;
  const DeviceId a = d.line(1000.0, -6.0), b = d.line(4000.0, 3.0);
  const DeviceId eq = d.eq().id;
  const DeviceId lfo = test_blocks::addModule(d.store, d.track, "lfo", ops::kOffPath);
  REQUIRE(d.store.dispatch(ops::connectDepthWire(d.doc(), d.store.ids(), lfo, "", bandInfo(d.doc(), b)->gain, std::string(kValueParam))->command).ok());
  const Project was = withoutPaintEqs(d.doc(), d.track);
  REQUIRE(paintEqs(was, d.track).size() == 1);
  REQUIRE(paintEqs(was, d.track)[0].bands.size() == 1);
  CHECK(paintEqs(was, d.track)[0].bands[0].id == b);
  const auto same = [&] { return withoutPaintEqs(d.doc(), d.track) == was; };
  const auto edit = [&](DeviceId band, double hz) {
    ops::PaintBandEdit e;
    e.band = band, e.hz = hz;
    d.step(ops::paintBands(d.doc(), d.store.ids(), {d.track, eq}, std::span(&e, 1), "Move"));
  };
  edit(a, 700.0);
  CHECK(same());
  (void)d.line({d.track, eq}, 200.0, 3.0);  // before all of them in the series
  CHECK(same());
  (void)d.line({d.track, eq}, 9000.0, 3.0);  // behind
  CHECK(same());
  d.step(ops::setGroupMix(d.doc(), d.store.ids(), eq, 0.4));
  CHECK(same());
  const DeviceId output = eqInfo(d.doc(), eq)->output;
  REQUIRE(d.store.dispatch(SetDeviceParam{output, std::string(kValueParam), 0.4}).ok());
  CHECK(same());
  edit(b, 3000.0);  // (where the LFO works: not predicted)
  CHECK_FALSE(same());
}
