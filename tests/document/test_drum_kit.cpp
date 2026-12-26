// DR.1 (docs/plans/DR.md "DR.1"; pq/document/drum_kit.h, modules.h "the Drum Sampler"):
//   preset   `module:drum_sampler`: an instrument group holding a rack of 16 pads (chains), each In → Sampler (One-Shot,
//            its Pad Key 36 + k, no In → hz, the trigger and velocity circuit) → single → Mixer; the panel's bindings
//            resolve; every wire lowers; save / load round trip
//   kit      drumKitOf / drumKits: the pads in order with key, role, choke, sample; a plain rack has none
//   roles    setDrumRole (Hat / OpenHat join choke group 1, leaving it clears it; a hand-set group stays), setDrumChoke,
//            setDrumPadKey, namePadFromFile (name + guess), one undo step each; refusals
//   guess    guessDrumRole over file names
//   keys     drumRoleKeys: per role the keys of tagged, loaded, playing pads in pad order, of the first tagged kit
//            after the device; the choke table and its way into the lowered graph
#include <doctest/doctest.h>

#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/drum_kit.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_instruments.h"
#include "pq/document/groove.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lower.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/model.h"
#include "pq/document/note_devices.h"
#include "pq/document/panel.h"
#include "pq/document/racks.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/engine/drum_seq.h"
#include "pq/graph/infer.h"
#include "pq/meta/sampler.h"

using namespace pq::doc;

namespace {

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

struct Doc {
  DocumentStore store;
  TrackId track;
  DeviceId drums;
  Doc() {
    track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Midi, {}, "Drums")).tracks.at(0);
    std::vector<DeviceId> heads;
    for (const Device* x : mainPath(doc(), *findTrackPtr(doc(), track)).blocks) heads.push_back(x->id);
    if (!heads.empty()) edit(ops::deleteDevices(doc(), heads));
    drums = test_blocks::addModule(store, track, "drum_sampler", 0);
  }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  }
  const Device& dev(DeviceId d) const { return *findDevice(doc(), d).device; }
  DrumKit kit() const {
    std::optional<DrumKit> k = drumKitOf(doc(), drums);
    REQUIRE(k.has_value());
    return *k;
  }
  SampleId addSample(const char* name) {
    SampleRef s;
    s.id = store.ids().sample();
    s.path = name;
    s.frames = 48000;
    s.rate = 48000.0;
    s.channels = 2;
    s.displayName = name;
    REQUIRE(store.dispatch(Command{AddSample{s}}).ok());
    return s.id;
  }
  const Wire* wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param) const {
    for (const Wire& w : wiresOf(doc()))
      if (w.from == from && w.port == port && w.to == to && w.param == param) return &w;
    return nullptr;
  }
  LoweredProject lowered() const {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.clipSlotOf = [](TrackId) { return 0u; };
    lo.slotOf = [](TrackId) { return 0u; };
    lo.metaSlotOf = [](DeviceId, std::string_view, uint32_t) { return 3u; };
    auto low = lower(doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    return std::move(*low);
  }
};

}  // namespace

