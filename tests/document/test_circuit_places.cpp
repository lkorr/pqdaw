// IS.7: where things stand in the circuit view's layouts (circuit_places.h, SetCircuitPlaces, edit_circuit.h): what the user moved
// is an edit of its own that touches no sound and goes with its thing; the app's own homes are no edit, and undo has them back; both
// are in the file, small, and a wrong entry costs only itself.

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "edit_helpers.h"
#include "pq/document/circuit_places.h"
#include "pq/document/edit_circuit.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_track_copy.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/note_devices.h"
#include "pq/document/serialize.h"

using namespace edit_test;

namespace {

using At = SetCircuitPlaces::At;
constexpr CircuitLayout kIslands = CircuitLayout::Islands, kCards = CircuitLayout::Cards;

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

PlaceKey island(TrackId t) { return {t.value, PlacePart::Island}; }
PlaceKey row(TrackId t) { return {t.value, PlacePart::Row}; }
PlaceKey node(TrackId t) { return {t.value, PlacePart::Node}; }
PlaceKey mixer(TrackId t) { return {t.value, PlacePart::Mixer}; }
PlaceKey block(DeviceId d) { return {d.value, PlacePart::Block}; }

// Band (a group) with Lead and Pad in it; Bass beside it; the return Echo; the master. Two value blocks on Lead, one on Bass, and
// on Bass a device group with one inside.
struct Doc {
  DocumentStore store;
  TrackId band, lead, pad, bass, echo;
  DeviceId a, b, c, box, inBox;
  Doc() {
    store.setDeviceLibrary(&library());
    lead = edit(ops::createTrack(p(), store.ids(), TrackKind::Midi, {}, "Lead")).tracks.at(0);
    pad = edit(ops::createTrack(p(), store.ids(), TrackKind::Audio, lead, "Pad")).tracks.at(0);
    bass = edit(ops::createTrack(p(), store.ids(), TrackKind::Audio, pad, "Bass")).tracks.at(0);
    echo = edit(ops::createTrack(p(), store.ids(), TrackKind::Return, {}, "Echo")).tracks.at(0);
    edit(ops::groupTracks(p(), store.ids(), std::vector{lead, pad}, "Band"));
    band = around(lead);
    a = value(lead), b = value(lead), c = value(bass), inBox = value(bass);
    auto g = ops::groupInCircuit(store.current(), store.ids(), library(), std::vector{inBox});
    edit(g);
    box = findDevice(p(), inBox).device->group;
    REQUIRE(box.valid());
  }
  const Project& p() const { return *store.current(); }
  TrackId master() const { return p().master->id; }
  TrackId around(TrackId t) const { return TrackId{PlaceIndex(p()).parentOf(island(t))}; }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    commit(store, e);
    return *e;
  }
  DeviceId value(TrackId track) {
    return edit(ops::addDevice(p(), store.ids(), track, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  }
  pq::Status set(CircuitLayout l, std::vector<SetCircuitPlaces::One> places) { return store.dispatch(SetCircuitPlaces{l, std::move(places), {}}); }
  void move(PlaceKey k, float x, float y, CircuitLayout l = kIslands, int32_t band_ = 0) { REQUIRE(set(l, {{k, At{x, y, band_}}}).ok()); }
  const CircuitPlace* moved(PlaceKey k, CircuitLayout l = kIslands) const { return p().circuitPlaces ? p().circuitPlaces->of(l).find(k) : nullptr; }
  // What the view's arranger does: a home for what has no place.
  void home(PlaceKey k, float x, float y, CircuitLayout l = kIslands) {
    const CircuitPlace h{k, PlaceIndex(p()).parentOf(k), x, y, 0, 0};
    keepCircuitHomes(store.view(), p(), l, std::span(&h, 1));
  }
  std::optional<CircuitSpot> spot(PlaceKey k, CircuitLayout l = kIslands) const {
    return circuitSpot(p(), store.view(), l, k, PlaceIndex(p()).parentOf(k));
  }
};

bool stands(const std::optional<CircuitSpot>& s, float x, float y, bool user) { return s && s->x == x && s->y == y && s->user == user; }

// Everything a snapshot holds but the places is the very same object.
bool sameButPlaces(const Project& x, const Project& y) {
  return x.timeline == y.timeline && x.tunings == y.tunings && x.grooves == y.grooves && x.tracks == y.tracks && x.returns == y.returns &&
         x.master == y.master && x.wires == y.wires && x.samples == y.samples && x.locators == y.locators &&
         x.controlMappings == y.controlMappings;
}

std::string withoutPlaces(Project p) {
  p.circuitPlaces = nullptr;
  auto r = serializeProject(p);
  REQUIRE(r.ok());
  return std::move(*r);
}
LoadedProject reload(const std::string& text) {
  auto r = parseProject(text);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  return std::move(*r);
}
std::string save(const Doc& d) {
  auto r = serializeProject(d.p(), d.store.view());
  REQUIRE(r.ok());
  return std::move(*r);
}

}  // namespace

TEST_CASE("circuit places: what each thing stands in") {
  Doc d;
  const PlaceIndex i(d.p());
  const uint32_t master = d.master().value;
  CHECK(i.parentOf(island(d.lead)) == d.band.value);
  CHECK(i.parentOf(island(d.band)) == master);
  CHECK(i.parentOf(island(d.bass)) == master);
  CHECK(i.parentOf(island(d.echo)) == master);
  CHECK(i.parentOf(island(d.master())) == master);
  for (const TrackId t : {d.band, d.echo, d.master()}) {
    CHECK(i.parentOf(row(t)) == t.value);
    CHECK(i.parentOf(node(t)) == 0);
  }
  for (const TrackId t : {d.lead, d.bass}) {
    CHECK(i.parentOf(row(t)) == 0);
    CHECK(i.parentOf(node(t)) == t.value);
  }
  for (const TrackId t : {d.band, d.lead, d.echo, d.master()}) CHECK(i.parentOf(mixer(t)) == t.value);
  CHECK(i.parentOf(block(d.a)) == d.lead.value);
  CHECK(i.parentOf(block(d.box)) == d.bass.value);
  CHECK(i.parentOf(block(d.inBox)) == 0);  // in a device group: PatchNudge's
  CHECK(i.parentOf({d.a.value, PlacePart::Island}) == 0);
  CHECK(i.parentOf({d.lead.value, PlacePart::Block}) == 0);
  CHECK(i.parentOf({987654, PlacePart::Island}) == 0);
}

TEST_CASE("circuit places: a drag is one step, a view-only one that names nothing, and every layout has its own") {
  Doc d;
  const Snapshot before = d.store.current();
  const size_t steps = d.store.history().entries().size();
  int events = 0;
  ChangeSet heard;
  d.store.subscribe([&](const StoreEvent& e) {
    ++events;
    heard = e.changes;
  });
  // Several islands dragged at once.
  REQUIRE(d.set(kIslands, {{island(d.lead), At{100.4f, -20.0f}}, {island(d.pad), At{100.0f, 250.6f, 2}}, {block(d.a), At{0.0f, 8.0f}}}).ok());
  CHECK(events == 1);
  CHECK(d.store.history().entries().size() == steps + 1);
  CHECK(d.store.history().undoLabel() == "Move in Circuit");
  CHECK(heard.metaOnly());  // (project_link.cpp, view.cpp: never a compile)
  CHECK(heard.tracks.empty());
  CHECK(heard.devices.empty());
  CHECK(heard.wires.empty());
  CHECK(heard.params.empty());
  CHECK(sameButPlaces(*before, d.p()));
  CHECK_FALSE(*before == d.p());
  CHECK(stands(d.spot(island(d.lead)), 100.0f, -20.0f, true));  // whole numbers
  CHECK(stands(d.spot(island(d.pad)), 100.0f, 251.0f, true));
  CHECK(d.spot(island(d.pad))->band == 2);
  CHECK(stands(d.spot(block(d.a)), 0.0f, 8.0f, true));
  for (const CircuitLayout l : {CircuitLayout::Free, CircuitLayout::Columns, kCards}) CHECK_FALSE(d.spot(island(d.lead), l));

  d.move(island(d.lead), 5.0f, 6.0f, kCards);
  CHECK(stands(d.spot(island(d.lead), kCards), 5.0f, 6.0f, true));
  CHECK(stands(d.spot(island(d.lead)), 100.0f, -20.0f, true));

  // To where it is already: no step. Home again (no `at`): the last one gone, nothing is left of the store.
  const Snapshot now = d.store.current();
  d.move(island(d.lead), 5.0f, 6.0f, kCards);
  CHECK(d.store.current() == now);
  REQUIRE(d.set(kCards, {{island(d.lead), std::nullopt}}).ok());
  CHECK_FALSE(d.moved(island(d.lead), kCards));
  REQUIRE(d.store.undo());
  CHECK(d.store.current() == now);
  REQUIRE(d.store.undo());
  REQUIRE(d.store.undo());
  CHECK(d.store.current() == before);
  CHECK(d.p().circuitPlaces == nullptr);
  REQUIRE(d.store.redo());
  CHECK(stands(d.spot(island(d.pad)), 100.0f, 251.0f, true));
}

TEST_CASE("circuit places: in a gesture the whole drag is one step, and Esc has everything back, the homes too") {
  Doc d;
  d.home(island(d.lead), 10.0f, 10.0f);
  const Snapshot before = d.store.current();
  const CircuitPlacesPtr homes = d.store.view().circuitHomes;
  const size_t steps = d.store.history().entries().size();
  for (const bool cancel : {true, false}) {
    REQUIRE(d.store.beginGesture("Move in Circuit").ok());
    for (int k = 1; k <= 20; ++k) d.move(island(d.lead), 10.0f * static_cast<float>(k), 0.0f);
    d.home(island(d.pad), 7.0f, 7.0f);
    d.home(island(d.lead), 99.0f, 99.0f);
    if (cancel) {
      REQUIRE(d.store.cancelGesture().ok());
      CHECK(d.store.current() == before);
      CHECK(d.store.history().entries().size() == steps);
    } else {
      REQUIRE(d.store.commitGesture().ok());
      CHECK(d.store.history().entries().size() == steps + 1);
      CHECK(stands(d.spot(island(d.lead)), 200.0f, 0.0f, true));
      REQUIRE(d.store.undo());
      CHECK(d.store.current() == before);
    }
    CHECK(stands(d.spot(island(d.lead)), 10.0f, 10.0f, false));
    CHECK(stands(d.spot(island(d.pad)), 7.0f, 7.0f, false));  // (had none: the one made since is as good)
    d.store.view().circuitHomes = homes;
  }
}

TEST_CASE("circuit places: what cannot stand there is refused, and nothing of the command happens") {
  Doc d;
  const Snapshot before = d.store.current();
  const std::vector<PlaceKey> bad = {{987654, PlacePart::Island}, {d.a.value, PlacePart::Island}, block(d.inBox), row(d.lead), node(d.band)};
  for (const PlaceKey& k : bad) {
    CAPTURE(k.id);
    CHECK_FALSE(d.set(kIslands, {{island(d.lead), At{1.0f, 1.0f}}, {k, At{1.0f, 1.0f}}}).ok());
  }
  const float inf = std::numeric_limits<float>::infinity();
  for (const At& at : {At{2.0e7f, 0.0f}, At{0.0f, -inf}, At{std::numeric_limits<float>::quiet_NaN(), 0.0f}})
    CHECK_FALSE(d.set(kIslands, {{island(d.lead), at}}).ok());
  CHECK_FALSE(d.store.dispatch(SetCircuitPlaces{kIslands, {}, {TrackId{987654}}}).ok());
  CHECK_FALSE(d.store.dispatch(SetCircuitPlaces{static_cast<CircuitLayout>(9), {}, {}}).ok());
  CHECK_FALSE(ops::resetCircuitLayout(d.p(), kIslands, TrackId{987654}).ok());
  CHECK(d.store.current() == before);
}

TEST_CASE("circuit homes: no edit; the user's place goes before them; one in another parent is none") {
  Doc d;
  const Snapshot before = d.store.current();
  const size_t steps = d.store.history().entries().size();
  int events = 0;
  d.store.subscribe([&](const StoreEvent&) { ++events; });
  CHECK_FALSE(d.spot(island(d.lead)));
  d.home(island(d.lead), 40.2f, 80.0f);
  d.home(row(d.band), 0.0f, 300.0f);
  CHECK(stands(d.spot(island(d.lead)), 40.0f, 80.0f, false));
  CHECK(stands(d.spot(row(d.band)), 0.0f, 300.0f, false));
  CHECK_FALSE(d.spot(island(d.lead), kCards));
  CHECK(events == 0);
  CHECK(d.store.current() == before);
  CHECK(d.store.history().entries().size() == steps);
  d.move(island(d.lead), 1.0f, 2.0f);
  CHECK(stands(d.spot(island(d.lead)), 1.0f, 2.0f, true));
  REQUIRE(d.set(kIslands, {{island(d.lead), std::nullopt}}).ok());
  CHECK(stands(d.spot(island(d.lead)), 40.0f, 80.0f, false));  // back home
  CHECK_FALSE(circuitSpot(d.p(), d.store.view(), kIslands, island(d.lead), d.bass.value));
  const CircuitPlace far{island(d.pad), d.band.value, std::numeric_limits<float>::infinity(), 0.0f, 0, 0};
  keepCircuitHomes(d.store.view(), d.p(), kIslands, std::span(&far, 1));  // (no such number in a file)
  CHECK_FALSE(d.spot(island(d.pad)));
}

TEST_CASE("circuit places: a track taken into another group leaves its place behind, what is in it stays; undo has the picture back") {
  Doc d;
  d.move(island(d.lead), 100.0f, 50.0f);
  d.move(block(d.a), 30.0f, 0.0f);
  d.move(mixer(d.lead), 600.0f, 10.0f);
  d.home(island(d.pad), 0.0f, 400.0f);
  const Snapshot before = d.store.current();
  const ops::Edit out = *ops::moveTracks(d.p(), std::vector{d.lead, d.pad}, {}, d.bass);
  REQUIRE(d.store.dispatch(out.command).ok());
  CHECK(d.store.lastChanges().structural());
  CHECK_FALSE(d.spot(island(d.lead)));
  CHECK_FALSE(d.spot(island(d.pad)));
  CHECK(stands(d.spot(block(d.a)), 30.0f, 0.0f, true));
  CHECK(stands(d.spot(mixer(d.lead)), 600.0f, 10.0f, true));
  d.home(island(d.pad), 900.0f, 0.0f);  // the arranger's new one, in place of the old
  d.home(island(d.lead), 900.0f, 500.0f);
  REQUIRE(d.store.undo());
  CHECK(d.store.current() == before);
  CHECK(stands(d.spot(island(d.lead)), 100.0f, 50.0f, true));
  CHECK(stands(d.spot(island(d.pad)), 0.0f, 400.0f, false));
  REQUIRE(d.store.redo());
  CHECK(stands(d.spot(island(d.lead)), 900.0f, 500.0f, false));
  CHECK(stands(d.spot(island(d.pad)), 900.0f, 0.0f, false));
}

// VS.27: what was worked out in the background (a brush stroke) comes in beside dispatch(): its step keeps the homes as well.
TEST_CASE("circuit homes: an edit carried out away from the store is undone with the homes it found") {
  Doc d;
  d.home(island(d.pad), 0.0f, 400.0f);
  const Snapshot before = d.store.current();
  IdSource ids = d.store.ids();
  const Command out = ops::moveTracks(d.p(), std::vector{d.pad}, {}, d.bass)->command;
  auto away = applyAway(before, out, d.store.ids(), ids);
  REQUIRE(away.ok());
  REQUIRE(d.store.dispatchLate(std::move(*away), d.store.nextPlace()).ok());
  CHECK_FALSE(d.spot(island(d.pad)));
  d.home(island(d.pad), 900.0f, 0.0f);  // the arranger's new one, in place of the old
  REQUIRE(d.store.undo());
  CHECK(d.store.current() == before);
  CHECK(stands(d.spot(island(d.pad)), 0.0f, 400.0f, false));
  REQUIRE(d.store.redo());
  CHECK(stands(d.spot(island(d.pad)), 900.0f, 0.0f, false));
}

TEST_CASE("circuit places: dropped into a group's island: moved there and placed where it was let go, one step") {
  Doc d;
  d.move(island(d.bass), 1500.0f, 0.0f);
  const Snapshot before = d.store.current();
  const size_t steps = d.store.history().entries().size();
  const auto e = ops::moveTracks(d.p(), std::vector{d.bass}, d.band);
  REQUIRE(e.ok());
  commit(d.store, ops::withPlaces(*e, {kIslands, {{island(d.bass), At{320.0f, 64.0f}}}, {}}));
  CHECK(d.store.history().entries().size() == steps + 1);
  CHECK(d.around(d.bass) == d.band);
  REQUIRE(d.moved(island(d.bass)));
  CHECK(d.moved(island(d.bass))->parent == d.band.value);
  CHECK(stands(d.spot(island(d.bass)), 320.0f, 64.0f, true));
  REQUIRE(d.store.undo());
  CHECK(d.store.current() == before);
  CHECK(stands(d.spot(island(d.bass)), 1500.0f, 0.0f, true));
}

TEST_CASE("circuit places: gone with a deleted track, block or group, back with undo") {
  Doc d;
  d.move(island(d.lead), 100.0f, 50.0f);
  d.move(block(d.a), 30.0f, 0.0f);
  d.move(block(d.b), 31.0f, 0.0f, kCards);
  d.move(row(d.band), 0.0f, 500.0f);
  d.move(island(d.bass), 9.0f, 9.0f);
  d.home(island(d.pad), 0.0f, 400.0f);
  const Snapshot full = d.store.current();
  const auto back = [&] {
    REQUIRE(d.store.undo());
    CHECK(d.store.current() == full);
    CHECK(stands(d.spot(island(d.pad)), 0.0f, 400.0f, false));
  };
  SUBCASE("a track") {
    d.edit(ops::deleteTracks(d.p(), std::vector{d.lead}));
    CHECK_FALSE(d.moved(island(d.lead)));
    CHECK_FALSE(d.moved(block(d.a)));
    CHECK_FALSE(d.moved(block(d.b), kCards));
    CHECK(d.moved(island(d.bass)));
    back();
  }
  SUBCASE("a block") {
    d.edit(ops::deleteDevices(d.p(), std::vector{d.a}));
    CHECK_FALSE(d.moved(block(d.a)));
    CHECK(d.moved(island(d.lead)));
    back();
  }
  SUBCASE("a block put into a device group") {
    d.edit(ops::groupInCircuit(d.store.current(), d.store.ids(), library(), std::vector{d.a}));
    CHECK_FALSE(d.moved(block(d.a)));
    back();
  }
  SUBCASE("a group with all in it") {
    d.edit(ops::deleteTracks(d.p(), std::vector{d.band}));
    CHECK(d.p().circuitPlaces->of(kIslands).places.size() == 1);
    CHECK(d.p().circuitPlaces->of(kCards).empty());
    back();
  }
  SUBCASE("a group dissolved: its tracks stand in what was around it now") {
    d.edit(ops::ungroupTracks(d.p(), std::vector{d.band}));
    CHECK_FALSE(d.moved(island(d.lead)));
    CHECK_FALSE(d.moved(row(d.band)));
    CHECK(d.moved(block(d.a)));
    CHECK_FALSE(d.spot(island(d.pad)));
    back();
  }
  SUBCASE("everything that had one: nothing is left") {
    d.edit(ops::deleteTracks(d.p(), std::vector{d.band, d.bass}));
    CHECK(d.p().circuitPlaces == nullptr);
    back();
  }
  SUBCASE("a change of sound alone does not look at them") {
    REQUIRE(d.store.dispatch(SetTrackVolume{d.lead, -3.0f}).ok());
    CHECK(d.p().circuitPlaces == full->circuitPlaces);
    back();
  }
}

TEST_CASE("circuit places: Reset Layout, of one island or of all, is one step") {
  Doc d;
  d.move(island(d.lead), 100.0f, 50.0f);
  d.move(block(d.a), 30.0f, 0.0f);
  d.move(node(d.lead), 1.0f, 1.0f);
  d.move(row(d.band), 0.0f, 500.0f);
  d.move(island(d.band), 70.0f, 0.0f);
  d.move(island(d.bass), 9.0f, 9.0f);
  d.move(block(d.c), 3.0f, 3.0f);
  d.move(island(d.lead), 4.0f, 4.0f, kCards);
  d.home(island(d.lead), 11.0f, 11.0f);
  d.home(island(d.pad), 0.0f, 400.0f);
  d.home(island(d.band), 12.0f, 0.0f);
  d.home(island(d.bass), 13.0f, 0.0f);
  const Snapshot full = d.store.current();
  const size_t steps = d.store.history().entries().size();
  const auto reset = [&](TrackId t) {
    d.edit(ops::resetCircuitLayout(d.p(), kIslands, t));
    CHECK(d.store.history().entries().size() == steps + 1);
    CHECK(d.store.history().undoLabel() == "Reset Layout");
    CHECK(d.store.lastChanges().metaOnly());
    CHECK(sameButPlaces(*full, d.p()));
    CHECK(d.moved(island(d.lead), kCards));  // another layout's
  };
  const auto back = [&] {
    REQUIRE(d.store.undo());
    CHECK(d.store.current() == full);
    CHECK(stands(d.spot(island(d.lead)), 100.0f, 50.0f, true));
    CHECK(stands(d.spot(island(d.pad)), 0.0f, 400.0f, false));
    CHECK(stands(d.spot(island(d.band)), 70.0f, 0.0f, true));
  };
  SUBCASE("a track: home, its blocks too; the rest stays") {
    reset(d.lead);
    CHECK(stands(d.spot(island(d.lead)), 11.0f, 11.0f, false));
    CHECK_FALSE(d.spot(block(d.a)));
    CHECK_FALSE(d.spot(node(d.lead)));
    CHECK(stands(d.spot(island(d.pad)), 0.0f, 400.0f, false));
    CHECK(d.moved(row(d.band)));
    CHECK(d.moved(block(d.c)));
    back();
  }
  SUBCASE("a group: home, and all in it is arranged afresh") {
    reset(d.band);
    CHECK(stands(d.spot(island(d.band)), 12.0f, 0.0f, false));
    CHECK_FALSE(d.spot(island(d.lead)));
    CHECK_FALSE(d.spot(island(d.pad)));
    CHECK_FALSE(d.spot(row(d.band)));
    CHECK(d.moved(island(d.bass)));
    d.home(island(d.lead), 0.0f, 0.0f);  // the arranger's new ones hold
    d.home(island(d.pad), 0.0f, 200.0f);
    CHECK(stands(d.spot(island(d.pad)), 0.0f, 200.0f, false));
    // The file has the new ones only, and a project read from it has been reset by nobody.
    const LoadedProject again = reload(save(d));
    CHECK(again.project->circuitPlaces->of(kIslands).resets.empty());
    CHECK(stands(circuitSpot(*again.project, again.view, kIslands, island(d.pad), d.band.value), 0.0f, 200.0f, false));
    back();
    REQUIRE(d.store.redo());
    CHECK(stands(d.spot(island(d.pad)), 0.0f, 200.0f, false));
    back();
  }
  SUBCASE("all") {
    for (const TrackId t : {TrackId{}, d.master()}) {
      reset(t);
      CHECK(d.p().circuitPlaces->of(kIslands).places.empty());
      for (const TrackId x : {d.lead, d.pad, d.band, d.bass}) CHECK_FALSE(d.spot(island(x)));
      back();
    }
  }
  SUBCASE("reset, undone, reset again: a home of the first time does not come back") {
    reset({});
    d.home(island(d.echo), 77.0f, 0.0f);  // (had none before)
    back();
    CHECK_FALSE(d.spot(island(d.echo)));
    reset({});
    CHECK_FALSE(d.spot(island(d.echo)));
    back();
  }
}

TEST_CASE("circuit places: a copy of a track is laid out inside as its original, and stands where the app puts it") {
  Doc d;
  d.move(island(d.band), 70.0f, 0.0f);
  d.move(island(d.lead), 100.0f, 50.0f);
  d.move(block(d.a), 30.0f, 5.0f, kIslands, 1);
  d.move(block(d.b), 31.0f, 0.0f, kCards);
  d.move(row(d.band), 0.0f, 500.0f);
  d.move(island(d.bass), 9.0f, 9.0f);
  d.home(island(d.pad), 0.0f, 400.0f);
  const auto copied = [](const ops::TrackCopies& made, TrackId from) {
    for (const auto& [x, y] : made.tracks)
      if (x == from) return y;
    return TrackId{};
  };
  const auto copyOf = [](const ops::Edit& e, DeviceId from) {
    for (const auto& [x, y] : e.copies)
      if (x == from) return y;
    return DeviceId{};
  };
  SUBCASE("a group duplicated") {
    ops::TrackCopies made;
    const auto e = ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.band}, &made);
    d.edit(e);
    ops::copyTrackViews(d.store.view(), *e, made);
    const TrackId band = copied(made, d.band), lead = copied(made, d.lead), pad = copied(made, d.pad);
    CHECK_FALSE(d.spot(island(band)));
    CHECK(stands(d.spot(island(lead)), 100.0f, 50.0f, true));
    CHECK(stands(d.spot(block(copyOf(*e, d.a))), 30.0f, 5.0f, true));
    CHECK(d.spot(block(copyOf(*e, d.a)))->band == 1);
    CHECK(stands(d.spot(block(copyOf(*e, d.b)), kCards), 31.0f, 0.0f, true));
    CHECK(stands(d.spot(row(band)), 0.0f, 500.0f, true));
    CHECK(stands(d.spot(island(pad)), 0.0f, 400.0f, false));
    CHECK(stands(d.spot(island(d.band)), 70.0f, 0.0f, true));  // the original
    ops::forgetTrackViews(d.store.view(), *e, made);
    CHECK_FALSE(d.spot(island(pad)));
    CHECK(stands(d.spot(island(d.pad)), 0.0f, 400.0f, false));
  }
  SUBCASE("cut and pasted: the set knows them, the project no more") {
    auto set = ops::copyTracks(d.p(), std::vector{d.lead});
    REQUIRE(set.ok());
    d.edit(ops::deleteTracks(d.p(), std::vector{d.lead}));
    CHECK_FALSE(d.moved(block(d.a)));
    const ops::Edit e = d.edit(ops::pasteTracks(d.p(), d.store.ids(), *set));
    CHECK_FALSE(d.spot(island(e.tracks.at(0))));
    CHECK(stands(d.spot(block(copyOf(e, d.a))), 30.0f, 5.0f, true));
  }
  SUBCASE("pasted into another project") {
    const auto set = ops::copyTracks(d.p(), std::vector{d.band});
    REQUIRE(set.ok());
    DocumentStore other;
    other.setDeviceLibrary(&library());
    ops::TrackCopies made;
    const auto e = ops::pasteTracks(*other.current(), other.ids(), *set, {}, &made);
    commit(other, e);
    const Project& p = *other.current();
    REQUIRE(p.circuitPlaces);
    CHECK(p.circuitPlaces->of(kIslands).places.size() == 3);  // Lead, its block, the row; not Band
    CHECK(p.circuitPlaces->of(kCards).places.size() == 1);
    const CircuitPlace* lead = p.circuitPlaces->of(kIslands).find(island(copied(made, d.lead)));
    REQUIRE(lead != nullptr);
    CHECK(lead->x == 100.0f);
    CHECK(lead->parent == copied(made, d.band).value);
  }
}

