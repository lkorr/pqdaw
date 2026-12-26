// RT.1 (docs/plans/RT.md; pq/document/audio_in.h): an audio track's Audio In — one wire end (Wire::recordInput), its
// source as a value (AudioFrom: None / Ext / Output / Resampling), the one-step replace (ops::setAudioFrom, ops::connect
// onto it), the loop and kind refusals (and the menus' filter AudioInSources), save / load (schema 23), and (RT.2) how
// the lowering wires the cable.
#include <doctest/doctest.h>

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "pq/document/audio_in.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/lower.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/racks.h"
#include "pq/document/scan_count.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "../support/blocks.h"
#include "../project_text.h"

using namespace pq::doc;
using pq::Result;

namespace {

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// Src (audio: tanh on its path), Rec (audio, the recorder), Keys (MIDI: its instrument), Bus (a group), Verb (a return).
struct Doc {
  DocumentStore store;
  TrackId src, rec, keys, bus, verb;
  DeviceId tanh;
  Doc() {
    store.setDeviceLibrary(&library());
    src = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "Src")).tracks.at(0);
    rec = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "Rec")).tracks.at(0);
    keys = edit(ops::createTrack(doc(), store.ids(), TrackKind::Midi, {}, "Keys")).tracks.at(0);
    bus = edit(ops::createTrack(doc(), store.ids(), TrackKind::Group, {}, "Bus")).tracks.at(0);
    verb = edit(ops::createTrack(doc(), store.ids(), TrackKind::Return, {}, "Verb")).tracks.at(0);
    tanh = test_blocks::appendAfter(store, src, "atom:tanh");
  }
  const Project& doc() const { return *store.current(); }
  TrackId master() const { return doc().master->id; }
  ops::Edit edit(const Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const size_t before = store.history().cursor();
    REQUIRE(store.dispatch(e->command).ok());
    CHECK(store.history().cursor() == before + (e->empty() ? 0u : 1u));  // one undo step
    return *e;
  }
  void set(const AudioFrom& f, TrackId t = {}) { edit(ops::setAudioFrom(doc(), store.ids(), t.valid() ? t : rec, f, &library())); }
  std::string refused(const AudioFrom& f, TrackId t = {}) {
    const auto e = ops::setAudioFrom(doc(), store.ids(), t.valid() ? t : rec, f, &library());
    return e.ok() ? std::string() : e.error().message;
  }
  size_t audioInWires() const {
    size_t n = 0;
    for (const Wire& w : wiresOf(doc())) n += w.toRecordInput() ? 1u : 0u;
    return n;
  }
  LoweredProject lowered() const {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.slotOf = [](TrackId) { return 0u; };
    auto r = lower(doc(), lo);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }
};

Wire device(DeviceId d, std::string port = {}) {
  Wire w;
  w.from = d;
  w.port = std::move(port);
  return w;
}
Wire source(TrackId t, std::string port = {}) {
  Wire w;
  w.noteSource = t;
  w.port = std::move(port);
  return w;
}
Wire mixerOut(TrackId t) {
  Wire w;
  w.mixerOut = t;
  return w;
}
Wire onto(Wire start, TrackId t) {
  start.recordInput = t;
  return start;
}

AudioFrom reloaded(const Project& p, TrackId t) {
  auto text = serializeProject(p);
  REQUIRE(text.ok());
  auto back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == p);
  return audioFromOf(*back->project, t);
}

}  // namespace