TEST_CASE("DR.1 Drum Sampler preset: 16 pads (chains), each a one-shot Sampler on its key; the panel; it lowers; save / load") {
  const ModuleInfo* m = findModule("drum_sampler");
  REQUIRE(m != nullptr);
  CHECK(m->kind == ModuleKind::DrumSampler);
  CHECK(m->instrument);
  Doc d;
  CHECK(d.dev(d.drums).name == "Drum Sampler");
  CHECK(d.dev(d.drums).module == kDrumSamplerKey);
  CHECK(isInstrumentGroup(d.doc(), d.drums));
  // The rack inside it: 16 chains fed from its In, summed into its Out.
  const std::vector<RackInfo> racks = findRacks(d.doc(), *findTrackPtr(d.doc(), d.track));
  REQUIRE(racks.size() == 1);
  CHECK(racks[0].parent == d.drums);
  REQUIRE(racks[0].chains.size() == kDrumPads);
  const DrumKit kit = d.kit();
  CHECK(kit.parent == d.drums);
  CHECK(kit.rack == racks[0].id);
  REQUIRE(kit.pads.size() == kDrumPads);
  CHECK_FALSE(kit.tagged());
  for (uint32_t k = 0; k < kDrumPads; ++k) {
    CAPTURE(k);
    const DrumPad& p = kit.pads[k];
    const RackChain& c = racks[0].chains[k];
    CHECK(p.chain == c.id);
    CHECK(p.name == "Pad " + std::to_string(k + 1));
    CHECK(p.key == kDrumFirstKey + static_cast<int32_t>(k));
    CHECK(p.role == DrumRole::None);
    CHECK(p.choke == 0);
    CHECK(p.sample == 0);
    CHECK(p.active);
    REQUIRE(p.sampler.valid());
    REQUIRE(p.engine.valid());
    REQUIRE(c.mixer.valid());
    CHECK(p.volume == c.volumeBlock);
    CHECK(p.pan == c.panBlock);
    CHECK(d.dev(p.sampler).group == p.chain);
    CHECK(d.dev(p.sampler).module == "sampler");
    CHECK(d.dev(p.engine).group == p.sampler);
    CHECK(rackRole(d.dev(p.keyBlock)) == RackRole::PadKey);
    // The series: In → Sampler → (single) → Mixer → Out; the rack's feed and sum.
    CHECK(d.wire(p.chain, kGroupInPort, p.sampler, kMainPort) != nullptr);
    const Wire* out = d.wire(p.sampler, kMainPort, c.mixer, kMainPort);
    REQUIRE(out != nullptr);
    CHECK(out->single);
    CHECK(d.wire(d.drums, kGroupInPort, p.chain, kMainPort) != nullptr);
    CHECK(d.wire(p.chain, kMainPort, d.drums, kGroupOutPort) != nullptr);
    REQUIRE(c.devices.size() == 1);
    CHECK(c.devices[0]->id == p.sampler);
    // The pad's Sampler: One-Shot, never pitched by the note, triggered through the gate circuit.
    const DeviceValue* mode = d.dev(p.engine).setting("mode");
    REQUIRE(mode != nullptr);
    CHECK(mode->value == static_cast<double>(pq::meta::SamplerMode::OneShot));
    CHECK(d.wire(p.sampler, kGroupInPort, p.engine, "hz") == nullptr);
    DeviceId trig, eq, level;
    forEachDevice(d.doc(), [&](const Device& x, const Track&) {
      if (x.group != p.sampler) return;
      if (x.patch == "atom:mul" && x.name == "this pad's note") trig = x.id;
      if (x.patch == "atom:eq") eq = x.id;
      if (x.patch == "atom:mul" && x.name == "Velocity Level") level = x.id;
    });
    REQUIRE(trig.valid());
    REQUIRE(eq.valid());
    REQUIRE(level.valid());
    CHECK(d.wire(trig, "out", p.engine, "gate") != nullptr);
    CHECK(d.wire(p.keyBlock, kValueOutput, eq, "b") != nullptr);
    CHECK(d.wire(level, "out", p.sampler, kGroupOutPort) != nullptr);
    // DQ.1a: the pad's Pitch Envelope opens on the pad's trigger (not the engine's gateOut), in Trigger mode.
    DeviceId pitchGroup, pitchEnv;
    forEachDevice(d.doc(), [&](const Device& x, const Track&) {
      if (x.group == p.sampler && x.name == "Pitch Envelope") pitchGroup = x.id;
    });
    forEachDevice(d.doc(), [&](const Device& x, const Track&) {
      if (pitchGroup.valid() && x.group == pitchGroup && x.patch == "meta:envelope") pitchEnv = x.id;
    });
    REQUIRE(pitchEnv.valid());
    CHECK(d.wire(trig, "out", pitchEnv, "gate") != nullptr);
    CHECK(d.wire(p.engine, "gateOut", pitchEnv, "gate") == nullptr);
    const DeviceValue* envMode = d.dev(pitchEnv).setting("mode");
    REQUIRE(envMode != nullptr);
    CHECK(envMode->value == 1.0);
  }
  // The panel: the grid, the role menu, the embedded face (16 Sampler panels), per pad its choke / volume / pan.
  REQUIRE(d.dev(d.drums).hasPanel());
  const Panel& panel = *d.dev(d.drums).panel;
  CHECK(checkPanel(panel).ok());
  CHECK(bindingsProblem(findDevice(d.doc(), d.drums).track->devices, d.drums, panel) == "");
  CHECK(panel.width == kDrumFaceW);
  CHECK(panel.height == kDrumFaceH);
  size_t grids = 0, roles = 0, embeds = 0, chokes = 0, knobs = 0;
  for (const PanelElement& e : panel.elements) {
    CHECK(e.x >= 0.0f);
    CHECK(e.y >= 0.0f);
    CHECK(e.x + e.w <= panel.width);
    CHECK(e.y + e.h <= panel.height);
    grids += e.kind == kDrumPadsKind ? 1 : 0;
    roles += e.kind == kDrumRoleKind ? 1 : 0;
    if (e.kind == kEmbedKind) {
      ++embeds;
      CHECK(e.bindings.size() == kDrumPads);
      for (uint32_t k = 0; k < kDrumPads; ++k) CHECK(e.bindings[k].device == kit.pads[k].sampler);
    }
    chokes += e.kind == "number" ? 1 : 0;
    knobs += e.kind == "knob" ? 1 : 0;
  }
  CHECK(grids == 1);
  CHECK(roles == 1);
  CHECK(embeds == 1);
  CHECK(chokes == kDrumPads);
  CHECK(knobs == 2 * kDrumPads);
  // Every wire lowers (or is inactive: into / out of the switched-off Filters and LFOs).
  for (const WireState& s : wireStates(d.doc(), library())) {
    CAPTURE(s.id.value);
    CAPTURE(static_cast<int>(s.status));
    CAPTURE(static_cast<int>(s.reason));
    for (const Wire& w : wiresOf(d.doc()))
      if (w.id == s.id && s.status != WireStatus::Lowered && s.status != WireStatus::Inactive)
        MESSAGE(d.dev(w.from).name << ":" << w.port << " -> " << (w.to.valid() ? d.dev(w.to).name : std::string("mixer")) << ":" << w.param);
    CHECK((s.status == WireStatus::Lowered || s.status == WireStatus::Inactive));
    CHECK(s.reason != WireRefusal::Notes);  // BR22.H: the pads play by key, none of their cables is marked as refused
  }
  const LoweredProject low = d.lowered();
  REQUIRE(low.graph.tracks.size() >= 1);
  for (const pq::graph::ProjectTrack& t : low.graph.tracks) CHECK(t.choke == nullptr);  // no pad chokes yet
  // Its patch type-checks (a wire the compiler refused would be cut by the playback link: a pad's trigger is a real).
  {
    pq::graph::InferOptions io;
    io.library = low.graph.library;
    bool found = false;
    for (size_t i = 0; i < low.trackIds.size(); ++i) {
      if (low.trackIds[i] != d.track) continue;
      found = true;
      auto typed = pq::graph::infer(low.patches[i]->patch, io);
      CHECK_MESSAGE(typed.ok(), (typed.ok() ? std::string() : typed.error().message));
    }
    CHECK(found);
  }
  pq::Result<std::string> text = serializeProject(d.doc());
  REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
  pq::Result<LoadedProject> back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == d.doc());
}