TEST_CASE("circuit places: in the file as they are; none, no word of them") {
  Doc d;
  CHECK(save(d).find("\"circuit\"") == std::string::npos);
  d.move(island(d.lead), 100.0f, -50.0f);
  d.move(block(d.a), 30.0f, 5.0f, kIslands, -1);
  d.move(node(d.bass), 1.0f, 1.0f);
  d.move(mixer(d.master()), 1.0e7f, 0.0f, CircuitLayout::Free);
  d.home(island(d.pad), 0.0f, 400.0f);
  d.home(island(d.lead), 1.0f, 400.0f);  // under the user's place: where a reset has it go
  d.home(row(d.band), 0.0f, 500.0f);
  d.home(island(d.master()), 0.0f, 0.0f, CircuitLayout::Columns);
  const std::string text = save(d);
  const LoadedProject again = reload(text);
  CHECK(*again.project == d.p());
  REQUIRE(again.view.circuitHomes);
  CHECK(*again.view.circuitHomes == *d.store.view().circuitHomes);
  const auto twice = serializeProject(*again.project, again.view);
  REQUIRE(twice.ok());
  CHECK(*twice == text);
  const std::string lead = std::to_string(d.lead.value), a = std::to_string(d.a.value);
  CHECK(text.find("\"moved\": {\n          \"island\": [[" + lead + ", 100, -50]],") != std::string::npos);
  CHECK(text.find("\"block\": [[" + a + ", 30, 5, -1]]") != std::string::npos);

  // What holds no more is not written: a home from before a track was moved, one of a track that is gone.
  d.edit(ops::moveTracks(d.p(), std::vector{d.pad}, {}));
  d.edit(ops::deleteTracks(d.p(), std::vector{d.lead}));
  const LoadedProject later = reload(save(d));
  CHECK(later.view.circuitHomes->of(kIslands).places.size() == 1);  // Band's row
}