TEST_CASE("RT.1 AudioFrom: every kind is set in one step, read back by audioFromOf and survives save / load") {
  Doc d;
  CHECK(audioFromOf(d.doc(), d.rec) == AudioFrom::none());
  // A rack on Src: its first chain (a group) and that chain's mixer (a group of role Mixer).
  const DeviceId rackChain = [&] {
    d.edit(ops::addRack(d.doc(), d.store.ids(), d.src, false));
    const std::vector<RackInfo> racks = findRacks(d.doc(), *findTrackPtr(d.doc(), d.src));
    REQUIRE(racks.size() == 1);
    REQUIRE_FALSE(racks[0].chains.empty());
    return racks[0].chains[0].id;
  }();
  DeviceId chainMixer;
  for (const DevicePtr& x : findTrackPtr(d.doc(), d.src)->devices)
    if (x->group == rackChain && rackRole(*x) == RackRole::Mixer) chainMixer = x->id;
  REQUIRE(chainMixer.valid());

  const std::vector<AudioFrom> kinds = {
      AudioFrom::extIn(AudioInput{0, 2}),         AudioFrom::extIn(AudioInput{3, 1}),
      AudioFrom::output(device(d.tanh)),          AudioFrom::output(source(d.src)),
      AudioFrom::output(mixerOut(d.src)),         AudioFrom::output(device(rackChain)),
      AudioFrom::output(device(chainMixer)),      AudioFrom::output(mixerOut(d.bus)),
      AudioFrom::resampling(),                    AudioFrom::none(),
  };
  for (const AudioFrom& f : kinds) {
    CAPTURE(static_cast<int>(f.kind));
    d.set(f);
    CHECK(audioFromOf(d.doc(), d.rec) == f);
    CHECK(d.audioInWires() == (f.kind == AudioFromKind::Output || f.kind == AudioFromKind::Resampling ? 1u : 0u));
    CHECK(findTrackPtr(d.doc(), d.rec)->mixer.audioIn == (f.kind == AudioFromKind::Ext ? f.ext : AudioInput{}));
    CHECK(reloaded(d.doc(), d.rec) == f);
  }
  // The file's words: "audioIn" onto the Audio In, "mixerOut" from a mixer's output (the master's: Resampling).
  d.set(AudioFrom::resampling());
  const auto text = pq::test::spaced(serializeProject(d.doc()));
  REQUIRE(text.ok());
  CHECK(text->find("\"audioIn\": " + std::to_string(d.rec.value)) != std::string::npos);
  CHECK(text->find("\"mixerOut\": " + std::to_string(d.master().value)) != std::string::npos);
  CHECK(text->rfind("{\n  \"schemaVersion\": 23,", 0) == 0);
  // An Output from the master's mixer IS Resampling.
  CHECK(audioFromOf(d.doc(), d.rec) == AudioFrom::resampling());
  CHECK(ops::setAudioFrom(d.doc(), d.store.ids(), d.rec, AudioFrom::output(mixerOut(d.master())))->empty());
}

TEST_CASE("RT.1 one source: setAudioFrom and a second cable drawn by ops::connect replace the old source in one undo "
          "step") {
  Doc d;
  d.set(AudioFrom::extIn(AudioInput{0, 2}));
  // Ext. In → a cable: the channels cleared and the wire added, one step; undo brings Ext. In back.
  d.set(AudioFrom::output(device(d.tanh)));
  CHECK(findTrackPtr(d.doc(), d.rec)->mixer.audioIn.none());
  REQUIRE(d.audioInWires() == 1);
  const WireId first = audioInWireOf(d.doc(), d.rec)->id;
  REQUIRE(d.store.undo());
  CHECK(audioFromOf(d.doc(), d.rec) == AudioFrom::extIn(AudioInput{0, 2}));
  CHECK(d.audioInWires() == 0);
  REQUIRE(d.store.redo());
  // Drawing a cable onto the Audio In (the circuit's gesture): it replaces, one step, and reads back as the pick would.
  const ops::Edit drawn = d.edit(ops::connect(d.doc(), d.store.ids(), onto(mixerOut(d.src), d.rec)));
  REQUIRE(d.audioInWires() == 1);
  CHECK(findWire(d.doc(), first) == nullptr);
  REQUIRE(drawn.wires.size() == 1);
  CHECK(audioInWireOf(d.doc(), d.rec)->id == drawn.wires[0]);
  CHECK(audioFromOf(d.doc(), d.rec) == AudioFrom::output(mixerOut(d.src)));
  REQUIRE(d.store.undo());
  CHECK(audioFromOf(d.doc(), d.rec) == AudioFrom::output(device(d.tanh)));
  REQUIRE(d.store.redo());
  // Picking what is already the source: an empty edit. Ext. In replaces the cable; None clears it.
  CHECK(ops::setAudioFrom(d.doc(), d.store.ids(), d.rec, AudioFrom::output(mixerOut(d.src)))->empty());
  d.set(AudioFrom::extIn(AudioInput{1, 1}));
  CHECK(d.audioInWires() == 0);
  d.set(AudioFrom::output(source(d.src)));
  d.set(AudioFrom::none());
  CHECK(d.audioInWires() == 0);
  CHECK(audioFromOf(d.doc(), d.rec) == AudioFrom::none());
  // The raw commands keep the rule: Ext. In while a cable feeds the Audio In, a second cable onto it.
  d.set(AudioFrom::output(device(d.tanh)));
  CHECK_FALSE(d.store.dispatch(SetTrackAudioInput{d.rec, AudioInput{0, 2}}).ok());
  Wire second = onto(source(d.src), d.rec);
  second.id = d.store.ids().wire();
  CHECK_FALSE(d.store.dispatch(AddWire{second}).ok());
  // Only an audio track has an Audio In.
  CHECK(d.refused(AudioFrom::output(device(d.tanh)), d.keys) == kAudioInTrack);
  CHECK(audioFromOf(d.doc(), d.keys) == AudioFrom::none());
  // Deleting the source's track or the recorder takes the cable with it.
  d.edit(ops::deleteTracks(d.doc(), std::vector<TrackId>{d.src}));
  CHECK(d.audioInWires() == 0);
}

