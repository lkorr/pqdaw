// BR25.B: copies of whole tracks (ops::duplicateTracks, copyTracks, pasteTracks, edit_track_copy.h): what they hold, where they go,
// which cables, sends and lanes come along, that nothing else in the song changes, one undo step; their view state.

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "edit_helpers.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_track_copy.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/serialize.h"

using namespace edit_test;

namespace {

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// Bass (a clip, volume automated, armed, a send to Echo), Loop, and the return Echo. A value block on each of Bass and Loop, off
// the path; Bass's turns Loop's (`out`) and one more of its own (`own`), Loop's turns one of Bass's (`in`).
struct Doc {
  DocumentStore store;
  TrackId bass, loop, echo;
  DeviceId a, a2, a3, b, b2;
  WireId own, out, in;
  Doc() {
    store.setDeviceLibrary(&library());
    bass = edit(ops::createTrack(p(), store.ids(), TrackKind::Midi, {}, "Bass", Colour{0xE68632})).tracks.at(0);
    loop = edit(ops::createTrack(p(), store.ids(), TrackKind::Audio, bass, "Loop", Colour{0x46A5E8})).tracks.at(0);
    echo = edit(ops::createTrack(p(), store.ids(), TrackKind::Return, {}, "Echo")).tracks.at(0);
    edit(ops::insertEmptyClip(p(), store.ids(), bass, kBar, 3 * kBar, "Riff"));
    a = value(bass), a2 = value(bass), a3 = value(bass), b = value(loop), b2 = value(loop);
    own = cable(a, a2);
    out = cable(a, b);
    in = cable(b2, a3);
    lane(bass, ParamRef::track(ParamKind::TrackVolume, bass));
    lane(bass, ParamRef::wireAmount(own));
    REQUIRE(store.dispatch(SetSendLevel{bass, echo, -6.0f}).ok());
    lane(bass, ParamRef::track(ParamKind::TrackSend, bass, echo));
    REQUIRE(store.dispatch(SetTrackArm{bass, true}).ok());
  }
  const Project& p() const { return *store.current(); }
  const Track& t(TrackId id) const {
    const Track* x = findTrackPtr(p(), id);
    REQUIRE(x != nullptr);
    return *x;
  }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    commit(store, e);
    return *e;
  }
  DeviceId value(TrackId track) {
    return edit(ops::addDevice(p(), store.ids(), track, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  }
  WireId cable(DeviceId from, DeviceId to) {
    return edit(ops::connectDepthWire(p(), store.ids(), from, "out", to, std::string(kValueParam), 0.25)).wires.at(0);
  }
  LaneId lane(TrackId track, ParamRef r) {
    auto l = std::make_shared<AutomationLane>();
    l->id = store.ids().lane();
    l->param = r;
    l->points = {{0, 0.25f, 0.0f, store.ids().breakpoint()}, {kBar, 0.5f, 0.0f, store.ids().breakpoint()}};
    const pq::Status st = store.dispatch(AddAutomationLane{track, l});
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return l->id;
  }
  std::vector<Wire> between(DeviceId from, DeviceId to) const {
    std::vector<Wire> w;
    for (const Wire& x : wiresOf(p()))
      if (x.from == from && x.to == to) w.push_back(x);
    return w;
  }
  const AutomationLane* laneOf(TrackId track, ParamRef r) const {
    for (const LanePtr& l : t(track).lanes)
      if (l->param == r) return l.get();
    return nullptr;
  }
  std::vector<std::string> names() const {
    std::vector<std::string> n;
    forEachTrack(p(), [&](const Track& x, const Track*) {
      if (x.kind != TrackKind::Master) n.push_back(x.name);
    });
    return n;
  }
};

DeviceId copyOf(const ops::Edit& e, DeviceId d) {
  for (const auto& [from, to] : e.copies)
    if (from == d) return to;
  return {};
}
using Names = std::vector<std::string>;

// No id twice, and what is saved also loads.
void checkSound(const Project& p) {
  std::set<uint32_t> ids;
  forEachTrack(p, [&](const Track& t, const Track*) {
    CHECK(ids.insert(t.id.value).second);
    for (const DevicePtr& d : t.devices) CHECK(ids.insert(d->id.value).second);
    for (const LanePtr& l : t.lanes) CHECK(ids.insert(l->id.value).second);
    for (const ClipSlot& c : t.clips) CHECK(ids.insert(c.id.value).second);
  });
  for (const Wire& w : wiresOf(p)) CHECK(ids.insert(w.id.value).second);
  const auto text = serializeProject(p);
  REQUIRE(text.ok());
  const auto again = parseProject(*text);
  CHECK_MESSAGE(again.ok(), (again.ok() ? std::string() : again.error().message));
}

}  // namespace

TEST_CASE("track copy (BR25.B): Duplicate: clips, blocks, automation, send, colour, right after it; the original as it was") {
  Doc d;
  const Track before = d.t(d.bass);
  const Track loop = d.t(d.loop);
  ops::TrackCopies made;
  const ops::Edit e = d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.bass}, &made));  // (commit: one undo step)
  REQUIRE(e.tracks.size() == 1);
  CHECK(d.names() == Names{"Bass", "Bass 2", "Loop", "Echo"});
  const Track& c = d.t(e.tracks[0]);
  CHECK(d.t(d.bass) == before);
  CHECK(d.t(d.loop) == loop);
  CHECK(c.colour == before.colour);
  CHECK(c.kind == TrackKind::Midi);
  CHECK(before.mixer.arm);
  CHECK_FALSE(c.mixer.arm);
  CHECK(c.clips.size() == before.clips.size());
  CHECK(c.clips.at(0).start() == kBar);
  CHECK(c.devices.size() == before.devices.size());
  REQUIRE(c.mixer.sends.size() == 1);
  CHECK(c.mixer.sends[0].levelDb == -6.0f);
  // Its automation: the volume, the send, the depth of its own cable.
  CHECK(c.lanes.size() == 3);
  CHECK(d.laneOf(c.id, ParamRef::track(ParamKind::TrackVolume, c.id)) != nullptr);
  CHECK(d.laneOf(c.id, ParamRef::track(ParamKind::TrackSend, c.id, d.echo)) != nullptr);
  const std::vector<Wire> own = d.between(copyOf(e, d.a), copyOf(e, d.a2));
  REQUIRE(own.size() == 1);
  CHECK(own[0].amount == 0.25);
  const AutomationLane* depth = d.laneOf(c.id, ParamRef::wireAmount(own[0].id));
  REQUIRE(depth != nullptr);
  CHECK(depth->points.size() == 2);
  CHECK(made.lanes.size() == 3);
  CHECK(made.tracks == std::vector{std::pair{d.bass, c.id}});
  // What another track sends into it feeds the copy too; what it sends into another track is not doubled there.
  CHECK(d.between(d.b2, copyOf(e, d.a3)).size() == 1);
  CHECK(d.between(copyOf(e, d.a), d.b).empty());
  checkSound(d.p());
}

