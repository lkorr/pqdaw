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
#include "pq/document/audio_in.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_track_copy.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/note_devices.h"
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
  LaneId lane(TrackId track, ParamRef r, float v0 = 0.25f, float v1 = 0.5f) {
    auto l = std::make_shared<AutomationLane>();
    l->id = store.ids().lane();
    l->param = r;
    l->points = {{0, v0, 0.0f, store.ids().breakpoint()}, {kBar, v1, 0.0f, store.ids().breakpoint()}};
    cmd(AddAutomationLane{track, l});
    return l->id;
  }
  void cmd(const Command& c) {
    const pq::Status st = store.dispatch(c);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  TrackId track(TrackKind kind, const char* name) { return edit(ops::createTrack(p(), store.ids(), kind, loop, name)).tracks.at(0); }
  // Ctrl+X: what it holds, and the tracks gone.
  ops::TrackSet cut(std::vector<TrackId> tracks) {
    pq::Result<ops::TrackSet> set = ops::copyTracks(p(), tracks);
    REQUIRE(set.ok());
    edit(ops::deleteTracks(p(), tracks));
    return std::move(*set);
  }
  // Ctrl+V, as Editor::pasteTracks does it.
  ops::Edit paste(ops::TrackSet& set, std::vector<std::string>* leftOut = nullptr) {
    ops::TrackCopies made;
    const ops::Edit e = edit(ops::pasteTracks(p(), store.ids(), set, {}, &made));
    set.pasted.insert(set.pasted.end(), made.tracks.begin(), made.tracks.end());
    if (leftOut != nullptr) *leftOut = made.leftOut;
    return e;
  }
  const Send* sendOf(TrackId from, TrackId to) const {
    for (const Send& s : t(from).mixer.sends)
      if (s.target == to) return &s;
    return nullptr;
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
  // What another track sends into it feeds the copy too; what it sends into another track is there a second time.
  CHECK(d.between(d.b2, copyOf(e, d.a3)).size() == 1);
  const std::vector<Wire> out = d.between(copyOf(e, d.a), d.b);
  REQUIRE(out.size() == 1);
  CHECK(out[0].amount == 0.25);
  CHECK(d.between(d.a, d.b).size() == 1);
  CHECK(made.leftOut.empty());
  checkSound(d.p());
}

TEST_CASE("track copy (BR25.B): an automated cable into another track: the copy's has its own automation there; none onto a frozen track") {
  Doc d;
  const LaneId first = d.lane(d.loop, ParamRef::wireAmount(d.out));
  const Track loop = d.t(d.loop);
  ops::TrackCopies made;
  const ops::Edit e = d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.bass}, &made));
  const std::vector<Wire> out = d.between(copyOf(e, d.a), d.b);
  REQUIRE(out.size() == 1);
  const AutomationLane* depth = d.laneOf(d.loop, ParamRef::wireAmount(out[0].id));
  REQUIRE(depth != nullptr);
  REQUIRE(depth->points.size() == 2);
  CHECK(depth->points[1].value == 0.5f);
  CHECK(d.t(d.loop).lanes.size() == loop.lanes.size() + 1);
  REQUIRE(d.laneOf(d.loop, ParamRef::wireAmount(d.out)) != nullptr);
  CHECK(d.laneOf(d.loop, ParamRef::wireAmount(d.out))->id == first);
  CHECK(std::find(made.lanes.begin(), made.lanes.end(), std::pair{first, depth->id}) != made.lanes.end());  // (shown as the original's is)
  checkSound(d.p());
  REQUIRE(d.store.undo());
  CHECK(d.t(d.loop) == loop);

  // Cut and pasted: the same.
  ops::TrackSet set = d.cut({d.bass});
  CHECK(d.t(d.loop).lanes.empty());
  const ops::Edit back = d.paste(set);
  const std::vector<Wire> again = d.between(copyOf(back, d.a), d.b);
  REQUIRE(again.size() == 1);
  CHECK(d.laneOf(d.loop, ParamRef::wireAmount(again[0].id)) != nullptr);
  CHECK(d.t(d.loop).lanes.size() == 1);

  // A frozen track takes no automation: the copy does without that cable, and says so.
  d.cmd(SetTrackFrozen{d.loop, true});
  const Track frozen = d.t(d.loop);
  ops::TrackCopies less;
  const ops::Edit f = d.edit(ops::duplicateTracks(d.p(), d.store.ids(), back.tracks, &less));
  CHECK(less.leftOut == Names{"the cable into Loop (it is frozen)"});
  CHECK(d.between(copyOf(f, copyOf(back, d.a)), d.b).empty());
  CHECK(d.t(d.loop) == frozen);
  checkSound(d.p());
}