TEST_CASE("RT.1 refusals: itself, a loop through outputs / sends / cables / Audio Ins / its group, and starts that are "
          "not audio; the menus' filter agrees; later edits cannot close a loop either") {
  Doc d;
  // Itself: a block, its own source, its own mixer.
  const DeviceId own = test_blocks::appendAfter(d.store, d.rec, "atom:tanh");
  CHECK(d.refused(AudioFrom::output(device(own))) == kAudioInSelf);
  CHECK(d.refused(AudioFrom::output(source(d.rec))) == kAudioInSelf);
  CHECK(d.refused(AudioFrom::output(mixerOut(d.rec))) == kAudioInSelf);
  // Not audio: a MIDI track's notes and note outputs, a value block (a control), a bool output.
  CHECK(d.refused(AudioFrom::output(source(d.keys))) == kAudioInNotAudio);
  CHECK(d.refused(AudioFrom::output(source(d.keys, "hz"))) == kAudioInNotAudio);
  const DeviceId val = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.src, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  CHECK(d.refused(AudioFrom::output(device(val, std::string(kValueOutput)))) == kAudioInNotAudio);
  const DeviceId gt = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.src, "atom:gt", DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  CHECK(d.refused(AudioFrom::output(device(gt))) == kAudioInNotAudio);
  CHECK(ops::connect(d.doc(), d.store.ids(), onto(source(d.keys), d.rec)).error().message == kAudioInNotAudio);
  // A MIDI track's instrument output is audio (Live's Pre FX of a MIDI track).
  const DeviceId inst = findTrackPtr(d.doc(), d.keys)->devices.front()->id;
  CHECK(d.refused(AudioFrom::output(device(inst))).empty());

  // Rec → Bus (its output) → master: Bus and the master are fed by Rec; Resampling is not (the master without Rec).
  REQUIRE(d.store.dispatch(SetTrackOutput{d.rec, Output{OutputKind::Track, d.bus}}).ok());
  const DeviceId busFx = test_blocks::appendAfter(d.store, d.bus, "atom:tanh");
  CHECK(d.refused(AudioFrom::output(device(busFx))) == kAudioInLoop);
  CHECK(d.refused(AudioFrom::output(mixerOut(d.bus))) == kAudioInLoop);
  CHECK(d.refused(AudioFrom::output(source(d.master()))) == kAudioInLoop);
  CHECK(d.refused(AudioFrom::resampling()).empty());
  {
    const AudioInSources menu(d.doc(), d.rec, &library());
    CHECK_FALSE(menu.offersTrack(d.rec));
    CHECK_FALSE(menu.offersTrack(d.bus));
    CHECK_FALSE(menu.offersTrack(d.master()));
    CHECK(menu.offersTrack(d.src));
    CHECK(menu.offersTrack(d.keys));
    CHECK(menu.offersTrack(d.verb));
    CHECK(menu.offersResampling());
    CHECK(menu.allows(AudioFrom::output(device(d.tanh))));
    CHECK(menu.refusal(AudioFrom::output(device(busFx))) == kAudioInLoop);
  }
  // A stored send Rec → Verb: Verb is fed, and Resampling now loops (Verb reaches the master besides Rec's own route).
  REQUIRE(d.store.dispatch(SetSendLevel{d.rec, d.verb, -6.0f}).ok());
  CHECK(d.refused(AudioFrom::output(mixerOut(d.verb))) == kAudioInLoop);
  CHECK(d.refused(AudioFrom::resampling()) == kAudioInLoop);
  REQUIRE(d.store.dispatch(SetSendLevel{d.rec, d.verb, kMinVolumeDb}).ok());
  CHECK(d.refused(AudioFrom::output(mixerOut(d.verb))).empty());
  CHECK(d.refused(AudioFrom::resampling()).empty());
  // A cable from Rec into Src's block: Src is fed.
  Wire mod;
  mod.from = own;
  mod.to = d.tanh;
  mod.param = kMainPort;
  const WireId cable = d.edit(ops::connect(d.doc(), d.store.ids(), mod)).wires.at(0);
  CHECK(d.refused(AudioFrom::output(device(d.tanh))) == kAudioInLoop);
  d.edit(ops::deleteWires(d.doc(), std::vector<WireId>{cable}));
  CHECK(d.refused(AudioFrom::output(device(d.tanh))).empty());
  // An Audio In is a feed too: Rec records Src, so Src cannot record Rec.
  d.set(AudioFrom::output(device(d.tanh)));
  CHECK(d.refused(AudioFrom::output(mixerOut(d.rec)), d.src) == kAudioInLoop);

  // Later edits that would close the loop are refused by the final pass (Rec records Verb's mixer).
  d.set(AudioFrom::output(mixerOut(d.verb)));
  auto send = d.store.dispatch(SetSendLevel{d.rec, d.verb, -12.0f});
  REQUIRE_FALSE(send.ok());
  CHECK(send.error().message.find(kAudioInLoop) != std::string::npos);
  CHECK(d.refused(AudioFrom::output(device(busFx))) == kAudioInLoop);  // (still fed through its output)
  CHECK(audioFromOf(d.doc(), d.rec) == AudioFrom::output(mixerOut(d.verb)));
}