// OPT K: shelved (pq/views/shelved.h) is not offered; a song that has one is read, written and lowered as before.
TEST_CASE("OPT K: the Drum Machine is offered nowhere, and a song with one saves, loads and lowers with its Drum Sequencer") {
  for (const ModuleInfo& m : moduleInfos()) CHECK(m.key != "drum_machine");
  for (const NoteDeviceType& t : noteDeviceTypes()) CHECK(t.id != "drum_sequencer");
  REQUIRE(shelvedModuleInfos().size() == 1);
  const ModuleInfo* m = findModule("drum_machine");
  REQUIRE(m == &shelvedModuleInfos().front());
  REQUIRE(findNoteDeviceType("drum_sequencer") != nullptr);

  Doc d;
  const TrackId t = d.edit(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Midi, {}, "Machine")).tracks.at(0);
  std::vector<DeviceId> synth;
  for (const Device* x : mainPath(d.doc(), *findTrackPtr(d.doc(), t)).blocks) synth.push_back(x->id);
  if (!synth.empty()) d.edit(ops::deleteDevices(d.doc(), synth));
  (void)test_blocks::addModule(d.store, t, "drum_machine", 0);
  const auto text = serializeProject(d.doc());
  REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
  const auto back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == d.doc());
  (void)d.lowered();
  const std::vector<LoweredNoteChain> chains = lowerNoteChains(*back->project);
  REQUIRE(chains.size() == 1);
  CHECK(chains[0].track == t);
  REQUIRE(chains[0].stages.size() == 1);
  CHECK(chains[0].stages[0].kind == NoteStageKind::DrumSequencer);
}