TEST_CASE("track copy (BR25.B): an Audio In takes one source: a copy does without its cable there and says so; after a cut it is back") {
  Doc d;
  const TrackId vox = d.track(TrackKind::Audio, "Vox");
  Wire from;
  from.mixerOut = d.bass;
  d.edit(ops::setAudioFrom(d.p(), d.store.ids(), vox, AudioFrom::output(from)));
  ops::TrackCopies made;
  d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.bass}, &made));
  CHECK(made.leftOut == Names{"the cable onto Vox's Audio In (it takes one source)"});
  REQUIRE(audioInWireOf(d.p(), vox) != nullptr);
  CHECK(audioInWireOf(d.p(), vox)->mixerOut == d.bass);
  REQUIRE(d.store.undo());

  ops::TrackSet set = d.cut({d.bass});
  CHECK(audioInWireOf(d.p(), vox) == nullptr);
  Names none;
  const ops::Edit e = d.paste(set, &none);
  CHECK(none.empty());
  REQUIRE(audioInWireOf(d.p(), vox) != nullptr);
  CHECK(audioInWireOf(d.p(), vox)->mixerOut == e.tracks.at(0));
  checkSound(d.p());
}

TEST_CASE("track copy (BR25.B): an instrument or a note device plays one track's notes: a copy's are left out and that is said; after a cut they are back") {
  Doc d;
  const TrackId lead = d.track(TrackKind::Midi, "Lead");
  DeviceId group;  // Lead's instrument, played by Bass
  for (const VoiceContexts v = voiceContexts(d.p()); const VoiceContext& c : v.list)
    if (c.home->id == lead) group = c.block->id;
  REQUIRE(group.valid());
  const auto played = [&] {
    const VoiceContexts v = voiceContexts(d.p());
    const VoiceContext* c = v.blockOf(group);
    return c != nullptr ? c->source : TrackId{};
  };
  const auto notes = [&](TrackId track, DeviceId to) {
    Wire w;
    w.id = d.store.ids().wire();
    w.noteSource = track;
    w.to = to;
    d.cmd(AddWire{w});
  };
  notes(d.bass, group);
  REQUIRE(played() == d.bass);
  ops::TrackCopies made;
  d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.bass}, &made));
  CHECK(made.leftOut == Names{"the notes into Lead (it plays one track's notes)"});
  CHECK(played() == d.bass);
  REQUIRE(d.store.undo());
  ops::TrackSet set = d.cut({d.bass});
  CHECK(played() == lead);  // (its own again)
  Names none;
  const ops::Edit e = d.paste(set, &none);
  CHECK(none.empty());
  CHECK(played() == e.tracks.at(0));

  const TrackId arp = d.track(TrackKind::Midi, "Arp");
  const DeviceId note = d.edit(ops::addDevice(d.p(), d.store.ids(), arp, "note:arpeggiator", DeviceKind::AudioEffect, 0)).devices.at(0);
  const TrackId riff = d.track(TrackKind::Midi, "Riff");
  notes(riff, note);
  ops::TrackCopies less;
  d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{riff}, &less));
  CHECK(less.leftOut == Names{"the notes into Arp (it plays one track's notes)"});
  checkSound(d.p());
}