TEST_CASE("circuit places: a wrong entry in a file is named, and costs only itself") {
  Doc d;
  d.move(island(d.lead), 100.0f, 50.0f);
  d.move(island(d.pad), 7.0f, 8.0f);
  d.home(island(d.bass), 0.0f, 400.0f);
  const std::string text = save(d), lead = std::to_string(d.lead.value), pad = std::to_string(d.pad.value);
  const std::string good = "[" + lead + ", 100, 50]";
  REQUIRE(text.find(good) != std::string::npos);
  const std::string wrong[] = {"[987654, 100, 50]", "[" + pad + ", 100, 50]", "[" + lead + ", 100]", "[" + lead + ", 100, 50, 0, 1]", "[" + lead + ", 1.5, 50]",
                               "[" + lead + ", 100, 20000000]", "[" + std::to_string(d.a.value) + ", 100, 50]", "[0, 1, 1]", "\"x\"",
                               "[" + lead + ", 100, 50, 9000000000]"};
  for (const std::string& w : wrong) {
    CAPTURE(w);
    std::string bad = text;
    bad.replace(bad.find(good), good.size(), w);
    const auto strict = parseProject(bad);
    REQUIRE_FALSE(strict.ok());
    CHECK(strict.error().message.find("$.view.circuit.islands.moved.island[") != std::string::npos);
    std::vector<std::string> notes;
    const auto r = parseProject(bad, {.fileName = {}, .repairs = &notes});
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    CHECK(notes.size() == 1);
    CHECK(withoutPlaces(*r->project) == withoutPlaces(d.p()));
    REQUIRE(r->project->circuitPlaces);
    CHECK(r->project->circuitPlaces->of(kIslands).places.size() == 1);
    CHECK(stands(circuitSpot(*r->project, r->view, kIslands, island(d.bass), d.master().value), 0.0f, 400.0f, false));
  }
}