TEST_CASE("DR.1 pad roles, choke groups, keys: one undo step each; Hat / OpenHat choke by default; refusals; save / load") {
  Doc d;
  const DrumKit kit0 = d.kit();
  const DeviceId kick = kit0.pads[0].chain, hat = kit0.pads[2].chain, open = kit0.pads[3].chain, tom = kit0.pads[4].chain;
  auto pad = [&](DeviceId chain) { return *d.kit().pad(chain); };
  const size_t cursor = d.store.history().cursor();
  d.edit(ops::setDrumRole(d.doc(), kick, DrumRole::Kick));
  CHECK(d.store.history().cursor() == cursor + 1);
  CHECK(pad(kick).role == DrumRole::Kick);
  CHECK(pad(kick).choke == 0);
  d.edit(ops::setDrumRole(d.doc(), hat, DrumRole::Hat));
  d.edit(ops::setDrumRole(d.doc(), open, DrumRole::OpenHat));
  CHECK(d.store.history().cursor() == cursor + 3);
  CHECK(pad(hat).choke == kHatChokeGroup);
  CHECK(pad(open).choke == kHatChokeGroup);
  CHECK(d.kit().tagged());
  // Leaving the hats leaves their group; a group set by hand stays.
  d.edit(ops::setDrumRole(d.doc(), open, DrumRole::Perc));
  CHECK(pad(open).role == DrumRole::Perc);
  CHECK(pad(open).choke == 0);
  d.edit(ops::setDrumRole(d.doc(), open, DrumRole::OpenHat));
  d.edit(ops::setDrumChoke(d.doc(), open, 3));
  CHECK(pad(open).choke == 3);
  d.edit(ops::setDrumRole(d.doc(), open, DrumRole::Crash));
  CHECK(pad(open).choke == 3);
  d.edit(ops::setDrumRole(d.doc(), open, DrumRole::OpenHat));
  CHECK(pad(open).choke == 3);  // already in a group: kept
  d.edit(ops::setDrumChoke(d.doc(), open, kHatChokeGroup));
  // Undo / redo of a role (one step takes the choke with it).
  {
    const Snapshot before = d.store.current();
    d.edit(ops::setDrumRole(d.doc(), tom, DrumRole::Hat));
    const Snapshot after = d.store.current();
    CHECK(pad(tom).choke == kHatChokeGroup);
    REQUIRE(d.store.undo());
    CHECK(*d.store.current() == *before);
    REQUIRE(d.store.redo());
    CHECK(*d.store.current() == *after);
    d.edit(ops::setDrumRole(d.doc(), tom, DrumRole::Tom));
    CHECK(pad(tom).choke == 0);
  }
  // The key: the Pad Key constant.
  d.edit(ops::setDrumPadKey(d.doc(), tom, 60));
  CHECK(pad(tom).key == 60);
  d.edit(ops::setDrumPadKey(d.doc(), tom, kDrumFirstKey + 4));
  // The choke table: by key, and into the lowered graph.
  {
    const auto table = drumChokeTable(d.doc(), *findTrackPtr(d.doc(), d.track));
    REQUIRE(table != nullptr);
    for (int k = 0; k < 128; ++k) CHECK((*table)[static_cast<size_t>(k)] == (k == 38 || k == 39 ? kHatChokeGroup : 0u));
    const LoweredProject low = d.lowered();
    bool found = false;
    for (const pq::graph::ProjectTrack& t : low.graph.tracks)
      if (t.choke != nullptr) {
        found = true;
        CHECK(*t.choke == *table);
      }
    CHECK(found);
  }
  // A dropped file names the pad and guesses its role.
  {
    const size_t at = d.store.history().cursor();
    d.edit(ops::namePadFromFile(d.doc(), kit0.pads[5].chain, "C:/kits/909/Snare 04.wav"));
    CHECK(d.store.history().cursor() == at + 1);
    CHECK(pad(kit0.pads[5].chain).name == "Snare 04");
    CHECK(pad(kit0.pads[5].chain).role == DrumRole::Snare);
    d.edit(ops::namePadFromFile(d.doc(), kit0.pads[5].chain, "zap.wav"));  // nothing said: the role stays
    CHECK(pad(kit0.pads[5].chain).name == "zap");
    CHECK(pad(kit0.pads[5].chain).role == DrumRole::Snare);
    d.edit(ops::namePadFromFile(d.doc(), kit0.pads[6].chain, "OH_long.wav"));
    CHECK(pad(kit0.pads[6].chain).role == DrumRole::OpenHat);
    CHECK(pad(kit0.pads[6].chain).choke == kHatChokeGroup);
    // DR.6: the guess fills an EMPTY tag only. A pad that has a role keeps it whatever the file is called (a preset's
    // Snare pad given "Kick 01.wav" used to become a Kick); the name still follows the file.
    d.edit(ops::namePadFromFile(d.doc(), kit0.pads[5].chain, "C:/kits/909/Kick 01.wav"));
    CHECK(pad(kit0.pads[5].chain).name == "Kick 01");
    CHECK(pad(kit0.pads[5].chain).role == DrumRole::Snare);
    d.edit(ops::namePadFromFile(d.doc(), kit0.pads[6].chain, "closed hat.wav"));
    CHECK(pad(kit0.pads[6].chain).role == DrumRole::OpenHat);
    // … and a pad the user set back to None is guessed again
    d.edit(ops::setDrumRole(d.doc(), kit0.pads[5].chain, DrumRole::None));
    d.edit(ops::namePadFromFile(d.doc(), kit0.pads[5].chain, "C:/kits/909/Kick 02.wav"));
    CHECK(pad(kit0.pads[5].chain).role == DrumRole::Kick);
  }
  // Refusals.
  CHECK_FALSE(ops::setDrumRole(d.doc(), d.drums, DrumRole::Kick).ok());           // the kit is no pad
  CHECK_FALSE(ops::setDrumRole(d.doc(), kit0.pads[0].sampler, DrumRole::Kick).ok());
  CHECK_FALSE(ops::setDrumRole(d.doc(), kick, DrumRole::Count).ok());
  CHECK_FALSE(ops::setDrumChoke(d.doc(), kick, kMaxChokeGroup + 1).ok());
  CHECK_FALSE(ops::setDrumPadKey(d.doc(), kick, 128).ok());
  CHECK_FALSE(ops::setDrumPadKey(d.doc(), kick, -1).ok());
  // Save / load keeps roles, chokes, keys.
  pq::Result<std::string> text = serializeProject(d.doc());
  REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
  pq::Result<LoadedProject> back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == d.doc());
}