TEST_CASE("track copy (BR25.B): several tracks go together after the last one, cables and sends among them stay among the copies") {
  Doc d;
  const ops::Edit e = d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.loop, d.bass, d.echo}));
  REQUIRE(e.tracks.size() == 3);
  CHECK(d.names() == Names{"Bass", "Loop", "Bass 2", "Loop 2", "Echo", "Echo 2"});
  const TrackId bass = e.tracks[0], echo = e.tracks[2];
  CHECK(d.between(copyOf(e, d.a), copyOf(e, d.b)).size() == 1);
  CHECK(d.between(copyOf(e, d.a), d.b).empty());
  CHECK(d.between(d.b2, copyOf(e, d.a3)).empty());
  REQUIRE(d.t(bass).mixer.sends.size() == 1);
  CHECK(d.t(bass).mixer.sends[0].target == echo);
  CHECK(d.laneOf(bass, ParamRef::track(ParamKind::TrackSend, bass, echo)) != nullptr);
  checkSound(d.p());
}

TEST_CASE("track copy (BR25.B): a group goes with what is in it, a member stays in its group; names; the master is refused") {
  Doc d;
  const TrackId g = d.edit(ops::groupTracks(d.p(), d.store.ids(), std::vector{d.bass, d.loop}, "Low")).tracks.at(0);
  // (A member named along with its group is not copied twice.)
  const ops::Edit e = d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{g, d.bass}));
  REQUIRE(e.tracks.size() == 1);
  CHECK(d.names() == Names{"Low", "Bass", "Loop", "Low 2", "Bass 2", "Loop 2", "Echo"});
  CHECK(d.t(e.tracks[0]).children.size() == 2);
  CHECK(d.t(e.tracks[0]).colour == d.t(g).colour);
  checkSound(d.p());
  const ops::Edit m = d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.bass}));
  CHECK(d.t(m.tracks.at(0)).name == "Bass 3");
  REQUIRE(d.t(g).children.size() == 3);
  CHECK(d.t(g).children[1]->id == m.tracks.at(0));
  // An automatic name: the next free one.
  const TrackId midi = d.edit(ops::createTrack(d.p(), d.store.ids(), TrackKind::Midi, {})).tracks.at(0);
  const ops::Edit n = d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{midi}));
  CHECK(d.t(n.tracks.at(0)).name != d.t(midi).name);
  CHECK(d.t(n.tracks.at(0)).name.ends_with(d.t(midi).name.substr(d.t(midi).name.find(' '))));

  CHECK_FALSE(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.p().master->id}).ok());
  CHECK_FALSE(ops::duplicateTracks(d.p(), d.store.ids(), std::vector<TrackId>{}).ok());
}