// What the user sees: where every island, row and top-level block is, in each layout.
namespace {
using Picture = std::map<std::pair<int, PlaceKey>, CircuitPlace>;

struct World {  // a document with the view's arranger beside it: what has no place gets a home, once
  DocumentStore store;
  float next = 0.0f;
  uint32_t seed = 1;
  uint32_t draw(uint32_t n) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % n;
  }
  const Project& p() const { return *store.current(); }
  template <class F>
  void each(F&& f) const {
    const PlaceIndex index(p());
    forEachTrack(p(), [&](const Track& t, const Track*) {
      for (const PlaceKey k : {island(t.id), row(t.id)})
        if (const uint32_t parent = index.parentOf(k)) f(k, parent);
    });
  }
  int arrange() {
    int made = 0;
    for (const CircuitLayout l : {kCards, kIslands}) {
      std::vector<CircuitPlace> homes;
      each([&](PlaceKey k, uint32_t parent) {
        if (!circuitSpot(p(), store.view(), l, k, parent)) homes.push_back({k, parent, next += 10.0f, -next, static_cast<int32_t>(draw(3)), 0});
      });
      keepCircuitHomes(store.view(), p(), l, homes);
      made += static_cast<int>(homes.size());
    }
    return made;
  }
  Picture picture() const {
    Picture out;
    for (const CircuitLayout l : {kCards, kIslands}) {
      each([&](PlaceKey k, uint32_t parent) {
        const auto s = circuitSpot(p(), store.view(), l, k, parent);
        REQUIRE(s);
        out[{static_cast<int>(l), k}] = {k, parent, s->x, s->y, s->band, s->user};
      });
      if (p().circuitPlaces)
        for (const CircuitPlace& c : p().circuitPlaces->of(l).places)
          if (c.key.part == PlacePart::Block) out[{static_cast<int>(l), c.key}] = c;
    }
    return out;
  }
};
}  // namespace