TEST_CASE("track copy (BR25.B): Resampling: a copy that would be heard with the original is made without its source, not refused") {
  Doc d;
  const TrackId rec = d.track(TrackKind::Audio, "Rec");
  d.edit(ops::setAudioFrom(d.p(), d.store.ids(), rec, AudioFrom::resampling()));
  ops::TrackCopies made;
  const ops::Edit quiet = d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{rec}, &made));  // neither is heard: both record it
  CHECK(made.leftOut.empty());
  CHECK(audioFromOf(d.p(), quiet.tracks.at(0)).kind == AudioFromKind::Resampling);
  REQUIRE(d.store.undo());
  d.cmd(SetTrackMonitor{rec, MonitorMode::In});
  const ops::Edit heard = d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{rec}, &made));
  CHECK(made.leftOut == Names{"Resampling (another track monitors it)"});
  CHECK(audioFromOf(d.p(), heard.tracks.at(0)).kind == AudioFromKind::None);
  CHECK(audioFromOf(d.p(), rec).kind == AudioFromKind::Resampling);
  checkSound(d.p());
}

TEST_CASE("track copy (BR25.B): Resampling: of several copies only those go without it that must, and undo gives the song back") {
  Doc d;
  const TrackId rec = d.track(TrackKind::Audio, "Rec"), aside = d.track(TrackKind::Audio, "Aside");
  for (const TrackId t : {rec, aside}) d.edit(ops::setAudioFrom(d.p(), d.store.ids(), t, AudioFrom::resampling()));
  d.cmd(SetTrackOutput{aside, Output{OutputKind::None, {}}});  // (monitors the master too, but is not heard in it)
  for (const TrackId t : {rec, aside}) d.cmd(SetTrackMonitor{t, MonitorMode::In});
  const auto from = [&](TrackId t) { return audioFromOf(d.p(), t).kind; };
  const auto dup = [&](std::vector<TrackId> tracks, const Names& leftOut) {
    const Snapshot before = d.store.current();
    ops::TrackCopies made;
    d.edit(ops::duplicateTracks(d.p(), d.store.ids(), tracks, &made));
    CHECK(made.leftOut == leftOut);
    CHECK((from(rec) == AudioFromKind::Resampling && from(aside) == AudioFromKind::Resampling));
    checkSound(d.p());
    std::vector<AudioFromKind> got;  // of the copies, in the order of `tracks`
    for (const TrackId t : tracks)
      for (const auto& [was, copy] : made.tracks)
        if (was == t) got.push_back(from(copy));
    REQUIRE(d.store.undo());
    CHECK(d.store.current() == before);
    return got;
  };
  const Names one{"Resampling (another track monitors it)"};
  using Kinds = std::vector<AudioFromKind>;
  // Rec's copy would be heard with Rec; the one beside it is no reason to lose anything.
  CHECK(dup({rec, aside}, one) == Kinds{AudioFromKind::None, AudioFromKind::Resampling});
  CHECK(dup({aside}, {}) == Kinds{AudioFromKind::Resampling});
  // Along with a frozen track, onto whose copy a cable goes: taken one by one those steps are refused for another reason.
  d.cmd(SetTrackFrozen{d.loop, true});
  CHECK(dup({d.loop, rec}, one) == Kinds{AudioFromKind::None, AudioFromKind::None});
}

TEST_CASE("track copy (BR25.B): automation of a tuning and a groove is there once: a copy follows it, a cut track takes it along and brings it back") {
  Doc d;
  REQUIRE_FALSE(d.p().tunings->empty());
  const ParamRef pitch = ParamRef::tuning(ParamKind::TuningReference, d.p().tunings->front()->id);
  const GrooveId swing = d.store.ids().groove();
  d.cmd(AddGroove{GrooveSlot{swing, "Swing", Colour{0x22AA44}, true, {}}});
  const ParamRef feel = ParamRef::groove(ParamKind::GrooveSwing, swing, GrooveLayer::Bar);
  d.lane(d.bass, pitch, 440.0f, 432.0f);
  d.lane(d.bass, feel);
  const auto lanes = [&](ParamRef r) {
    size_t n = 0;
    forEachTrack(d.p(), [&](const Track& t, const Track*) {
      for (const LanePtr& l : t.lanes)
        if (l->param == r) ++n;
    });
    return n;
  };
  d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.bass}));
  CHECK(lanes(pitch) == 1);
  CHECK(d.laneOf(d.bass, pitch) != nullptr);
  REQUIRE(d.store.undo());
  ops::TrackSet set = d.cut({d.bass});
  CHECK(lanes(pitch) == 0);
  CHECK(lanes(feel) == 0);
  const TrackId back = d.paste(set).tracks.at(0);
  REQUIRE(d.laneOf(back, pitch) != nullptr);
  CHECK(d.laneOf(back, pitch)->points.at(1).value == 432.0f);
  CHECK(d.laneOf(back, feel) != nullptr);
  d.paste(set);
  CHECK(lanes(pitch) == 1);
  CHECK(lanes(feel) == 1);
  checkSound(d.p());
}