TEST_CASE("RT.1 cables drawn from a device's audio output, a track's mixer out, a rack chain and the master read back "
          "through audioFromOf") {
  Doc d;
  d.edit(ops::addRack(d.doc(), d.store.ids(), d.src, false));
  const DeviceId chain = findRacks(d.doc(), *findTrackPtr(d.doc(), d.src)).at(0).chains.at(0).id;
  struct Case {
    Wire start;
    AudioFrom want;
  };
  const std::vector<Case> cases = {
      {device(d.tanh), AudioFrom::output(device(d.tanh))},
      {mixerOut(d.src), AudioFrom::output(mixerOut(d.src))},
      {device(chain), AudioFrom::output(device(chain))},
      {mixerOut(d.master()), AudioFrom::resampling()},
  };
  for (const Case& c : cases) {
    d.edit(ops::connect(d.doc(), d.store.ids(), onto(c.start, d.rec)));
    CHECK(audioFromOf(d.doc(), d.rec) == c.want);
    CHECK(d.audioInWires() == 1);
  }
}

TEST_CASE("RT.1 the loader checks the Audio In rules; a mixer's output goes only onto an Audio In") {
  Doc d;
  d.set(AudioFrom::output(mixerOut(d.src)));
  const auto text = pq::test::spaced(serializeProject(d.doc()));
  REQUIRE(text.ok());
  // Ext. In beside the cable: two sources.
  std::string two = *text;
  const std::string rec = "\"name\": \"Rec\"";
  REQUIRE(two.find(rec) != std::string::npos);
  const size_t mx = two.find("\"volumeDb\"", two.find(rec));
  REQUIRE(mx != std::string::npos);
  two.insert(mx, "\"audioIn\": {\"first\": 0, \"channels\": 2}, ");
  auto bad = parseProject(two);
  REQUIRE_FALSE(bad.ok());
  CHECK(bad.error().message.find(kAudioInOneSource) != std::string::npos);
  // A cable from a mixer's output into a block: refused by the command and the file alike.
  Wire w;
  w.mixerOut = d.src;
  w.to = d.tanh;
  CHECK_FALSE(ops::connect(d.doc(), d.store.ids(), w).ok());
  w.id = d.store.ids().wire();
  CHECK_FALSE(d.store.dispatch(AddWire{w}).ok());
}