TEST_CASE("circuit places: whatever is done, undo and redo show the very picture that was there, and the file opens as it") {
  for (uint32_t seed = 1; seed <= 12; ++seed) {
    CAPTURE(seed);
    World w;
    w.seed = seed;
    w.store.setDeviceLibrary(&library());
    w.arrange();
    std::vector<Picture> seen{w.picture()};
    std::vector<int> what;
    for (int step = 0; step < 60; ++step) {
      const Project& p = w.p();
      IdSource& ids = w.store.ids();
      std::vector<TrackId> main, groups;
      std::vector<DeviceId> blocks;
      forEachTrack(p, [&](const Track& t, const Track*) {
        if (t.kind == TrackKind::Master || t.kind == TrackKind::Return) return;
        main.push_back(t.id);
        if (t.kind == TrackKind::Group) groups.push_back(t.id);
        for (const DevicePtr& d : t.devices)
          if (!d->group.valid()) blocks.push_back(d->id);
      });
      const auto any = [&](const auto& v) { return v[w.draw(static_cast<uint32_t>(v.size()))]; };
      const CircuitLayout l = w.draw(2) != 0 ? kIslands : kCards;
      const At at{static_cast<float>(w.draw(2000)), static_cast<float>(w.draw(2000)) - 1000.0f, static_cast<int32_t>(w.draw(2))};
      std::optional<ops::EditResult> e;
      const int kind = main.size() < 3 ? 0 : static_cast<int>(w.draw(11));
      switch (kind) {
        case 0: e = ops::createTrack(p, ids, TrackKind::Audio); break;
        case 1: e = ops::groupTracks(p, ids, std::vector{any(main)}); break;
        case 2: e = ops::moveTracks(p, std::vector{any(main)}, groups.empty() || w.draw(3) == 0 ? TrackId{} : any(groups)); break;
        case 3: e = ops::deleteTracks(p, std::vector{any(main)}); break;
        case 4: e = ops::duplicateTracks(p, ids, std::vector{any(main)}); break;
        case 5: if (!groups.empty()) e = ops::ungroupTracks(p, std::vector{any(groups)}); break;
        case 6: e = ops::resetCircuitLayout(p, l, w.draw(2) != 0 ? any(main) : TrackId{}); break;
        case 7: {
          const TrackId t = any(main);
          if (findTrackPtr(p, t)->kind != TrackKind::Group) e = ops::addDevice(p, ids, t, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath);
          break;
        }
        default: {
          ops::Edit m;
          m.command = SetCircuitPlaces{l, {{blocks.empty() || w.draw(2) != 0 ? island(any(main)) : block(any(blocks)), at}}, {}};
          e = std::move(m);
        }
      }
      if (!e || !e->ok()) continue;
      const size_t steps = w.store.history().entries().size();
      CAPTURE(kind);
      const pq::Status st = w.store.dispatch((*e)->command);
      if (!st.ok() && kind == 2) continue;  // (a group into itself: refused)
      REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
      if (w.store.history().entries().size() == steps) continue;
      w.arrange();
      seen.push_back(w.picture());
      what.push_back(kind);
      // What is stored holds: each place in what its thing is in.
      const PlaceIndex index(w.p());
      if (w.p().circuitPlaces)
        for (const LayoutPlaces& x : w.p().circuitPlaces->layouts) {
          CHECK(std::is_sorted(x.places.begin(), x.places.end(), [](const CircuitPlace& a, const CircuitPlace& b) { return a.key < b.key; }));
          for (const CircuitPlace& c : x.places) CHECK(index.parentOf(c.key) == c.parent);
        }
    }
    CHECK(what.size() > 30);
    const auto check = [&](size_t i) {
      CAPTURE(i);
      CHECK(w.arrange() == 0);  // nothing is without a place: the arranger has nothing to do
      CHECK(w.picture() == seen[i]);
    };
    for (int round = 0; round < 2; ++round) {
      for (size_t i = seen.size() - 1; i > 0; --i) {
        REQUIRE(w.store.undo());
        check(i - 1);
      }
      for (size_t i = 1; i < seen.size(); ++i) {
        REQUIRE(w.store.redo());
        check(i);
      }
    }
    const auto text = serializeProject(w.p(), w.store.view());
    REQUIRE(text.ok());
    LoadedProject again = reload(*text);
    World opened;
    opened.store.reset(again.project);
    opened.store.view() = std::move(again.view);
    CHECK(opened.arrange() == 0);
    CHECK(opened.picture() == seen.back());
  }
}