TEST_CASE("track copy (BR25.B): cut and paste of a return and of a group: what the other tracks send, play and name comes back, once") {
  Doc d;
  d.cmd(SetSendPreFader{d.bass, d.echo, true});
  const DeviceId tap = d.edit(ops::addDevice(d.p(), d.store.ids(), d.loop, std::string(kBusSendDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  d.cmd(SetDeviceSetting{tap, std::string(kBusSetting), static_cast<double>(d.echo.value)});
  const auto bus = [&] { return busOf(*findDevice(d.p(), tap).device); };
  REQUIRE(bus() == d.echo);
  // A copy of a return is empty: the original has what is sent to it.
  const TrackId twin = d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.echo})).tracks.at(0);
  CHECK(d.sendOf(d.bass, twin) == nullptr);
  CHECK(bus() == d.echo);
  REQUIRE(d.store.undo());

  ops::TrackSet set = d.cut({d.echo});
  CHECK(d.t(d.bass).mixer.sends.empty());
  const auto whole = [&](TrackId ret) {
    const Send* s = d.sendOf(d.bass, ret);
    REQUIRE(s != nullptr);
    CHECK(s->levelDb == -6.0f);
    CHECK(s->preFader);
    CHECK(d.t(d.bass).mixer.sends.size() == 1);
    CHECK(d.laneOf(d.bass, ParamRef::track(ParamKind::TrackSend, d.bass, ret)) != nullptr);
    CHECK(bus() == ret);
  };
  const TrackId back = d.paste(set).tracks.at(0);
  whole(back);
  checkSound(d.p());
  // Pasted a second time: a copy, not a second effect on everything.
  const TrackId more = d.paste(set).tracks.at(0);
  CHECK(d.sendOf(d.bass, more) == nullptr);
  whole(back);
  // Taken back and pasted again: that one has them.
  REQUIRE(d.store.undo());
  REQUIRE(d.store.undo());
  whole(d.paste(set).tracks.at(0));

  // A track elsewhere that plays into a group.
  const TrackId kick = d.track(TrackKind::Audio, "Kick");
  const TrackId drums = d.edit(ops::groupTracks(d.p(), d.store.ids(), std::vector{kick}, "Drums")).tracks.at(0);
  d.cmd(SetTrackOutput{d.loop, Output{OutputKind::Track, drums}});
  ops::TrackSet group = d.cut({drums});
  CHECK(d.t(d.loop).mixer.output.kind == OutputKind::Default);
  const TrackId again = d.paste(group).tracks.at(0);
  CHECK(d.t(d.loop).mixer.output == Output{OutputKind::Track, again});
  // One given another output since keeps that.
  group = d.cut({again});
  d.cmd(SetTrackOutput{d.loop, Output{OutputKind::None, {}}});
  d.paste(group);
  CHECK(d.t(d.loop).mixer.output.kind == OutputKind::None);
  checkSound(d.p());
}