TEST_CASE("DR.1 guessDrumRole: file names") {
  struct Case {
    const char* name;
    DrumRole role;
  };
  const Case cases[] = {
      {"Kick 01.wav", DrumRole::Kick},        {"BD_808.wav", DrumRole::Kick},        {"kickdrum-hard.flac", DrumRole::Kick},
      {"Snare.wav", DrumRole::Snare},         {"sd2.wav", DrumRole::Snare},          {"Rimshot Snare.wav", DrumRole::Snare},
      {"Closed Hat.wav", DrumRole::Hat},      {"HH tight.wav", DrumRole::Hat},       {"hihat_03.aif", DrumRole::Hat},
      {"Open Hat 03.wav", DrumRole::OpenHat}, {"OH.wav", DrumRole::OpenHat},         {"hat open long.wav", DrumRole::OpenHat},
      {"Ride.wav", DrumRole::Ride},           {"Ride Bell.wav", DrumRole::Bell},     {"Cowbell.wav", DrumRole::Perc},
      {"Floor Tom.wav", DrumRole::Tom},       {"Clap.wav", DrumRole::Perc},          {"rim.wav", DrumRole::Perc},
      {"perc_wood.wav", DrumRole::Perc},      {"Shaker 1.wav", DrumRole::Shaker},    {"Crash big.wav", DrumRole::Crash},
      {"C:\\kits\\kick\\zap.wav", DrumRole::None},  // (the folder does not count)
      {"shhh.wav", DrumRole::None},           {"sdcard.wav", DrumRole::None},        {"photo.wav", DrumRole::None},
      {"", DrumRole::None},
  };
  for (const Case& c : cases) {
    CAPTURE(c.name);
    CHECK(guessDrumRole(c.name) == c.role);
  }
  CHECK(drumRoleName(DrumRole::OpenHat) == "Open Hat");
  CHECK(drumRoleName(DrumRole::None) == "None");
}