TEST_CASE("RT.2 the lowering: an Audio In cable is an audio route into the recording track's monitor mix and its `rec` "
          "capture bus; a mixer out reads `post`; Resampling reads the master's shadow without the recording track") {
  Doc d;
  auto graphIndex = [](const LoweredProject& lp, TrackId t) {
    for (uint32_t i = 0; i < lp.ownTracks; ++i)
      if (lp.trackIds[i] == t) return i;
    FAIL("track not lowered");
    return 0u;
  };
  auto wireInto = [](const LoweredProject& lp, uint32_t to, const std::string& port) -> const pq::graph::ProjectWire* {
    for (const pq::graph::ProjectWire& w : lp.graph.wires)
      if (w.to.track == to && w.to.port == port) return &w;
    return nullptr;
  };
  auto stateOf = [](const std::vector<WireState>& states, WireId w) {
    for (const WireState& s : states)
      if (s.id == w) return s.status;
    return WireStatus::Invalid;
  };
  const LoweredProject before = d.lowered();
  CHECK(before.audioInTaps.empty());
  CHECK(before.ownTracks == before.graph.tracks.size());
  // A block's output: Src exports it as m<wire>, Rec reads it (an audio route: compensated, no merge) through the gate.
  d.set(AudioFrom::output(device(d.tanh)));
  const Wire* w = audioInWireOf(d.doc(), d.rec);
  REQUIRE(w != nullptr);
  const std::string m = "m" + std::to_string(w->id.value);
  // BR22.M: under Monitor Auto / Off the cable is only recorded (this case expected a closed gate in the patch then).
  {
    const LoweredProject quiet = d.lowered();
    const std::string text = patchText(*quiet.patches[graphIndex(quiet, d.rec)]);
    CHECK(text.find("export rec = " + m) != std::string::npos);
    CHECK(text.find("monitor") == std::string::npos);
  }
  REQUIRE(d.store.dispatch(SetTrackMonitor{d.rec, MonitorMode::In}).ok());
  const LoweredProject lp = d.lowered();
  const uint32_t src = graphIndex(lp, d.src), rec = graphIndex(lp, d.rec);
  const std::string recText = patchText(*lp.patches[rec]);
  CHECK(recText.find("in " + m) != std::string::npos);
  CHECK(recText.find("export rec = " + m) != std::string::npos);
  CHECK(recText.find("monitor") != std::string::npos);
  CHECK(patchText(*lp.patches[src]).find("export " + m) != std::string::npos);
  const pq::graph::ProjectWire* route = wireInto(lp, rec, m);
  REQUIRE(route != nullptr);
  CHECK(route->from.track == src);
  CHECK(route->kind == pq::graph::WireKind::Audio);
  REQUIRE(lp.audioInTaps.size() == 1);
  CHECK(lp.audioInTaps[0].id == d.rec);
  CHECK(lp.audioInTaps[0].track == rec);
  CHECK(lp.audioInTaps[0].source == src);
  bool tapped = false;
  for (const pq::graph::ProjectPort& t : lp.graph.taps) tapped = tapped || (t.track == rec && t.port == "rec");
  CHECK(tapped);
  CHECK(lp.audioInputs.empty());  // (no Ext. In)
  CHECK(stateOf(lp.wires, w->id) == WireStatus::Lowered);
  CHECK(stateOf(wireStates(d.doc(), library()), w->id) == WireStatus::Lowered);
  bool gate = false;
  for (const LoweredParam& q : lowerParams(d.doc(), false, library()))
    gate = gate || q.key == std::to_string(d.rec.value) + ":monitor";
  CHECK(gate);
  // The track's own signal (its source: Pre FX): Src's sourceX, every channel.
  d.set(AudioFrom::output(source(d.src)));
  CHECK(wireInto(d.lowered(), rec, "m" + std::to_string(audioInWireOf(d.doc(), d.rec)->id.value)) != nullptr);
  // A mixer's output (Post Mixer): the track's `post` export.
  d.set(AudioFrom::output(mixerOut(d.src)));
  {
    const LoweredProject mx = d.lowered();
    const pq::graph::ProjectWire* x = wireInto(mx, rec, "m" + std::to_string(audioInWireOf(d.doc(), d.rec)->id.value));
    REQUIRE(x != nullptr);
    CHECK(x->from.track == src);
    CHECK(x->from.port == "post");
    CHECK(mx.ownTracks == mx.graph.tracks.size());
  }
  // Resampling: the master again (a shadow, the same patch and params) reading everything but Rec; Rec reads its out.
  d.set(AudioFrom::resampling());
  {
    const LoweredProject rs = d.lowered();
    const uint32_t master = graphIndex(rs, d.master());
    REQUIRE(rs.graph.tracks.size() == rs.ownTracks + 1);
    const uint32_t shadow = rs.ownTracks;
    CHECK(rs.trackIds[shadow] == d.master());
    CHECK(rs.patches[shadow] == rs.patches[master]);
    CHECK(rs.graph.tracks[shadow].id >= kShadowTrackBase);
    CHECK(rs.graph.tracks[shadow].shadow);  // AQ.8: it writes no displays, the master does
    for (uint32_t t = 0; t < rs.ownTracks; ++t) CHECK_FALSE(rs.graph.tracks[t].shadow);
    const pq::graph::ProjectWire* x = wireInto(rs, rec, "m" + std::to_string(audioInWireOf(d.doc(), d.rec)->id.value));
    REQUIRE(x != nullptr);
    CHECK(x->from.track == shadow);
    CHECK(x->from.port == "out");
    size_t into = 0, intoMaster = 0;
    for (const pq::graph::ProjectWire& g : rs.graph.wires) {
      if (g.to.track == master) ++intoMaster;
      if (g.to.track != shadow) continue;
      ++into;
      CHECK(g.from.track != rec);
    }
    CHECK(into + 1 == intoMaster);  // everything the master reads but Rec
    size_t params = 0, shadowParams = 0;
    for (const LoweredParam& q : rs.params) {
      params += q.track == master ? 1u : 0u;
      shadowParams += q.track == shadow ? 1u : 0u;
    }
    CHECK(params == shadowParams);
  }
  // None again: the same patches as before the first cable.
  d.set(AudioFrom::none());
  const LoweredProject after = d.lowered();
  REQUIRE(after.patches.size() == before.patches.size());
  for (size_t i = 0; i < before.patches.size(); ++i) CHECK(patchText(*before.patches[i]) == patchText(*after.patches[i]));
}