TEST_CASE("track copy (BR25.B): MIDI mappings stay with an original that is there; those that went with a cut come back with the first paste") {
  Doc d;
  const std::string value(kValueParam);
  const auto map = [&](ParamRef r, uint8_t cc, std::string param = {}) {
    ControlMapping m = controlMappingFor(r, param, "Ctl", 2, ControlSourceKind::Cc, cc);
    m.max = 0.75;
    d.cmd(SetControlMapping{m});
  };
  map(ParamRef::track(ParamKind::TrackVolume, d.bass), 20);
  map(ParamRef::device(d.a, value), 21, value);
  map(ParamRef::wireAmount(d.out), 22);  // into another track
  map(ParamRef::track(ParamKind::TrackSend, d.bass, d.echo), 23);
  map(ParamRef::track(ParamKind::TrackSend, d.loop, d.echo), 24);  // at -inf: nothing stored but the mapping
  map(ParamRef::track(ParamKind::TrackPan, d.loop), 25);
  const ControlMappingList all = controlMappingsOf(d.p());
  REQUIRE(all.size() == 6);
  const auto onto = [&](ParamRef r) {  // the controller that turns it (0: none)
    const ControlMapping* m = findControlMapping(d.p(), r);
    return m != nullptr && m->max == 0.75 && m->port == "Ctl" ? static_cast<int>(m->number) : 0;
  };
  d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.bass}));
  CHECK(controlMappingsOf(d.p()) == all);
  REQUIRE(d.store.undo());

  ops::TrackSet set = d.cut({d.bass});
  CHECK(controlMappingsOf(d.p()).size() == 2);
  const ops::Edit e = d.paste(set);
  const TrackId bass = e.tracks.at(0);
  const std::vector<Wire> out = d.between(copyOf(e, d.a), d.b);
  REQUIRE(out.size() == 1);
  CHECK(controlMappingsOf(d.p()).size() == 6);
  CHECK(onto(ParamRef::track(ParamKind::TrackVolume, bass)) == 20);
  CHECK(onto(ParamRef::device(copyOf(e, d.a), value)) == 21);
  CHECK(onto(ParamRef::wireAmount(out[0].id)) == 22);
  CHECK(onto(ParamRef::track(ParamKind::TrackSend, bass, d.echo)) == 23);
  const ControlMappingList back = controlMappingsOf(d.p());
  d.paste(set);
  CHECK(controlMappingsOf(d.p()) == back);
  checkSound(d.p());

  // A return: the knobs of the sends to it.
  ops::TrackSet ret = d.cut({d.echo});
  CHECK(controlMappingsOf(d.p()).size() == 4);
  const TrackId echo = d.paste(ret).tracks.at(0);
  CHECK(controlMappingsOf(d.p()).size() == 6);
  CHECK(onto(ParamRef::track(ParamKind::TrackSend, bass, echo)) == 23);
  CHECK(onto(ParamRef::track(ParamKind::TrackSend, d.loop, echo)) == 24);
}

TEST_CASE("track copy (BR25.B): the MTS-ESP source that was cut is it again; a copy of it is not") {
  Doc d;
  d.cmd(SetMtsEspSource{d.bass});
  d.edit(ops::duplicateTracks(d.p(), d.store.ids(), std::vector{d.bass}));
  CHECK(d.p().mtsEspSource == d.bass);
  ops::TrackSet set = d.cut({d.bass});
  CHECK_FALSE(d.p().mtsEspSource.valid());
  const TrackId back = d.paste(set).tracks.at(0);
  CHECK(d.p().mtsEspSource == back);
  d.paste(set);
  CHECK(d.p().mtsEspSource == back);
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

TEST_CASE("track copy (BR25.B): copy and paste, cut and paste: the track with its cables from and into other tracks") {
  Doc d;
  const pq::Result<ops::TrackSet> set = ops::copyTracks(d.p(), std::vector{d.bass});
  REQUIRE(set.ok());
  CHECK(set->wires.size() >= 3);
  // Pasted while the original is there: as Duplicate, but after the track that is selected.
  const ops::Edit twice = d.edit(ops::pasteTracks(d.p(), d.store.ids(), *set, std::vector{d.loop}));
  CHECK(d.names() == Names{"Bass", "Loop", "Bass 2", "Echo"});
  CHECK(d.between(copyOf(twice, d.a), d.b).size() == 1);
  CHECK(d.between(d.a, d.b).size() == 1);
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