TEST_CASE("circuit places: a big set (134 tracks, 4658 blocks) costs its file some kilobytes") {
  DocumentStore store;
  store.setDeviceLibrary(&library());
  const auto edit = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return e->tracks;
  };
  const TrackId first = edit(ops::createTrack(*store.current(), store.ids(), TrackKind::Audio)).at(0);
  for (int i = 0; i < 34; ++i)
    edit(ops::addDevice(*store.current(), store.ids(), first, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath));
  std::vector<TrackId> tracks{first};
  while (tracks.size() < 134) {
    const std::vector<TrackId> some(tracks.begin(), tracks.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(tracks.size(), 134 - tracks.size())));
    for (const TrackId t : edit(ops::duplicateTracks(*store.current(), store.ids(), some))) tracks.push_back(t);
  }
  while ([&] { size_t n = 0; forEachTrack(*store.current(), [&](const Track& t, const Track*) { n += t.devices.size(); }); return n; }() < 4658)
    for (int i = 0; i < 102; ++i)
      edit(ops::addDevice(*store.current(), store.ids(), tracks[static_cast<size_t>(i)], std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath));
  for (size_t g = 0; g + 5 <= 130; g += 5) edit(ops::groupTracks(*store.current(), store.ids(), std::vector(tracks.begin() + static_cast<std::ptrdiff_t>(g), tracks.begin() + static_cast<std::ptrdiff_t>(g) + 5)));

  const std::string none = *serializeProject(*store.current(), store.view());
  // Opened once in each of the four layouts: a home for every island and row.
  const PlaceIndex index(*store.current());
  size_t homes = 0;
  for (size_t l = 0; l < kCircuitLayouts; ++l) {
    std::vector<CircuitPlace> made;
    float at = -30000.0f;
    forEachTrack(*store.current(), [&](const Track& t, const Track*) {
      for (const PlaceKey k : {island(t.id), row(t.id)})
        if (const uint32_t parent = index.parentOf(k)) made.push_back({k, parent, at += 313.0f, -at, static_cast<int32_t>(made.size() % 4), 0});
    });
    keepCircuitHomes(store.view(), *store.current(), static_cast<CircuitLayout>(l), made);
    homes = made.size();
  }
  const std::string opened = *serializeProject(*store.current(), store.view());
  // Every tenth block and every fourth island moved by hand, in one of them.
  SetCircuitPlaces c;
  size_t n = 0;
  forEachTrack(*store.current(), [&](const Track& t, const Track*) {
    if (n++ % 4 == 0) c.places.push_back({island(t.id), At{1234.0f, -567.0f, 0}});
    for (size_t i = 0; i < t.devices.size(); i += 10) c.places.push_back({block(t.devices[i]->id), At{-123.0f, 45.0f, 0}});
  });
  REQUIRE(store.dispatch(c).ok());
  const std::string moved = *serializeProject(*store.current(), store.view());
  MESSAGE("the file: ", none.size(), " bytes; ", homes, " homes in each of four layouts: +", opened.size() - none.size(), "; ", c.places.size(),
          " things moved in one: +", moved.size() - opened.size());
  CHECK(opened.size() - none.size() < 4 * 5000);  // [12345, -12345, -12345, 1] at most
  CHECK(moved.size() - opened.size() < 28 * c.places.size());
  CHECK(*reload(moved).project == *store.current());
}