TEST_CASE("BR22.M Resampling on two tracks: both monitoring In is a loop and refused, whichever edit closes it; a file "
          "that has it still loads") {
  Doc d;
  const TrackId two = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "Rec 2")).tracks.at(0);
  d.set(AudioFrom::resampling());
  d.edit(ops::setAudioFrom(d.doc(), d.store.ids(), two, AudioFrom::resampling()));
  // Unmonitored, neither track plays what it records: no path from the cable to its output.
  for (const TrackId t : {d.rec, two}) {
    const LoweredProject lp = d.lowered();
    for (uint32_t i = 0; i < lp.ownTracks; ++i)
      if (lp.trackIds[i] == t) {
        CHECK(patchText(*lp.patches[i]).find("export rec") != std::string::npos);
        CHECK(patchText(*lp.patches[i]).find("monitor") == std::string::npos);
      }
  }
  const auto key = conditionalSendsKey(d.doc());
  REQUIRE(d.store.dispatch(SetTrackMonitor{d.rec, MonitorMode::In}).ok());
  CHECK(conditionalSendsKey(d.doc()) != key);  // (the link compiles)
  const auto r = d.store.dispatch(SetTrackMonitor{two, MonitorMode::In});
  REQUIRE_FALSE(r.ok());
  CHECK(r.error().message.find(kAudioInLoop) != std::string::npos);
  // The other way round: In first, Resampling second.
  d.edit(ops::setAudioFrom(d.doc(), d.store.ids(), two, AudioFrom::none()));
  REQUIRE(d.store.dispatch(SetTrackMonitor{two, MonitorMode::In}).ok());
  auto from = ops::setAudioFrom(d.doc(), d.store.ids(), two, AudioFrom::resampling());
  CHECK_FALSE((from.ok() && d.store.dispatch(from->command).ok()));
  // An old file with both.
  REQUIRE(d.store.dispatch(SetTrackMonitor{two, MonitorMode::Off}).ok());
  d.edit(ops::setAudioFrom(d.doc(), d.store.ids(), two, AudioFrom::resampling()));
  Project both = d.doc();
  auto text = pq::test::spaced(serializeProject(both));
  REQUIRE(text.ok());
  const size_t at = text->find("\"monitor\"", text->find("\"name\": \"Rec 2\""));
  REQUIRE(at != std::string::npos);
  const size_t q = text->find('"', text->find(':', at)), e = text->find('"', q + 1);
  text->replace(q, e - q + 1, "\"in\"");
  const auto loaded = parseProject(*text);
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  DocumentStore old{loaded->project};
  REQUIRE(findTrackPtr(*old.current(), two)->mixer.monitor == MonitorMode::In);
  CHECK(old.dispatch(RenameTrack{two, "still editable"}).ok());
  CHECK(old.dispatch(SetTrackMonitor{two, MonitorMode::Off}).ok());
}