TEST_CASE("DR.1 drumRoleKeys: tagged, loaded, playing pads by role in pad order; the first tagged kit after the device") {
  Doc d;
  const DrumKit kit0 = d.kit();
  const SampleId s = d.addSample("s.wav");
  auto load = [&](uint32_t k) { d.edit(ops::setSamplerSample(d.doc(), kit0.pads[k].sampler, s, std::nullopt, {})); };
  CHECK(drumRoleKeys(d.doc(), d.track, {}).empty());  // nothing tagged
  d.edit(ops::setDrumRole(d.doc(), kit0.pads[0].chain, DrumRole::Kick));
  d.edit(ops::setDrumRole(d.doc(), kit0.pads[4].chain, DrumRole::Tom));
  d.edit(ops::setDrumRole(d.doc(), kit0.pads[5].chain, DrumRole::Tom));
  d.edit(ops::setDrumRole(d.doc(), kit0.pads[6].chain, DrumRole::Tom));
  d.edit(ops::setDrumRole(d.doc(), kit0.pads[10].chain, DrumRole::Ride));
  {
    const DrumRoleKeys k = drumRoleKeys(d.doc(), d.track, {});
    CHECK_FALSE(k.empty());  // the kit is found …
    for (const auto& v : k.keys) CHECK(v.empty());  // … but an empty pad cannot sound: not listed
  }
  load(0);
  load(4);
  load(6);
  load(9);  // loaded, untagged
  {
    const DrumRoleKeys k = drumRoleKeys(d.doc(), d.track, {});
    CHECK(k.rack == d.kit().rack);
    CHECK(k.of(DrumRole::Kick) == std::vector<int32_t>{36});
    CHECK(k.of(DrumRole::Tom) == std::vector<int32_t>{40, 42});
    // DR.6: the sequencer's Toms are in PAD ORDER — the first Tom pad is the highest tom (tomIndex 0), whatever the
    // keys are (it was: the highest key first, so this kit ran 42 → 40)
    const auto im = drumSeqImage(d.doc(), d.track, {});
    REQUIRE(im->kit.toms == 2);
    CHECK(im->kit.tomKey[0] == 40);
    CHECK(im->kit.tomKey[1] == 42);
    CHECK(k.of(DrumRole::Ride).empty());  // tagged, empty
    CHECK(k.of(DrumRole::None).empty());
    CHECK(k.of(DrumRole::Snare).empty());
  }
  // A deactivated pad does not sound: not listed.
  d.edit(ops::setChainActive(d.doc(), kit0.pads[4].chain, false));
  CHECK(drumRoleKeys(d.doc(), d.track, {}).of(DrumRole::Tom) == std::vector<int32_t>{42});
  d.edit(ops::setChainActive(d.doc(), kit0.pads[4].chain, true));
  // A second kit off the path, later in the list: a device before both sees the first, one between them the second.
  const DeviceId second = test_blocks::addModule(d.store, d.track, "drum_sampler", ops::kOffPath);
  const DrumKit kit2 = *drumKitOf(d.doc(), second);
  d.edit(ops::setDrumRole(d.doc(), kit2.pads[1].chain, DrumRole::Snare));
  d.edit(ops::setSamplerSample(d.doc(), kit2.pads[1].sampler, s, std::nullopt, {}));
  CHECK(drumKits(d.doc(), *findTrackPtr(d.doc(), d.track)).size() == 2);
  CHECK(drumRoleKeys(d.doc(), d.track, {}).rack == d.kit().rack);
  CHECK(drumRoleKeys(d.doc(), d.track, d.drums).rack == kit2.rack);  // after the first kit's group: the second
  CHECK(drumRoleKeys(d.doc(), d.track, d.drums).of(DrumRole::Snare) == std::vector<int32_t>{37});
  CHECK(drumRoleKeys(d.doc(), d.track, second).rack == d.kit().rack);  // none after it: the first
  CHECK(drumRoleKeys(d.doc(), TrackId{9999}, {}).empty());
  // A plain rack (no Pad Key) is no kit.
  Doc plain;
  plain.edit(ops::deleteDevices(plain.doc(), std::vector<DeviceId>{plain.drums}));
  plain.edit(ops::addRack(plain.doc(), plain.store.ids(), plain.track, true, 0));
  CHECK(drumKits(plain.doc(), *findTrackPtr(plain.doc(), plain.track)).empty());
  CHECK(drumChokeTable(plain.doc(), *findTrackPtr(plain.doc(), plain.track)) == nullptr);
}