// ---- IS.16: arranged in one of several ways ----------------------------------------------------------------------------------------

TEST_CASE("circuit places (IS.16): a shuffle is one undo step that touches no sound; what the user has put somewhere stays, the homes are the shuffle's own") {
  Doc d;
  d.move(island(d.lead), 100.0f, 50.0f);
  d.home(island(d.pad), 0.0f, 400.0f);
  const Snapshot before = d.store.current();
  const size_t steps = d.store.history().entries().size();
  d.edit(ops::shuffleCircuitLayout(d.p(), kIslands));
  CHECK(d.store.history().entries().size() == steps + 1);
  CHECK(d.store.history().entries().back().label == "Shuffle Layout");
  CHECK_FALSE(d.store.lastChanges().structural());
  CHECK(sameButPlaces(d.p(), *before));
  CHECK(d.p().circuitPlaces->of(kIslands).shuffles == 1);
  CHECK(d.p().circuitPlaces->of(kCards).shuffles == 0);
  CHECK(stands(d.spot(island(d.lead)), 100.0f, 50.0f, true));
  CHECK_FALSE(d.spot(island(d.pad)));
  d.home(island(d.pad), 700.0f, 0.0f);  // the arranger's, in the other picture
  d.edit(ops::shuffleCircuitLayout(d.p(), kIslands));
  CHECK(d.p().circuitPlaces->of(kIslands).shuffles == 2);
  CHECK_FALSE(d.spot(island(d.pad)));
  d.home(island(d.pad), 900.0f, 0.0f);
  // Each picture again.
  REQUIRE(d.store.undo());
  CHECK(stands(d.spot(island(d.pad)), 700.0f, 0.0f, false));
  REQUIRE(d.store.undo());
  CHECK(d.store.current() == before);
  CHECK(stands(d.spot(island(d.pad)), 0.0f, 400.0f, false));
  REQUIRE(d.store.redo());
  CHECK(stands(d.spot(island(d.pad)), 700.0f, 0.0f, false));
  CHECK(stands(d.spot(island(d.lead)), 100.0f, 50.0f, true));
  // Reset Layout arranges this shuffle afresh.
  d.edit(ops::resetCircuitLayout(d.p(), kIslands));
  CHECK(d.p().circuitPlaces->of(kIslands).shuffles == 1);
  CHECK_FALSE(d.spot(island(d.lead)));
  CHECK_FALSE(ops::shuffleCircuitLayout(d.p(), static_cast<CircuitLayout>(9)).ok());
}

TEST_CASE("circuit places (IS.16): a row put somewhere stands there while the rest is arranged as it was; after a shuffle and a reset it is still on its side") {
  Doc d;
  constexpr uint32_t kNow = 3;
  const PlaceKey master = row(d.master());
  const auto spot = [&](uint32_t arrangement) { return circuitSpot(d.p(), d.store.view(), kIslands, master, d.master().value, arrangement); };
  const auto side = [&] { return rowSide(d.p(), kIslands, d.master().value); };
  CHECK(side() == RowSide::Right);
  const auto put = [&](RowSide to, float x, float y) {
    SetCircuitPlaces c;
    c.layout = kIslands;
    c.places.push_back({master, SetCircuitPlaces::At{x, y, rowBand(to, kNow)}});
    REQUIRE(d.store.dispatch(c).ok());
  };
  put(RowSide::Bottom, 300.0f, 2000.0f);
  CHECK(side() == RowSide::Bottom);
  CHECK(stands(spot(kNow), 300.0f, 2000.0f, true));
  CHECK_FALSE(spot(kNow + 1));  // (the rest is somewhere else)
  CHECK(*reload(save(d)).project == d.p());
  const Snapshot there = d.store.current();
  d.edit(ops::shuffleCircuitLayout(d.p(), kIslands));
  CHECK(side() == RowSide::Bottom);
  CHECK_FALSE(spot(kNow));
  CHECK(*reload(save(d)).project == d.p());
  REQUIRE(d.store.undo());
  CHECK(d.store.current() == there);
  d.edit(ops::resetCircuitLayout(d.p(), kIslands));
  CHECK(side() == RowSide::Bottom);
  CHECK_FALSE(spot(kNow));
  // The menu: the side alone; Right is what a row without any has.
  d.edit(ops::setRowSide(d.p(), kIslands, d.master(), RowSide::Top));
  CHECK(side() == RowSide::Top);
  CHECK_FALSE(spot(kNow));
  d.edit(ops::setRowSide(d.p(), kIslands, d.master(), RowSide::Right));
  CHECK(side() == RowSide::Right);
  CHECK(d.p().circuitPlaces->of(kIslands).find(master) == nullptr);
  put(RowSide::Right, 40.0f, -20.0f);  // (moved a little on its own side: not after a shuffle)
  CHECK(stands(spot(kNow), 40.0f, -20.0f, true));
  d.edit(ops::shuffleCircuitLayout(d.p(), kIslands));
  CHECK(d.p().circuitPlaces->of(kIslands).find(master) == nullptr);
  CHECK_FALSE(ops::setRowSide(d.p(), kIslands, d.lead, RowSide::Top).ok());
  CHECK_FALSE(ops::setRowSide(d.p(), kIslands, d.master(), static_cast<RowSide>(4)).ok());
}