// BR22.Q (Q?-BR22.M-a, options c + b): the second master costs nothing until a take is near, arming leaves what is heard
// as it is, and what sounds outside the images is the shadow's own.
TEST_CASE("BR22.Q Resampling: a shadow only while its track is armed (captured apart from it) or monitors In") {
  Doc d;
  d.set(AudioFrom::resampling());
  auto lowered = [&](const LoweredProject* prev = nullptr, bool recording = true) {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.slotOf = [](TrackId) { return 0u; };
    lo.recording = recording;
    auto r = lower(d.doc(), lo, prev);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  };
  const LoweredProject idle = lowered();
  CHECK(idle.graph.tracks.size() == idle.ownTracks);
  CHECK(idle.audioInTaps.empty());
  CHECK(resampleShadows(d.doc()).empty());
  for (const pq::graph::ProjectPort& t : idle.graph.taps) CHECK(t.port != "rec");

  const auto key = conditionalSendsKey(d.doc());
  d.edit(ops::armTrack(d.doc(), d.rec, true));
  CHECK(conditionalSendsKey(d.doc()) != key);  // (the link compiles)
  REQUIRE(resampleShadows(d.doc()).size() == 1);
  CHECK(resampleShadows(d.doc())[0].by == d.rec);
  CHECK(resampleShadows(d.doc())[0].route == std::vector<TrackId>{d.master()});
  const LoweredProject armed = lowered(&idle);
  // Every track that is heard: the same patch object, and the same wires between them (no unit compiles, no latency moves).
  REQUIRE(armed.ownTracks == idle.ownTracks);
  for (uint32_t i = 0; i < idle.ownTracks; ++i) CHECK(armed.patches[i] == idle.patches[i]);
  size_t own = 0;
  for (const pq::graph::ProjectWire& w : armed.graph.wires) {
    own += w.to.track < armed.ownTracks ? 1u : 0u;
    if (w.to.track < armed.ownTracks) CHECK(w.from.track < armed.ownTracks);
  }
  CHECK(own == idle.graph.wires.size());
  REQUIRE(armed.graph.tracks.size() == armed.ownTracks + 2);  // the master again, the capture
  const uint32_t shadow = armed.ownTracks, take = shadow + 1;
  CHECK(armed.trackIds[shadow] == d.master());
  CHECK(armed.trackIds[take] == d.rec);
  CHECK(armed.graph.tracks[take].shadow);
  CHECK(armed.graph.tracks[take].id != armed.graph.tracks[shadow].id);
  REQUIRE(armed.audioInTaps.size() == 1);
  CHECK(armed.audioInTaps[0].id == d.rec);
  CHECK(armed.audioInTaps[0].track == take);
  CHECK(armed.audioInTaps[0].source == shadow);
  size_t taps = 0;
  for (const pq::graph::ProjectPort& t : armed.graph.taps)
    if (t.port == "rec") {
      ++taps;
      CHECK(t.track == take);
    }
  CHECK(taps == 1);
  const LoweredProject again = lowered(&armed);
  CHECK(again.patches[take] == armed.patches[take]);  // (no recompile of the capture either)

  // An offline render takes no takes: armed, nothing extra; monitored, it is heard and has the shadow.
  CHECK(lowered(nullptr, false).graph.tracks.size() == idle.ownTracks);
  CHECK(resampleShadows(d.doc(), false).empty());
  REQUIRE(d.store.dispatch(SetTrackMonitor{d.rec, MonitorMode::In}).ok());
  const LoweredProject in = lowered(nullptr, false);
  REQUIRE(in.graph.tracks.size() == in.ownTracks + 1);
  REQUIRE(in.audioInTaps.size() == 1);
  CHECK(in.trackIds[in.audioInTaps[0].track] == d.rec);
  CHECK(in.audioInTaps[0].track < in.ownTracks);  // the recording track itself plays it and is what is captured
  // Disarmed, unmonitored: as before.
  REQUIRE(d.store.dispatch(SetTrackMonitor{d.rec, MonitorMode::Off}).ok());
  d.edit(ops::armTrack(d.doc(), d.rec, false));
  CHECK(lowered().graph.tracks.size() == idle.ownTracks);
}