TEST_CASE("DS.4 Pitch from notes: every pad's group, off by default; one undo step switches the kit; on it lowers and "
          "type-checks; a Drum Sequencer pitch value switches it on in the same step") {
  Doc d;
  DrumKit kit = d.kit();
  CHECK_FALSE(kit.pitchFromNotes());
  for (const DrumPad& p : kit.pads) {
    CAPTURE(p.name);
    REQUIRE(p.notePitch.valid());
    CHECK_FALSE(p.notePitchOn);
    CHECK(d.dev(p.notePitch).group == p.sampler);
    CHECK(rackRole(d.dev(p.notePitch)) == RackRole::NotePitch);
    CHECK(d.wire(p.notePitch, kMainPort, p.engine, "pitch") != nullptr);
    DeviceId cents, rel;
    forEachDevice(d.doc(), [&](const Device& x, const Track&) {
      if (x.group != p.notePitch) return;
      if (x.patch == "atom:hz_to_cents") cents = x.id;
      if (x.patch == "atom:muladd") rel = x.id;
    });
    REQUIRE(cents.valid());
    REQUIRE(rel.valid());
    CHECK(d.wire(p.keyBlock, kValueOutput, rel, "a") != nullptr);  // relative to the pad's own key (a re-key follows)
    CHECK(d.wire(rel, "out", p.notePitch, kGroupOutPort) != nullptr);
  }
  // On: one undo step, every pad; off again the same way.
  const size_t h0 = d.store.history().cursor();
  d.edit(ops::setDrumPitchFromNotes(d.doc(), d.drums, true));
  CHECK(d.store.history().cursor() == h0 + 1);
  kit = d.kit();
  CHECK(kit.pitchFromNotes());
  for (const DrumPad& p : kit.pads) CHECK(p.notePitchOn);
  CHECK(d.edit(ops::setDrumPitchFromNotes(d.doc(), kit.pads[3].chain, true)).empty());  // (a pad names its kit; already on)
  for (const WireState& s : wireStates(d.doc(), library())) CHECK((s.status == WireStatus::Lowered || s.status == WireStatus::Inactive));
  {
    const LoweredProject low = d.lowered();
    pq::graph::InferOptions io;
    io.library = low.graph.library;
    for (size_t i = 0; i < low.trackIds.size(); ++i)
      if (low.trackIds[i] == d.track) {
        auto typed = pq::graph::infer(low.patches[i]->patch, io);
        CHECK_MESSAGE(typed.ok(), (typed.ok() ? std::string() : typed.error().message));
      }
  }
  REQUIRE(d.store.undo());
  CHECK_FALSE(d.kit().pitchFromNotes());
  // Not a kit: refused.
  CHECK_FALSE(ops::setDrumPitchFromNotes(d.doc(), kit.pads[0].engine, true).ok());
  // A Drum Sequencer before the kit: its pitch value and Pitch from notes in one step; then a second value: the param alone.
  for (uint32_t k = 0; k < 2; ++k) d.edit(ops::setDrumRole(d.doc(), kit.pads[k].chain, k == 0 ? DrumRole::Kick : DrumRole::Snare));
  const DeviceId seq =
      d.edit(ops::addDevice(d.doc(), d.store.ids(), d.track, noteDevicePatch("drum_sequencer"), DeviceKind::AudioEffect)).devices.at(0);
  REQUIRE(drumKitAfter(d.doc(), d.track, seq).has_value());
  const size_t h1 = d.store.history().cursor();
  d.edit(ops::setDrumSeqPitch(d.doc(), seq, "pitchSnare", 0.75));
  CHECK(d.store.history().cursor() == h1 + 1);
  CHECK(d.kit().pitchFromNotes());
  const DeviceValue* v = d.dev(seq).param("pitchSnare");
  REQUIRE(v != nullptr);
  CHECK(v->value == doctest::Approx(0.75));
  const ops::Edit again = d.edit(ops::setDrumSeqPitch(d.doc(), seq, "bendSnare", 0.25));
  CHECK(again.batch().commands.size() == 1);
  REQUIRE(d.store.undo());
  REQUIRE(d.store.undo());
  CHECK_FALSE(d.kit().pitchFromNotes());
}