TEST_CASE("track copy (BR25.B): take lanes: the comp of the copy is of its own takes") {
  Doc d;
  auto take = std::make_shared<TakeLane>();
  take->id = d.store.ids().lane();
  take->name = "Take 1";
  REQUIRE(d.store.dispatch(AddTakeLane{d.bass, take}).ok());
  REQUIRE(d.store.dispatch(SetAuditionTake{d.bass, take->id}).ok());
  const ops::Edit e = d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.bass}));
  const Track& c = d.t(e.tracks.at(0));
  REQUIRE(c.takes.size() == 1);
  CHECK(c.takes[0]->name == "Take 1");
  CHECK_FALSE(c.takes[0]->id == take->id);
  CHECK(c.auditionTake == c.takes[0]->id);
}

TEST_CASE("track copy (BR25.B): cut and paste puts the track back with its cables, also those into other tracks; copy and paste does not double them") {
  Doc d;
  const pq::Result<ops::TrackSet> set = ops::copyTracks(d.p(), std::vector{d.bass});
  REQUIRE(set.ok());
  CHECK(set->wires.size() >= 3);
  // Pasted while the original is there: as Duplicate, but after the track that is selected.
  const ops::Edit twice = d.edit(ops::pasteTracks(d.p(), d.store.ids(), *set, std::vector{d.loop}));
  CHECK(d.names() == Names{"Bass", "Loop", "Bass 2", "Echo"});
  CHECK(d.between(copyOf(twice, d.a), d.b).empty());
  REQUIRE(d.store.undo());

  d.edit(ops::deleteTracks(d.p(), std::vector{d.bass}));
  CHECK(d.names() == Names{"Loop", "Echo"});
  const ops::Edit e = d.edit(ops::pasteTracks(d.p(), d.store.ids(), *set, std::vector{d.loop}));
  CHECK(d.names() == Names{"Loop", "Bass", "Echo"});
  CHECK(d.between(copyOf(e, d.a), d.b).size() == 1);    // turns Loop's knob again
  CHECK(d.between(d.b2, copyOf(e, d.a3)).size() == 1);  // and is turned by Loop
  const Track& c = d.t(e.tracks.at(0));
  CHECK(c.clips.size() == 1);
  CHECK(c.lanes.size() == 3);
  checkSound(d.p());
  // A second paste of the same, and one with the return it sent to gone.
  d.edit(ops::pasteTracks(d.p(), d.store.ids(), *set, std::vector{c.id}));
  CHECK(d.names() == Names{"Loop", "Bass", "Bass 2", "Echo"});
  d.edit(ops::deleteTracks(d.p(), std::vector{d.echo}));
  const ops::Edit dry = d.edit(ops::pasteTracks(d.p(), d.store.ids(), *set));
  CHECK(d.t(dry.tracks.at(0)).mixer.sends.empty());
  CHECK(d.names() == Names{"Loop", "Bass", "Bass 2", "Bass 3"});  // none selected: at the end
  checkSound(d.p());
}

TEST_CASE("track copy (BR25.B): the copies look as their originals: height, fold, lanes shown; a refused edit leaves nothing behind") {
  Doc d;
  ViewState& v = d.store.view();
  v.tracks[d.bass] = TrackView{true, 97};
  const LaneId volume = d.laneOf(d.bass, ParamRef::track(ParamKind::TrackVolume, d.bass))->id;
  v.lanes[volume] = LaneView{false, 33};
  const size_t tracks = v.tracks.size(), lanes = v.lanes.size();
  ops::TrackCopies made;
  const auto e = ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.bass}, &made);
  REQUIRE(e.ok());
  ops::copyTrackViews(v, *e, made);
  CHECK(v.tracks.at(e->tracks.at(0)).height == 97);
  CHECK(v.tracks.at(e->tracks.at(0)).folded);
  const auto l = std::find_if(made.lanes.begin(), made.lanes.end(), [&](const auto& x) { return x.first == volume; });
  REQUIRE(l != made.lanes.end());
  CHECK(v.lanes.at(l->second).height == 33);
  CHECK_FALSE(v.lanes.at(l->second).visible);
  ops::forgetTrackViews(v, *e, made);
  CHECK(v.tracks.size() == tracks);
  CHECK(v.lanes.size() == lanes);
}