TEST_CASE("BR22.Q Resampling: a plugin and a convolution on the master get slots of their own in the shadow; the master "
          "keeps its patch") {
  Doc d;
  d.set(AudioFrom::resampling());
  PluginRef ref;
  ref.format = "vst3";
  ref.uid = "test";
  ref.name = "Test";
  const auto e = ops::addPluginDevice(d.doc(), d.store.ids(), d.master(), ref, false, kAppend);
  const DeviceId plugin = d.edit(e).devices.at(0);
  IdSource local;
  const DeviceId conv = d.edit(ops::pasteBlocks(d.doc(), d.store.ids(), d.master(), convolutionBlocks(local))).devices.at(0);
  d.edit(ops::insertOnPath(d.doc(), d.store.ids(), conv, 1));

  std::map<std::tuple<uint32_t, std::string, uint32_t>, uint32_t> slots;
  std::vector<uint32_t> asked;  // plugin slots asked for the shadow
  auto lowered = [&](const LoweredProject* prev = nullptr) {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.slotOf = [](TrackId) { return 0u; };
    lo.metaSlotOf = [&](DeviceId dev, std::string_view path, uint32_t index) {
      return slots.try_emplace({dev.value, std::string(path), index}, static_cast<uint32_t>(slots.size()) + 1).first->second;
    };
    lo.pluginSlotOf = [&](DeviceId x) { return x == plugin ? 3u : kNoPluginSlot; };
    lo.pluginLatencyOf = [](DeviceId) { return 64u; };
    lo.shadowPluginSlotOf = [&](DeviceId x, TrackId by) {
      CHECK(by == d.rec);
      asked.push_back(x.value);
      return 7u;
    };
    lo.shadowPluginLatencyOf = [](DeviceId, TrackId) { return 64u; };
    auto r = lower(d.doc(), lo, prev);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  };
  const LoweredProject idle = lowered();
  CHECK(asked.empty());
  d.edit(ops::armTrack(d.doc(), d.rec, true));
  const LoweredProject armed = lowered(&idle);
  CHECK(asked == std::vector<uint32_t>{plugin.value});
  uint32_t master = 0;
  while (armed.trackIds[master] != d.master()) ++master;
  const uint32_t shadow = armed.ownTracks;
  CHECK(armed.patches[master] == idle.patches[master]);
  REQUIRE(armed.patches[shadow] != armed.patches[master]);
  // The same calls (ids: params, state keys and automation meet), each through a callee the library has.
  const pq::graph::Patch &a = armed.patches[master]->patch, &b = armed.patches[shadow]->patch;
  REQUIRE(a.nodeCount() == b.nodeCount());
  size_t renamed = 0;
  std::string text;
  for (pq::graph::NodeIndex n = 0; n < a.nodeCount(); ++n) {
    CHECK(a.node(n).id == b.node(n).id);
    if (a.node(n).kind != pq::graph::NodeKind::Subcircuit) continue;
    if (a.subcircuit(n).patch == b.subcircuit(n).patch) continue;
    ++renamed;
    const pq::graph::Patch* own = armed.userLibrary->find(b.subcircuit(n).patch);
    REQUIRE(own != nullptr);
    text += pq::graph::print(*own);
  }
  CHECK(renamed >= 2);  // the plugin, the convolution
  CHECK(text.find("plugin") != std::string::npos);
  // Every convolution slot of the master is listed once more, on a slot of its own with the same data.
  size_t engines = 0, copies = 0;
  for (const LoweredProject::MetaResource& r : armed.metaResources) {
    if (!r.request.convolve) continue;
    const bool listed = std::any_of(idle.metaResources.begin(), idle.metaResources.end(), [&](const auto& x) { return x.slot == r.slot; });
    engines += listed ? 1u : 0u;
    copies += listed ? 0u : 1u;
    CHECK(std::count_if(armed.metaResources.begin(), armed.metaResources.end(), [&](const auto& x) { return x.slot == r.slot; }) == 1);
  }
  CHECK(engines >= 1);
  CHECK(copies == engines);
  CHECK(lowered(&armed).patches[shadow] == armed.patches[shadow]);  // stable: no recompile per edit
}

TEST_CASE("AudioInCables: one walk of the cables gives every track's Audio In cable and source, as asking for each does") {
  Doc d;
  const TrackId more = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "More")).tracks.at(0);
  const TrackId ext = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "Ext")).tracks.at(0);
  d.set(AudioFrom::output(mixerOut(d.src)));
  d.set(AudioFrom::output(device(d.tanh)), more);
  d.set(AudioFrom::extIn(AudioInput{0, 2}), ext);
  const auto check = [&] {
    const uint64_t from = scans(Scan::AudioInCables);
    const AudioInCables cables(d.doc());
    std::vector<std::pair<const Wire*, AudioFrom>> got;
    forEachTrack(d.doc(), [&](const Track& t, const Track*) { got.emplace_back(cables.of(t.id), audioFromOf(d.doc(), t, cables.of(t.id))); });
    CHECK(scans(Scan::AudioInCables) - from == 1);
    size_t i = 0;
    forEachTrack(d.doc(), [&](const Track& t, const Track*) {
      CAPTURE(t.name);
      CHECK(got[i].first == audioInWireOf(d.doc(), t.id));
      CHECK(got[i].second == audioFromOf(d.doc(), t.id));
      ++i;
    });
    CHECK(cables.all().size() == d.audioInWires());
    CHECK(cables.of(TrackId{}) == nullptr);
  };
  check();
  CHECK(d.audioInWires() == 2);
  d.set(AudioFrom::none());
  check();
  REQUIRE(d.store.undo());
  check();
}