// DF.1, ticket 2026-12-14_23-48-34 ("changing from 2 sub-beats to 7 doesn't change the generated rhythms at all"): the
// ticket's project had its sections on the Master groove, which a new project creates DISABLED — so drumSeqImage gave
// the sequencer no section and it played straight 16ths whatever the sub-beats were. A groove edit now switches its
// groove on; the image then carries the edited grid (bar 4 × beat 2 → 8 steps, bar 4 × beat 7 → 28).
TEST_CASE("DF.1 ticket 12-14_23-48-34: sub-beats reach the Drum Sequencer's image; editing a disabled groove switches it on") {
  Doc d;
  const pq::Ticks bar = 4 * pq::kPpq;
  const GrooveId m = d.doc().masterGroove;
  REQUIRE_FALSE(masterGrooveOf(d.doc())->enabled);
  GrooveSection s;
  s.range = {0, 4 * bar};
  s.groove = GrooveLayers{grooveDivide(bar, 4), grooveDivide(pq::kPpq, 2)};
  d.edit(ops::addGrooveSection(d.doc(), m, s));
  CHECK(masterGrooveOf(d.doc())->enabled);
  auto steps = [&] {
    const auto im = drumSeqImage(d.doc(), d.track, {});
    REQUIRE(im->sections.size() == 1);
    CHECK(im->sections[0].beats == 4);
    return std::pair{im->sections[0].sub, im->sections[0].n};
  };
  CHECK(steps() == std::pair{2, 8});
  // the ticket's edit: the beat layer's divisions 2 → 7 (the circle's / strip's write path)
  const GrooveId self[1] = {m};
  const GrooveSection cur = masterGrooveOf(d.doc())->sections.at(0);
  d.edit(ops::setGrooveLayer(d.doc(), self, cur, GrooveLayer::Beat, grooveSetDivisions(cur.groove.beat, 7), "Groove Divisions"));
  CHECK(steps() == std::pair{7, 28});
  // Off is still Off: the sections stay, the sequencer plays straight 16ths
  d.edit(ops::setGrooveEnabled(d.doc(), m, false));
  CHECK(drumSeqImage(d.doc(), d.track, {})->sections.empty());
  // … until the groove is edited again
  const GrooveSection again = masterGrooveOf(d.doc())->sections.at(0);
  d.edit(ops::setGrooveLayer(d.doc(), self, again, GrooveLayer::Beat, grooveSetDivisions(again.groove.beat, 5), "Groove Divisions"));
  CHECK(masterGrooveOf(d.doc())->enabled);
  CHECK(steps() == std::pair{5, 20});
}