TEST_CASE("circuit homes (IS.16): those of one arrangement say nothing about another; an undo keeps the arrangement that is shown") {
  Doc d;
  const auto home = [&](TrackId t, float x, uint32_t arrangement) {
    const CircuitPlace h{island(t), PlaceIndex(d.p()).parentOf(island(t)), x, 0.0f, 0, 0};
    keepCircuitHomes(d.store.view(), d.p(), kIslands, std::span(&h, 1), arrangement);
  };
  const auto spot = [&](TrackId t, uint32_t arrangement) { return circuitSpot(d.p(), d.store.view(), kIslands, island(t), PlaceIndex(d.p()).parentOf(island(t)), arrangement); };
  home(d.pad, 10.0f, 1);
  home(d.bass, 20.0f, 1);
  CHECK(stands(spot(d.pad, 1), 10.0f, 0.0f, false));
  CHECK_FALSE(spot(d.pad, 2));
  CHECK_FALSE(d.spot(island(d.pad)));
  d.edit(ops::moveTracks(d.p(), std::vector{d.pad}, {}, d.bass));
  // Another way is chosen, then the edit from before it is undone: what stands as chosen stays, what comes back is new in it.
  home(d.bass, 220.0f, 2);
  home(d.pad, 210.0f, 2);
  CHECK_FALSE(spot(d.bass, 1));
  REQUIRE(d.store.undo());
  CHECK(stands(spot(d.bass, 2), 220.0f, 0.0f, false));
  CHECK_FALSE(spot(d.bass, 1));
  CHECK_FALSE(spot(d.pad, 2));
  home(d.pad, 205.0f, 2);
  REQUIRE(d.store.redo());
  CHECK(stands(spot(d.bass, 2), 220.0f, 0.0f, false));
  CHECK(stands(spot(d.pad, 2), 210.0f, 0.0f, false));
}

TEST_CASE("circuit places (IS.16): the shuffles and which arrangement the homes are of are in the file; a missing one reads as 0") {
  Doc d;
  CHECK(d.p().circuitPlaces == nullptr);
  d.edit(ops::shuffleCircuitLayout(d.p(), kIslands));
  const std::string bare = save(d);
  REQUIRE(reload(bare).project->circuitPlaces);
  CHECK(reload(bare).project->circuitPlaces->of(kIslands).shuffles == 1);
  CHECK(reload(bare).view.circuitHomes == nullptr);
  d.edit(ops::shuffleCircuitLayout(d.p(), kIslands));
  const CircuitPlace h{island(d.bass), d.master().value, 5.0f, 6.0f, -8192, 0};
  keepCircuitHomes(d.store.view(), d.p(), kIslands, std::span(&h, 1), 261);
  const std::string text = save(d);
  const LoadedProject again = reload(text);
  CHECK(*again.project == d.p());
  CHECK(again.project->circuitPlaces->of(kIslands).shuffles == 2);
  REQUIRE(again.view.circuitHomes);
  CHECK(*again.view.circuitHomes == *d.store.view().circuitHomes);
  CHECK(stands(circuitSpot(*again.project, again.view, kIslands, island(d.bass), d.master().value, 261), 5.0f, 6.0f, false));
  CHECK_FALSE(circuitSpot(*again.project, again.view, kIslands, island(d.bass), d.master().value));
  CHECK(*serializeProject(*again.project, again.view) == text);
  // The homes of before a shuffle are not written.
  d.edit(ops::shuffleCircuitLayout(d.p(), kIslands));
  CHECK(save(d).find("\"homes\"") == std::string::npos);
  // Without them.
  const auto without = [&](std::string s, const std::string& what) {
    const size_t at = s.find(what);
    REQUIRE(at != std::string::npos);
    return s.erase(at, what.size());
  };
  CHECK(reload(without(text, "\"shuffles\": 2,")).project->circuitPlaces == nullptr);
  CHECK(reload(without(text, "\"arrangement\": 261,")).view.circuitHomes->of(kIslands).arrangement == 0);
  // A wrong one is named, and costs only itself.
  for (const char* wrong : {"-1", "4294967296", "1.5", "\"x\""}) {
    CAPTURE(wrong);
    std::string bad = text;
    bad.replace(bad.find("\"arrangement\": 261") + 15, 3, wrong);
    const auto strict = parseProject(bad);
    REQUIRE_FALSE(strict.ok());
    CHECK(strict.error().message.find("$.view.circuit.islands.arrangement") != std::string::npos);
    std::vector<std::string> notes;
    const auto r = parseProject(bad, {.fileName = {}, .repairs = &notes});
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    CHECK(notes.size() == 1);
    REQUIRE(r->project->circuitPlaces);
    REQUIRE(r->view.circuitHomes);
    CHECK(r->view.circuitHomes->of(kIslands).arrangement == 0);
    CHECK(r->project->circuitPlaces->of(kIslands).shuffles == 2);
  }
}

// The circuit's order "Date Added" reads the tracks' ids (views island_order.h): what is made later has the larger one, whatever
// makes it, also after an undo and in a file that is opened again.
TEST_CASE("track ids (IS.16): each new track's is larger than any there was, created, grouped, duplicated, pasted, bounced, after undo, reset and reopening") {
  DocumentStore store;
  store.setDeviceLibrary(&library());
  uint32_t most = maxEntityId(*store.current());
  size_t made = 0;
  const auto newer = [&](const std::vector<TrackId>& tracks) {
    REQUIRE_FALSE(tracks.empty());
    const uint32_t before = most;
    for (const TrackId t : tracks) {
      CHECK(findTrackPtr(*store.current(), t) != nullptr);
      CHECK(t.value > before);
      most = std::max(most, t.value);
      ++made;
    }
    most = std::max(most, maxEntityId(*store.current()));
  };
  const auto edit = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    newer(e->tracks);
    return e->tracks;
  };
  const Snapshot& now = store.current();
  const TrackId a = edit(ops::createTrack(*now, store.ids(), TrackKind::Midi)).at(0), b = edit(ops::createTrack(*now, store.ids(), TrackKind::Audio, a)).at(0);
  edit(ops::createTrack(*now, store.ids(), TrackKind::Return));
  const std::vector<TrackId> both{a, b};
  const TrackId group = edit(ops::groupTracks(*now, store.ids(), both)).at(0);
  edit(ops::duplicateTracks(*now, store.ids(), std::vector{group}));  // (with what is in it)
  const auto set = ops::copyTracks(*now, both);
  REQUIRE(set.ok());
  edit(ops::pasteTracks(*now, store.ids(), *set));
  // What an undo takes back is not handed out again; a redo has the track as it was.
  const TrackId gone = edit(ops::createTrack(*now, store.ids(), TrackKind::Midi)).at(0);
  REQUIRE(store.undo());
  CHECK(findTrackPtr(*store.current(), gone) == nullptr);
  edit(ops::createTrack(*now, store.ids(), TrackKind::Midi));
  // Between projects, and opened from a file: larger than any in it.
  DocumentStore other;
  other.setDeviceLibrary(&library());
  const auto pasted = ops::pasteTracks(*other.current(), other.ids(), *set);
  REQUIRE(pasted.ok());
  const uint32_t there = maxEntityId(*other.current());
  REQUIRE(other.dispatch(pasted->command).ok());
  for (const TrackId t : pasted->tracks) CHECK(t.value > there);
  const auto text = serializeProject(*store.current(), store.view());
  REQUIRE(text.ok());
  store.reset(reload(*text).project);
  edit(ops::createTrack(*now, store.ids(), TrackKind::Midi));
  CHECK(made >= 10);
}
