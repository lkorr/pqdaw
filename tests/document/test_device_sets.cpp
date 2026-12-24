// AQ.7: whole devices as sets of blocks (pq/document/edit_devices.h DeviceSet: copyDevices, pasteDevices, duplicateDevices,
// deviceSetOf; edit_panels.h swapModule; library_files.h PresetFile::item) — a module, a rack and what is cabled to them stay
// whole through cut / paste, duplicate, a preset file and a hot-swap.

#include <doctest/doctest.h>

#include <algorithm>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/audio_in.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/library_files.h"
#include "pq/document/modules_imager.h"
#include "pq/document/note_devices.h"
#include "pq/document/panel.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/racks.h"
#include "pq/document/wire_depth.h"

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

// A MIDI track (the Basic Synth on it) and a group track.
struct Rig {
  DocumentStore store;
  TrackId midi, group;
  Rig() {
    midi = edit(ops::createTrack(doc(), store.ids(), TrackKind::Midi)).tracks.at(0);
    group = edit(ops::createTrack(doc(), store.ids(), TrackKind::Group)).tracks.at(0);
  }
  const Project& doc() const { return *store.current(); }
  const Track& track(TrackId t) const { return *findTrackPtr(doc(), t); }
  // One undo step.
  ops::Edit edit(Result<ops::Edit> e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const size_t before = store.history().cursor();
    const pq::Status s = store.dispatch(e->command);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
    CHECK(store.history().cursor() == before + (e->empty() ? 0u : 1u));
    return *e;
  }
  std::vector<std::string> chain(TrackId t) const {
    std::vector<std::string> out;
    for (const Device* d : mainPath(doc(), track(t)).blocks) out.push_back(d->name);
    return out;
  }
  DeviceId onPath(TrackId t, size_t i) const { return mainPath(doc(), track(t)).blocks.at(i)->id; }
  DeviceSet copy(const std::vector<DeviceId>& ids) const {
    auto s = ops::copyDevices(doc(), ids);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
    return std::move(*s);
  }
};

// What a set holds, whatever its ids and its order: every block by its path of names with its values and its panel, every
// cable by its ends.
std::vector<std::string> contents(const BlockSet& set) {
  std::map<uint32_t, const Device*> by;
  for (const DevicePtr& d : set.devices) by.emplace(d->id.value, d.get());
  std::map<uint32_t, std::string> path;
  const auto pathOf = [&](const auto& self, const Device& d) -> std::string {
    if (const auto it = path.find(d.id.value); it != path.end()) return it->second;
    std::string s = d.group.valid() && by.count(d.group.value) != 0 ? self(self, *by.at(d.group.value)) + "/" : std::string();
    size_t twin = 0;  // its number among the siblings of its name
    for (const DevicePtr& x : set.devices) {
      if (x->id == d.id) break;
      twin += x->group == d.group && x->name == d.name && x->patch == d.patch;
    }
    return path[d.id.value] = s + d.name + ":" + d.patch + "#" + std::to_string(twin);
  };
  std::vector<std::string> out;
  for (const DevicePtr& d : set.devices) {
    Device x = *d;
    x.id = DeviceId{1};
    x.group = {};
    std::string panel;
    if (x.panel) panel = " panel " + std::to_string(x.panel->elements.size());
    x.panel = nullptr;
    auto text = serializePreset(x, "");
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    out.push_back(pathOf(pathOf, *d) + panel + " " + *text);
  }
  for (const Wire& w : set.wires)
    out.push_back(pathOf(pathOf, *by.at(w.from.value)) + "." + w.port + " -> " + pathOf(pathOf, *by.at(w.to.value)) + "." + w.param + " " +
                  std::to_string(w.amount) + (w.chain ? " chain" : ""));
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace

TEST_CASE("device sets (AQ.7): modules cut and pasted come back whole, in their order, with the cable between them") {
  Rig r;
  const DeviceId sat = test_blocks::addModule(r.store, r.midi, "saturator");
  const DeviceId util = test_blocks::addModule(r.store, r.midi, "utility");
  const DeviceId lfo = test_blocks::addModule(r.store, r.midi, "lfo", ops::kOffPath);
  const DeviceId drive = test_blocks::member(r.doc(), sat, "Drive");
  REQUIRE(drive.valid());
  r.edit(ops::setDeviceParam(r.doc(), drive, std::string(kValueParam), 0.75));
  r.edit(ops::connectDepthWire(r.doc(), r.store.ids(), lfo, "y", drive, std::string(kValueParam)));
  CHECK(r.chain(r.midi) == std::vector<std::string>{"Basic Synth", "Saturator", "Utility"});
  // (picked in any order: a set is in signal order; the LFO passes no signal on: it has no place)
  const DeviceSet set = r.copy({util, lfo, sat});
  REQUIRE(set.places.size() == 2);
  CHECK(set.places[0].blocks == std::vector<DeviceId>{sat});
  CHECK(set.places[1].blocks == std::vector<DeviceId>{util});
  CHECK_FALSE(set.places[0].instrument);
  const std::vector<std::string> before = contents(set.blocks);
  CHECK(before.size() > 30);  // (three groups with what is in them)
  r.edit(ops::deleteDevices(r.doc(), std::vector<DeviceId>{sat, util, lfo}));
  CHECK(r.chain(r.midi) == std::vector<std::string>{"Basic Synth"});
  const ops::Edit e = r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.midi, set, 1));
  CHECK(r.chain(r.midi) == std::vector<std::string>{"Basic Synth", "Saturator", "Utility"});
  REQUIRE(e.devices.size() == 3);
  CHECK(e.devices[0] == r.onPath(r.midi, 1));
  CHECK(e.devices[1] == r.onPath(r.midi, 2));
  CHECK(e.devices[0] != sat);
  CHECK(contents(r.copy(e.devices).blocks) == before);
  // Again before the first, on another track: each place where it is pasted, the order kept.
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.midi, set, 1));
  CHECK(r.chain(r.midi) == std::vector<std::string>{"Basic Synth", "Saturator", "Utility", "Saturator", "Utility"});
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.group, set));
  CHECK(r.chain(r.group) == std::vector<std::string>{"Saturator", "Utility"});
  // Undo takes a paste away whole.
  const size_t n = r.track(r.group).devices.size();
  CHECK(n > 0);
  REQUIRE(r.store.undo());
  CHECK(r.track(r.group).devices.empty());
}

TEST_CASE("device sets (AQ.7): a rack is one place: copied, duplicated and pasted with its chains, macros and mixer") {
  Rig r;
  const DeviceId a = r.edit(ops::addRack(r.doc(), r.store.ids(), r.midi, false)).devices.at(0);
  const DeviceId b = r.edit(ops::addChain(r.doc(), r.store.ids(), a)).devices.at(0);
  const DeviceId util = r.edit(ops::addToChain(r.doc(), r.store.ids(), a, "module:utility", DeviceKind::AudioEffect)).devices.at(0);
  r.edit(ops::addToChain(r.doc(), r.store.ids(), b, "module:saturator", DeviceKind::AudioEffect));
  r.edit(ops::mapMacro(r.doc(), r.store.ids(), a, 0, test_blocks::member(r.doc(), util, "Gain"), std::string(kValueParam)));
  const std::optional<RackInfo> rack = rackOf(r.doc(), a);
  REQUIRE(rack);
  REQUIRE(rack->chains.size() == 2);
  const std::vector<DeviceId> all = ops::rackBlocks(*rack);
  const DeviceSet set = r.copy(all);
  REQUIRE(set.places.size() == 1);
  CHECK(set.places[0].blocks.size() == 2);
  const std::vector<std::string> before = contents(set.blocks);
  const auto racksOn = [&](TrackId t) { return findRacks(r.doc(), r.track(t)); };
  // Duplicated: a second rack after the first, as whole.
  const ops::Edit dup = r.edit(ops::duplicateDevices(r.doc(), r.store.ids(), all));
  REQUIRE(racksOn(r.midi).size() == 2);
  for (const RackInfo& x : racksOn(r.midi)) {
    CHECK(x.chains.size() == 2);
    CHECK(x.mappings.size() == 1);
    CHECK(contents(r.copy(ops::rackBlocks(x)).blocks) == before);
  }
  const MainPath path = mainPath(r.doc(), r.track(r.midi));
  CHECK(path.blocks.size() == 3);  // the synth and, through their first chains, the two racks
  CHECK(path.contains(a));
  CHECK(path.contains(dup.devices.at(0)));
  CHECK(path.indexOf(dup.devices.at(0)) == path.indexOf(a) + 1);
  // Pasted on another track.
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.group, set));
  REQUIRE(racksOn(r.group).size() == 1);
  CHECK(contents(r.copy(ops::rackBlocks(racksOn(r.group)[0])).blocks) == before);
  // Pasted into one of its own chains: a rack in a chain, after the Utility.
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.midi, set, 1, a));
  const std::optional<RackInfo> outer = rackOf(r.doc(), a);
  REQUIRE(outer);
  const RackChain* ca = outer->findChain(a);
  REQUIRE(ca != nullptr);
  REQUIRE(ca->devices.size() == 2);
  CHECK(ca->devices[0]->id == util);
  const std::optional<RackInfo> nested = rackOf(r.doc(), ca->devices[1]->id);
  REQUIRE(nested);
  CHECK(nested->chains.size() == 2);
  CHECK(contents(r.copy(ops::rackBlocks(*nested)).blocks) == before);
}

TEST_CASE("device sets (AQ.7): into a rack chain several devices keep their order; a device copied out of one goes on a path") {
  Rig r;
  const DeviceId sat = test_blocks::addModule(r.store, r.midi, "saturator");
  const DeviceId util = test_blocks::addModule(r.store, r.midi, "utility");
  const DeviceSet two = r.copy({sat, util});
  const DeviceId a = r.edit(ops::addRack(r.doc(), r.store.ids(), r.group, false)).devices.at(0);
  const DeviceId comp = r.edit(ops::addToChain(r.doc(), r.store.ids(), a, "module:compressor", DeviceKind::AudioEffect)).devices.at(0);
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.group, two, 0, a));
  const auto names = [&] {
    std::vector<std::string> out;
    const std::optional<RackInfo> k = rackOf(r.doc(), a);
    REQUIRE(k);
    for (const Device* d : k->findChain(a)->devices) out.push_back(d->name);
    return out;
  };
  CHECK(names() == std::vector<std::string>{"Saturator", "Utility", "Compressor"});
  // (a chain of another track is refused, nothing changes)
  CHECK_FALSE(ops::pasteDevices(r.doc(), r.store.ids(), r.midi, two, 0, a).ok());
  // Duplicated in place: right after it, in the chain.
  r.edit(ops::duplicateDevices(r.doc(), r.store.ids(), std::vector<DeviceId>{comp}));
  CHECK(names() == std::vector<std::string>{"Saturator", "Utility", "Compressor", "Compressor"});
  // Copied out of the chain: one place, on the path of the MIDI track.
  const DeviceSet one = r.copy({comp});
  REQUIRE(one.places.size() == 1);
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.midi, one, 1));
  CHECK(r.chain(r.midi) == std::vector<std::string>{"Basic Synth", "Compressor", "Saturator", "Utility"});
}

TEST_CASE("device sets (AQ.7): a pasted instrument takes the instrument's place; duplicating one is refused") {
  Rig r;
  const DeviceId synth = r.onPath(r.midi, 0);
  test_blocks::addModule(r.store, r.midi, "utility");
  const DeviceSet set = r.copy({synth});
  REQUIRE(set.places.size() == 1);
  CHECK(set.places[0].instrument);
  const size_t n = r.track(r.midi).devices.size();
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.midi, set));
  CHECK(r.chain(r.midi) == std::vector<std::string>{"Basic Synth", "Utility"});
  CHECK(r.onPath(r.midi, 0) != synth);
  CHECK(findDevice(r.doc(), synth).device == nullptr);
  CHECK(r.track(r.midi).devices.size() == n);  // (nothing of the old one is left)
  const DeviceId now = r.onPath(r.midi, 0);
  const auto dup = ops::duplicateDevices(r.doc(), r.store.ids(), std::vector<DeviceId>{now});
  REQUIRE_FALSE(dup.ok());
  CHECK(dup.error().message.find("one instrument") != std::string::npos);
  // With an effect, only the effect is doubled.
  r.edit(ops::duplicateDevices(r.doc(), r.store.ids(), std::vector<DeviceId>{now, r.onPath(r.midi, 1)}));
  CHECK(r.chain(r.midi) == std::vector<std::string>{"Basic Synth", "Utility", "Utility"});
  // No notes reach a group track.
  CHECK_FALSE(ops::pasteDevices(r.doc(), r.store.ids(), r.group, set).ok());
}

TEST_CASE("device sets (AU.8): two instruments are not pasted onto one path or into one chain, where the second would delete the first") {
  Rig r;
  const auto plugin = [&](const char* name) {
    PluginRef ref;
    ref.format = "vst3";
    ref.uid = std::string(32, name[0]);
    ref.name = name;
    ref.mainIn = ref.mainOut = 2;
    ref.noteIn = 1;
    Device d = makePluginDevice(std::move(ref), true);
    d.id = r.store.ids().device();
    d.name = name;
    const DeviceId id = d.id;
    REQUIRE(r.store.dispatch(AddDevice{r.midi, std::make_shared<const Device>(std::move(d)), kAppend}).ok());
    return id;
  };
  const DeviceId a = plugin("Ada"), b = plugin("Bob");  // off the path
  const DeviceSet two = r.copy({a, b});
  REQUIRE(two.places.size() == 2);
  REQUIRE(two.places[0].instrument);
  REQUIRE(two.places[1].instrument);
  const auto onPath = ops::pasteDevices(r.doc(), r.store.ids(), r.midi, two);
  REQUIRE_FALSE(onPath.ok());
  CHECK(onPath.error().message.find("one instrument") != std::string::npos);
  // Beside the path both go, and one alone takes the instrument's place.
  const size_t n = r.track(r.midi).devices.size();
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.midi, two, ops::kOffPath));
  CHECK(r.track(r.midi).devices.size() == n + 2);
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.midi, r.copy({a})));
  CHECK(r.chain(r.midi) == std::vector<std::string>{"Ada"});
  // A plugin and a stock instrument: the same.
  const DeviceId x = test_blocks::addModule(r.store, r.midi, "operator", ops::kOffPath);
  const DeviceId y = test_blocks::addModule(r.store, r.midi, "operator", ops::kOffPath);
  const auto mixed = ops::pasteDevices(r.doc(), r.store.ids(), r.midi, r.copy({a, x}));
  REQUIRE_FALSE(mixed.ok());
  CHECK(mixed.error().message.find("one instrument") != std::string::npos);
  // An Instrument Rack's chain. (Stock instruments: a chain runs per voice, a plugin does not go in, VP.4b.)
  const DeviceId chain = r.edit(ops::addRack(r.doc(), r.store.ids(), r.midi, true)).devices.at(0);
  const DeviceSet stock = r.copy({x, y});
  REQUIRE(stock.places.size() == 2);
  const auto intoChain = ops::pasteDevices(r.doc(), r.store.ids(), r.midi, stock, 0, chain);
  REQUIRE_FALSE(intoChain.ok());
  CHECK(intoChain.error().message.find("one instrument") != std::string::npos);
  const auto perVoice = ops::pasteDevices(r.doc(), r.store.ids(), r.midi, r.copy({b}), 0, chain);
  REQUIRE_FALSE(perVoice.ok());
  CHECK(perVoice.error().message.find(kPluginPerVoiceRefusal) != std::string::npos);
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.midi, r.copy({x}), 0, chain));
  const std::optional<RackInfo> k = rackOf(r.doc(), chain);
  REQUIRE(k);
  CHECK(k->findChain(chain)->devices.size() == 1);
}

TEST_CASE("device sets (AQ.7): a module's and a rack's preset file hold all of it and say what they are for") {
  Rig r;
  const DeviceId sat = test_blocks::addModule(r.store, r.midi, "saturator");
  r.edit(ops::setDeviceParam(r.doc(), test_blocks::member(r.doc(), sat, "Drive"), std::string(kValueParam), 0.75));
  const DeviceSet one = r.copy({sat});
  auto text = serializeGroupPreset(one.blocks, "Warm", "module:saturator");
  REQUIRE(text.ok());
  CHECK(text->find("\"item\"") < text->find("\"devices\""));  // (the browser reads the file's first bytes)
  auto file = parsePreset(*text);
  REQUIRE_MESSAGE(file.ok(), (file.ok() ? std::string() : file.error().message));
  CHECK(file->item == "module:saturator");
  CHECK(file->groupPreset());
  CHECK(contents(file->blocks) == contents(one.blocks));
  // Loaded as one device: on the path at the slot.
  const DeviceSet back = ops::deviceSetOf(file->blocks);
  REQUIRE(back.places.size() == 1);
  CHECK_FALSE(back.places[0].instrument);
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.group, back));
  CHECK(r.chain(r.group) == std::vector<std::string>{"Saturator"});
  CHECK(contents(r.copy({r.onPath(r.group, 0)}).blocks) == contents(one.blocks));
  // An instrument's.
  CHECK(ops::deviceSetOf(r.copy({r.onPath(r.midi, 0)}).blocks).places.at(0).instrument);
  // A rack's: its chains, and its macros beside them.
  const DeviceId a = r.edit(ops::addRack(r.doc(), r.store.ids(), r.midi, false)).devices.at(0);
  r.edit(ops::addChain(r.doc(), r.store.ids(), a));
  const DeviceId util = r.edit(ops::addToChain(r.doc(), r.store.ids(), a, "module:utility", DeviceKind::AudioEffect)).devices.at(0);
  r.edit(ops::mapMacro(r.doc(), r.store.ids(), a, 0, test_blocks::member(r.doc(), util, "Gain"), std::string(kValueParam)));
  const DeviceSet rack = r.copy(ops::rackBlocks(*rackOf(r.doc(), a)));
  CHECK_FALSE(serializeGroupPreset(rack.blocks, "Two", "").ok());  // (several things at the top: only a rack's preset)
  auto rtext = serializeGroupPreset(rack.blocks, "Two", kAudioEffectRack);
  REQUIRE_MESSAGE(rtext.ok(), (rtext.ok() ? std::string() : rtext.error().message));
  auto rfile = parsePreset(*rtext);
  REQUIRE_MESSAGE(rfile.ok(), (rfile.ok() ? std::string() : rfile.error().message));
  CHECK(rfile->item == std::string(kAudioEffectRack));
  const DeviceSet rback = ops::deviceSetOf(rfile->blocks);
  REQUIRE(rback.places.size() == 1);
  CHECK(rback.places[0].blocks.size() == 2);
  r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.group, rback));
  const std::vector<RackInfo> racks = findRacks(r.doc(), r.track(r.group));
  REQUIRE(racks.size() == 1);
  CHECK(racks[0].mappings.size() == 1);
  CHECK(contents(r.copy(ops::rackBlocks(racks[0])).blocks) == contents(rack.blocks));
}

TEST_CASE("device sets (AQ.7): hot-swapping a module keeps its id, place and cables; only knobs moved: only param writes") {
  Rig r;
  const DeviceId sat = test_blocks::addModule(r.store, r.midi, "saturator");
  const DeviceId util = test_blocks::addModule(r.store, r.midi, "utility");
  const DeviceId lfo = test_blocks::addModule(r.store, r.midi, "lfo", ops::kOffPath);
  const DeviceId drive = test_blocks::member(r.doc(), sat, "Drive");
  r.edit(ops::setDeviceParam(r.doc(), drive, std::string(kValueParam), 0.9));
  const BlockSet preset = r.copy({sat}).blocks;
  r.edit(ops::setDeviceParam(r.doc(), drive, std::string(kValueParam), 0.1));
  r.edit(ops::renameDevice(r.doc(), sat, "Mine"));
  const WireId cable = r.edit(ops::connectDepthWire(r.doc(), r.store.ids(), lfo, "y", drive, std::string(kValueParam))).wires.at(0);
  const ops::Edit e = r.edit(ops::swapModule(r.doc(), r.store.ids(), sat, preset));
  for (const Command& c : std::get<Batch>(e.command.v).commands) CHECK(std::holds_alternative<SetDeviceParam>(c.v));
  CHECK(findDevice(r.doc(), drive).device->param(kValueParam)->value == 0.9);
  CHECK(findDevice(r.doc(), sat).device->name == "Mine");
  CHECK(r.chain(r.midi) == std::vector<std::string>{"Basic Synth", "Mine", "Utility"});
  const auto has = [&](WireId id) {
    return std::any_of(wiresOf(r.doc()).begin(), wiresOf(r.doc()).end(), [&](const Wire& w) { return w.id == id; });
  };
  CHECK(has(cable));
  // A preset whose circuit differs (a block more inside): rebuilt in place, the cable and the knob's id stay.
  auto extra = std::make_shared<Device>(*makeDevice(DeviceId{9000}, std::string(kValueDevice), DeviceKind::AudioEffect));
  extra->name = "Extra";
  extra->group = preset.devices.front()->id;
  BlockSet more = preset;
  more.devices.push_back(extra);
  r.edit(ops::swapModule(r.doc(), r.store.ids(), sat, more));
  CHECK(test_blocks::member(r.doc(), sat, "Extra").valid());
  CHECK(test_blocks::member(r.doc(), sat, "Drive") == drive);
  CHECK(has(cable));
  CHECK(r.chain(r.midi) == std::vector<std::string>{"Basic Synth", "Mine", "Utility"});
  // Another module's preset is refused.
  CHECK_FALSE(ops::swapModule(r.doc(), r.store.ids(), util, preset).ok());
  CHECK_FALSE(ops::swapModule(r.doc(), r.store.ids(), drive, preset).ok());
}

// ---- Racks in a row (AQ.7: racks.h "chains") ----------------------------------------------------------------------------

namespace {

// Two racks of two chains on the group track, the Utility `mid` between them.
struct Row : Rig {
  DeviceId a, b, mid, c, d;
  Row() {
    a = edit(ops::addRack(doc(), store.ids(), group, false)).devices.at(0);
    mid = test_blocks::addModule(store, group, "utility");
    c = edit(ops::addRack(doc(), store.ids(), group, false)).devices.at(0);
    b = edit(ops::addChain(doc(), store.ids(), a)).devices.at(0);
    d = edit(ops::addChain(doc(), store.ids(), c)).devices.at(0);
    REQUIRE(racks() == std::vector<size_t>{2, 2});
  }
  std::vector<RackInfo> found() const { return findRacks(doc(), track(group)); }
  // The racks' chain counts, by rack id.
  std::vector<size_t> racks() const {
    std::map<uint32_t, size_t> by;
    for (const RackInfo& r : found()) by[r.id.value] = r.chains.size();
    std::vector<size_t> out;
    for (const auto& [id, n] : by) out.push_back(n);
    return out;
  }
  // The path as racks ("R" + chain count) and names.
  std::vector<std::string> row() const {
    std::vector<std::string> out;
    const MainPath path = mainPath(doc(), track(group));
    CHECK(path.complete);
    for (const Device* x : path.blocks) {
      const std::optional<RackInfo> r = rackOfChain(doc(), track(group), x->id);
      out.push_back(r ? "R" + std::to_string(r->chains.size()) : x->name);
    }
    return out;
  }
  // The main cables from one of `from` to one of `to`.
  size_t cables(std::initializer_list<DeviceId> from, std::initializer_list<DeviceId> to) const {
    size_t n = 0;
    for (const Wire& w : wiresOf(doc()))
      n += w.mainLink() && std::find(from.begin(), from.end(), w.from) != from.end() && std::find(to.begin(), to.end(), w.to) != to.end();
    return n;
  }
};
using Names = std::vector<std::string>;

}  // namespace

TEST_CASE("racks in a row (AQ.7): two racks stay racks when nothing is left between them, and a device goes back in between") {
  Row r;
  CHECK(r.row() == Names{"R2", "Utility", "R2"});
  r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), nullptr, std::vector<DeviceId>{r.mid}));
  CHECK(r.row() == Names{"R2", "R2"});
  CHECK(r.cables({r.a, r.b}, {r.c, r.d}) == 4);  // every chain of the one into every chain of the next
  // A chain more on either side, one less.
  const DeviceId e = r.edit(ops::addChain(r.doc(), r.store.ids(), r.a)).devices.at(0);
  const DeviceId f = r.edit(ops::addChain(r.doc(), r.store.ids(), r.c)).devices.at(0);
  CHECK(r.row() == Names{"R3", "R3"});
  CHECK(r.cables({r.a, r.b, e}, {r.c, r.d, f}) == 9);
  r.edit(ops::deleteChains(r.doc(), r.store.ids(), std::vector<DeviceId>{r.b}));
  r.edit(ops::deleteChains(r.doc(), r.store.ids(), std::vector<DeviceId>{f}));
  CHECK(r.row() == Names{"R2", "R2"});
  // A device between them: the one feed of the second, the one sum of the first.
  r.edit(ops::addDevice(r.doc(), r.store.ids(), r.group, "module:saturator", DeviceKind::AudioEffect, 1));
  CHECK(r.row() == Names{"R2", "Saturator", "R2"});
  CHECK(r.cables({r.a, e}, {r.c, r.d}) == 0);
  REQUIRE(r.store.undo());
  CHECK(r.row() == Names{"R2", "R2"});
  // A third between the two, then the first deleted chain by chain: the next takes its feed.
  const DeviceId g = r.edit(ops::addRack(r.doc(), r.store.ids(), r.group, false, 1)).devices.at(0);
  r.edit(ops::addChain(r.doc(), r.store.ids(), g));
  CHECK(r.row() == Names{"R2", "R2", "R2"});
  r.edit(ops::deleteChains(r.doc(), r.store.ids(), std::vector<DeviceId>{r.a, e}));
  CHECK(r.row() == Names{"R2", "R2"});
  CHECK(rackOf(r.doc(), g)->chains.size() == 2);
}

TEST_CASE("racks in a row (AQ.7): a rack moves along the path whole, and to another track with its macros") {
  Row r;
  const DeviceId util = r.edit(ops::addToChain(r.doc(), r.store.ids(), r.a, "module:utility", DeviceKind::AudioEffect)).devices.at(0);
  r.edit(ops::mapMacro(r.doc(), r.store.ids(), r.a, 0, test_blocks::member(r.doc(), util, "Gain"), std::string(kValueParam)));
  const std::vector<std::string> whole = contents(r.copy(ops::rackBlocks(*rackOf(r.doc(), r.a))).blocks);
  // Behind the second rack, by either of its chains; back to the front.
  r.edit(ops::moveOnPath(r.doc(), r.store.ids(), nullptr, r.a, {}, 3));
  CHECK(r.row() == Names{"Utility", "R2", "R2"});
  CHECK(mainPath(r.doc(), r.track(r.group)).indexOf(r.a) == 2);
  r.edit(ops::moveOnPath(r.doc(), r.store.ids(), nullptr, r.b, {}, 0));
  CHECK(r.row() == Names{"R2", "Utility", "R2"});
  CHECK(ops::moveOnPath(r.doc(), r.store.ids(), nullptr, r.b, {}, 1)->empty());  // where it is
  // Onto the MIDI track, behind the synth.
  r.edit(ops::moveOnPath(r.doc(), r.store.ids(), nullptr, r.a, r.midi, kAppend));
  CHECK(r.row() == Names{"Utility", "R2"});
  const std::vector<RackInfo> there = findRacks(r.doc(), r.track(r.midi));
  REQUIRE(there.size() == 1);
  CHECK(there[0].chains.size() == 2);
  CHECK(there[0].mappings.size() == 1);
  CHECK(contents(r.copy(ops::rackBlocks(there[0])).blocks) == whole);
  CHECK(mainPath(r.doc(), r.track(r.midi)).blocks.size() == 2);
}

TEST_CASE("racks in a row (AQ.7): Ctrl+G takes a rack in whole, ungrouping gives it back with all that is in the chain") {
  Row r;
  const DeviceId util = r.edit(ops::addToChain(r.doc(), r.store.ids(), r.a, "module:utility", DeviceKind::AudioEffect)).devices.at(0);
  r.edit(ops::mapMacro(r.doc(), r.store.ids(), r.a, 0, test_blocks::member(r.doc(), util, "Gain"), std::string(kValueParam)));
  const std::vector<std::string> whole = contents(r.copy(ops::rackBlocks(*rackOf(r.doc(), r.a))).blocks);
  const DeviceId outer = r.edit(ops::groupDevices(r.doc(), r.store.ids(), std::vector<DeviceId>{r.a, r.mid})).devices.at(0);
  CHECK(r.row() == Names{"R1", "R2"});
  {
    const std::optional<RackInfo> in = rackOf(r.doc(), r.a);
    REQUIRE(in);
    CHECK(in->parent == outer);
    CHECK(in->chains.size() == 2);
    CHECK(contents(r.copy(ops::rackBlocks(*in)).blocks) == whole);
    const std::vector<const Device*> series = rackOf(r.doc(), outer)->findChain(outer)->devices;
    REQUIRE(series.size() == 2);
    CHECK(series[1]->id == r.mid);
  }
  // An LFO beside the devices in the chain, turning the Utility's Gain.
  const DeviceId lfo = test_blocks::addModule(r.store, r.group, "lfo", ops::kOffPath);
  r.edit(ops::setDeviceGroup(r.doc(), r.store.ids(), nullptr, lfo, outer));
  r.edit(ops::connectDepthWire(r.doc(), r.store.ids(), lfo, "y", test_blocks::member(r.doc(), r.mid, "Gain"), std::string(kValueParam)));
  const size_t wires = wiresOf(r.doc()).size();
  r.edit(ops::ungroupDevices(r.doc(), r.store.ids(), outer));
  CHECK(r.row() == Names{"R2", "Utility", "R2"});
  CHECK(contents(r.copy(ops::rackBlocks(*rackOf(r.doc(), r.a))).blocks) == whole);
  const DeviceLoc l = findDevice(r.doc(), lfo);
  REQUIRE(l.device != nullptr);
  CHECK_FALSE(l.device->group.valid());
  CHECK(wiresOf(r.doc()).size() < wires);  // (the chain's own cables, its mixer's)
  CHECK(std::any_of(wiresOf(r.doc()).begin(), wiresOf(r.doc()).end(), [&](const Wire& w) { return w.from == lfo && w.depth(); }));
  // The nested rack dragged out by its second chain, into the other rack's chain.
  const DeviceId again = r.edit(ops::groupDevices(r.doc(), r.store.ids(), std::vector<DeviceId>{r.a, r.mid})).devices.at(0);
  r.edit(ops::moveIntoChain(r.doc(), r.store.ids(), r.b, kAppend, r.c));
  const std::optional<RackInfo> in = rackOf(r.doc(), r.a);
  REQUIRE(in);
  CHECK(in->parent == r.c);
  CHECK(in->chains.size() == 2);
  REQUIRE(rackOf(r.doc(), again));
  CHECK(rackOf(r.doc(), again)->findChain(again)->devices.size() == 1);  // the Utility
}

TEST_CASE("racks (AQ.7): a track that records a chain or a device leaves the rack whole; the device can still go") {
  Row r;
  const TrackId rec = r.edit(ops::createTrack(r.doc(), r.store.ids(), TrackKind::Audio)).tracks.at(0);
  const auto from = [&](DeviceId d) {
    Wire w;
    w.from = d;
    r.edit(ops::setAudioFrom(r.doc(), r.store.ids(), rec, AudioFrom::output(w), &library()));
  };
  from(r.b);
  CHECK(r.racks() == std::vector<size_t>{2, 2});
  from(r.mid);
  r.edit(ops::moveOnPath(r.doc(), r.store.ids(), nullptr, r.mid, {}, 0));  // moved: still recorded
  CHECK(r.row() == Names{"Utility", "R2", "R2"});
  CHECK(audioFromOf(r.doc(), rec).start.from == r.mid);
  r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), nullptr, std::vector<DeviceId>{r.mid}));
  CHECK(r.row() == Names{"R2", "R2"});
  CHECK(audioFromOf(r.doc(), rec).kind == AudioFromKind::None);
}

TEST_CASE("groups (AQ.7): the last device taken out of a group's series leaves the signal through the group") {
  Rig r;
  const DeviceId util = test_blocks::addModule(r.store, r.group, "utility");
  const DeviceId sat = test_blocks::addModule(r.store, r.group, "saturator");
  r.edit(ops::groupInCircuit(r.store.current(), r.store.ids(), library(), std::vector<DeviceId>{util}));
  const DeviceId own = findDevice(r.doc(), util).device->group;
  REQUIRE(own.valid());
  const auto through = [&] {
    return std::any_of(wiresOf(r.doc()).begin(), wiresOf(r.doc()).end(), [&](const Wire& w) {
      return w.from == own && w.to == own && w.port == kGroupInPort && w.param == kGroupOutPort;
    });
  };
  CHECK_FALSE(through());
  r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), nullptr, std::vector<DeviceId>{util}));
  CHECK(through());
  const MainPath path = mainPath(r.doc(), r.track(r.group));
  REQUIRE(path.blocks.size() == 2);
  CHECK(path.blocks[0]->id == own);
  CHECK(path.blocks[1]->id == sat);
}

namespace {
// Whether the track's notes reach `d`'s main input.
bool fedNotes(const Project& p, TrackId t, DeviceId d) {
  return std::any_of(wiresOf(p).begin(), wiresOf(p).end(),
                     [&](const Wire& w) { return w.noteSource == t && !w.toMixer() && w.to == d && w.param.empty(); });
}
}  // namespace

TEST_CASE("racks (AU.8b): an empty Instrument Rack stands where the instrument stood, before the effects, wherever it is moved") {
  Rig r;
  const DeviceId util = test_blocks::addModule(r.store, r.midi, "utility");
  test_blocks::addModule(r.store, r.midi, "saturator");
  using Names = std::vector<std::string>;
  REQUIRE(r.chain(r.midi) == Names{"Basic Synth", "Utility", "Saturator"});
  const DeviceId rack = r.edit(ops::addRack(r.doc(), r.store.ids(), r.midi, true)).devices.at(0);
  const Names with{"Chain 1", "Utility", "Saturator"};
  CHECK(r.chain(r.midi) == with);
  CHECK(mainPath(r.doc(), r.track(r.midi)).complete);
  CHECK_FALSE(fedNotes(r.doc(), r.midi, util));
  REQUIRE(rackOf(r.doc(), rack));
  CHECK(rackOf(r.doc(), rack)->instrument);
  CHECK(rackOf(r.doc(), rack)->chains.at(0).devices.empty());
  REQUIRE(r.store.undo());
  CHECK(r.chain(r.midi) == Names{"Basic Synth", "Utility", "Saturator"});
  REQUIRE(r.store.redo());
  CHECK(r.chain(r.midi) == with);
  // Dragged behind the Utility: the notes are no audio for the effects; it stays before them, as an instrument does.
  r.edit(ops::moveOnPath(r.doc(), r.store.ids(), nullptr, rack, {}, 2));
  CHECK_FALSE(fedNotes(r.doc(), r.midi, util));
  CHECK(r.chain(r.midi) == with);
  // An instrument goes into it, the effects behind it as they were.
  const DeviceId op = r.edit(ops::addToChain(r.doc(), r.store.ids(), rack, "module:operator", DeviceKind::Instrument)).devices.at(0);
  CHECK(r.chain(r.midi) == with);
  REQUIRE(rackOf(r.doc(), rack)->chains.at(0).devices.size() == 1);
  CHECK(rackOf(r.doc(), rack)->chains.at(0).devices.at(0)->id == op);
}

TEST_CASE("racks (AU.8b): effects in an Instrument Rack's chain without an instrument are its devices; an instrument goes in front of them") {
  Rig r;
  const DeviceId rack = r.edit(ops::addRack(r.doc(), r.store.ids(), r.midi, true)).devices.at(0);
  const DeviceId other = r.edit(ops::addChain(r.doc(), r.store.ids(), rack)).devices.at(0);
  const auto add = [&](DeviceId chain, const char* item, DeviceKind kind, uint32_t index) {
    return r.edit(ops::addToChain(r.doc(), r.store.ids(), chain, item, kind, index)).devices.at(0);
  };
  // (raw ids: a failure prints them)
  using Raw = std::vector<uint32_t>;
  const auto text = [](const Raw& ids) {
    std::string s;
    for (const uint32_t x : ids) s += std::to_string(x) + " ";
    return s;
  };
  const auto in = [&](DeviceId chain) {
    const std::optional<RackInfo> k = rackOf(r.doc(), rack);
    REQUIRE(k);
    REQUIRE(k->findChain(chain) != nullptr);
    Raw out;
    for (const Device* d : k->findChain(chain)->devices) out.push_back(d->id.value);
    return text(out);
  };
  const auto cabled = [&](DeviceId from, std::string_view port, DeviceId to) {
    const auto& ws = wiresOf(r.doc());
    return std::any_of(ws.begin(), ws.end(), [&](const Wire& w) {
      return w.from == from && w.port == port && !w.toMixer() && w.to == to && w.param == kMainPort;
    });
  };
  const DeviceId op = add(other, "module:operator", DeviceKind::Instrument, kAppend);
  const DeviceId util = add(rack, "module:utility", DeviceKind::AudioEffect, kAppend);
  CHECK(in(rack) == text({util.value}));
  const DeviceId sat = add(rack, "module:saturator", DeviceKind::AudioEffect, 0);
  CHECK(in(rack) == text({sat.value, util.value}));
  CHECK(cabled(sat, kMainPort, util));
  CHECK_FALSE(cabled(rack, kGroupInPort, sat));  // the notes are no audio for them
  CHECK_FALSE(rackOf(r.doc(), rack)->voiceChains);
  SUBCASE("an instrument moved in") {
    r.edit(ops::moveIntoChain(r.doc(), r.store.ids(), op, kAppend, rack));
    const auto after = [&] {
      CHECK(in(rack) == text({op.value, sat.value, util.value}));
      CHECK(in(other) == text({}));
      CHECK(cabled(rack, kGroupInPort, op));
      CHECK(cabled(op, kMainPort, sat));
      CHECK(cabled(sat, kMainPort, util));
      CHECK_FALSE(rackOf(r.doc(), rack)->voiceChains);
    };
    after();
    REQUIRE(r.store.undo());
    CHECK(in(rack) == text({sat.value, util.value}));
    CHECK(in(other) == text({op.value}));
    REQUIRE(r.store.redo());
    after();
  }
  SUBCASE("the rack ungrouped: the notes still do not reach them") {
    r.edit(ops::deleteChains(r.doc(), r.store.ids(), std::vector<DeviceId>{other}));
    r.edit(ops::ungroupDevices(r.doc(), r.store.ids(), rack));
    CHECK_FALSE(rackOf(r.doc(), rack));
    CHECK(cabled(sat, kMainPort, util));
    CHECK_FALSE(fedNotes(r.doc(), r.midi, sat));
  }
}

namespace {
// An Instrument Rack with two chains on the MIDI track; what a chain holds and its cables, as raw ids (a failure prints them).
struct TwoChains : Rig {
  DeviceId rack, other;
  TwoChains() {
    rack = edit(ops::addRack(doc(), store.ids(), midi, true)).devices.at(0);
    other = edit(ops::addChain(doc(), store.ids(), rack)).devices.at(0);
  }
  DeviceId add(DeviceId chain, const char* item, DeviceKind kind = DeviceKind::AudioEffect) {
    return edit(ops::addToChain(doc(), store.ids(), chain, item, kind)).devices.at(0);
  }
  static std::string text(std::initializer_list<DeviceId> ids) {
    std::string s;
    for (const DeviceId x : ids) s += std::to_string(x.value) + " ";
    return s;
  }
  std::string in(DeviceId chain) const {
    const std::optional<RackInfo> k = rackOf(doc(), chain);
    REQUIRE(k);
    std::string s;
    for (const Device* d : k->findChain(chain)->devices) s += std::to_string(d->id.value) + " ";
    return s;
  }
  bool cabled(DeviceId from, std::string_view port, DeviceId to) const {
    const auto& ws = wiresOf(doc());
    return std::any_of(ws.begin(), ws.end(), [&](const Wire& w) {
      return w.from == from && w.port == port && !w.toMixer() && w.to == to && w.param == kMainPort;
    });
  }
  // Nothing in `chain` reads its In (a rack's chain with no instrument).
  bool waits(DeviceId chain) const {
    const auto& ws = wiresOf(doc());
    return std::none_of(ws.begin(), ws.end(), [&](const Wire& w) { return w.from == chain && w.port == kGroupInPort; });
  }
};
}  // namespace

TEST_CASE("racks (AU.8b): the instrument leaves a chain: the effects behind it wait for the next one, without the notes") {
  TwoChains r;
  const DeviceId op = r.add(r.rack, "module:operator", DeviceKind::Instrument);
  const DeviceId util = r.add(r.rack, "module:utility"), sat = r.add(r.rack, "module:saturator");
  REQUIRE(r.in(r.rack) == r.text({op, util, sat}));
  REQUIRE(r.cabled(r.rack, kGroupInPort, op));
  DeviceId first = util;  // of what is left
  SUBCASE("deleted") { r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), &library(), std::vector<DeviceId>{op})); }
  SUBCASE("deleted with the effect behind it") {
    r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), &library(), std::vector<DeviceId>{op, util}));
    first = sat;
  }
  SUBCASE("deleted after the effect behind it") {
    r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), &library(), std::vector<DeviceId>{util, op}));
    first = sat;
  }
  SUBCASE("deleted, key and velocity zones on the chain") {
    r.edit(ops::setChainZone(r.doc(), r.store.ids(), r.rack, ZoneKind::Key, Zone{100.0, 100.0, 1000.0, 1000.0}));
    r.edit(ops::setChainZone(r.doc(), r.store.ids(), r.rack, ZoneKind::Velocity, Zone{0.0, 0.0, 100.0, 110.0}));
    r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), &library(), std::vector<DeviceId>{op}));
  }
  SUBCASE("moved to the other chain") {
    r.edit(ops::moveIntoChain(r.doc(), r.store.ids(), op, kAppend, r.other));
    CHECK(r.in(r.other) == r.text({op}));
  }
  SUBCASE("moved out to the path") { r.edit(ops::moveOnPath(r.doc(), r.store.ids(), &library(), op, {}, kAppend)); }
  const std::string left = first == util ? r.text({util, sat}) : r.text({sat});
  const auto waiting = [&] {
    CHECK(r.in(r.rack) == left);
    CHECK(r.waits(r.rack));
    CHECK_FALSE(rackOf(r.doc(), r.rack)->findChain(r.rack)->fed);
    CHECK_FALSE(rackOf(r.doc(), r.rack)->voiceChains);
  };
  waiting();
  REQUIRE(r.store.undo());
  CHECK(r.in(r.rack).starts_with(r.text({op})));
  CHECK(r.cabled(r.rack, kGroupInPort, op));
  REQUIRE(r.store.redo());
  waiting();
  // The next instrument goes in front of them and replaces nothing.
  const DeviceId next = r.add(r.rack, "module:operator", DeviceKind::Instrument);
  CHECK(r.in(r.rack) == r.text({next}) + left);
  CHECK(r.cabled(r.rack, kGroupInPort, next));
  CHECK_FALSE(r.cabled(r.rack, kGroupInPort, first));
  REQUIRE(r.store.undo());
  waiting();
}

TEST_CASE("racks: an instrument moved or pasted into a chain that has one takes its place, also when a stage is several blocks side by side") {
  TwoChains r;
  const DeviceId op = r.add(r.rack, "module:operator", DeviceKind::Instrument);
  const DeviceId second = r.add(r.other, "module:operator", DeviceKind::Instrument);
  // `came`, from chain `from`, takes the place of `gone` in chain `to` (two: the chains of a rack).
  DeviceId from = r.other, to = r.rack;
  std::vector<DeviceId> gone{op}, came{second};
  bool pasted = false;
  // Both chains go into the chain `outer` of a rack around them; in the chain `beside` it a third instrument.
  DeviceId outer, beside, third;
  const auto nest = [&] {
    outer = r.edit(ops::groupDevices(r.doc(), r.store.ids(), std::vector<DeviceId>{r.rack})).devices.at(0);
    beside = r.edit(ops::addChain(r.doc(), r.store.ids(), outer)).devices.at(0);
    third = r.add(beside, "module:operator", DeviceKind::Instrument);
    REQUIRE(r.cabled(outer, kGroupInPort, r.rack));
    REQUIRE(r.cabled(outer, kGroupInPort, r.other));
  };
  SUBCASE("moved") {}
  SUBCASE("pasted") { pasted = true; }
  SUBCASE("moved in the place of two") {
    nest();
    from = beside, to = outer;
    came = {third}, gone = {r.rack, r.other};
  }
  SUBCASE("two moved in") {
    nest();
    from = outer, to = beside;
    came = {r.rack, r.other}, gone = {third};
  }
  const DeviceId util = r.add(to, "module:utility");
  const std::string before = r.in(to), left = r.in(from);
  REQUIRE(before == r.text({gone.front(), util}));
  if (pasted) came = r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.midi, r.copy({second}), kAppend, to)).devices;
  else r.edit(ops::moveIntoChain(r.doc(), r.store.ids(), came.front(), kAppend, to));
  const auto after = [&] {
    for (const DeviceId d : gone) CHECK(findDevice(r.doc(), d).device == nullptr);
    CHECK(r.in(to) == r.text({came.front(), util}));
    for (const DeviceId d : came) {
      CHECK(r.cabled(to, kGroupInPort, d));
      CHECK(r.cabled(d, kMainPort, util));
    }
    CHECK(r.in(from) == (pasted ? left : std::string()));
  };
  after();
  REQUIRE(r.store.undo());
  CHECK(r.in(to) == before);
  CHECK(r.in(from) == left);
  for (const DeviceId d : gone) {
    CHECK(r.cabled(to, kGroupInPort, d));
    CHECK(r.cabled(d, kMainPort, util));
  }
  REQUIRE(r.store.redo());
  after();
}

TEST_CASE("racks (AU.8b): a synth cabled by hand in a chain keeps its pitch when an Envelope before it goes") {
  TwoChains r;
  const DeviceId op = r.add(r.rack, "module:operator", DeviceKind::Instrument);
  const auto first = [&](const char* module) {  // a block right behind the chain's In
    const DeviceId x = test_blocks::addModule(r.store, r.midi, module, ops::kOffPath);
    WireId in;
    for (const Wire& w : wiresOf(r.doc()))
      if (w.from == r.rack && w.port == kGroupInPort) in = w.id;
    r.edit(ops::spliceIntoWire(r.doc(), r.store.ids(), &library(), x, in));
    REQUIRE(r.cabled(r.rack, kGroupInPort, x));
    return x;
  };
  const DeviceId osc = first("phase_acc"), math = first("math"), env = first("envelope");
  REQUIRE(r.in(r.rack) == r.text({env, math, osc, op}));
  r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), &library(), std::vector<DeviceId>{env}));
  CHECK(r.cabled(r.rack, kGroupInPort, math));
  CHECK(r.in(r.rack) == r.text({math, osc, op}));
  REQUIRE(r.store.undo());
  CHECK(r.cabled(r.rack, kGroupInPort, env));
  REQUIRE(r.store.redo());
  CHECK(r.cabled(r.rack, kGroupInPort, math));
}

TEST_CASE("racks (AU.8b): a rack of two chains in a chain stays whole: without an instrument there, and when the chain is laid again") {
  TwoChains r;
  const DeviceId a = r.edit(ops::addRack(r.doc(), r.store.ids(), r.midi, false)).devices.at(0);
  const DeviceId b = r.edit(ops::addChain(r.doc(), r.store.ids(), a)).devices.at(0);
  const auto whole = [&] {
    const std::optional<RackInfo> k = rackOf(r.doc(), a);
    REQUIRE(k);
    CHECK_FALSE(k->instrument);
    CHECK(k->chains.size() == 2);
    CHECK(k->findChain(b) != nullptr);
    CHECK(k->parent == r.rack);
  };
  const auto fedBy = [&](DeviceId from) {
    CHECK(r.cabled(from, kMainPort, a));
    CHECK(r.cabled(from, kMainPort, b));
  };
  SUBCASE("into a chain without an instrument") {
    r.edit(ops::moveIntoChain(r.doc(), r.store.ids(), a, kAppend, r.rack));
    whole();
    CHECK(r.in(r.rack) == r.text({a}));
    CHECK(r.waits(r.rack));
    const DeviceId op = r.add(r.rack, "module:operator", DeviceKind::Instrument);
    whole();
    CHECK(r.in(r.rack) == r.text({op, a}));
    fedBy(op);
    REQUIRE(r.store.undo());
    whole();
    CHECK(r.in(r.rack) == r.text({a}));
    REQUIRE(r.store.redo());
    whole();
    fedBy(op);
    r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), &library(), std::vector<DeviceId>{op}));  // and it waits again
    whole();
    CHECK(r.in(r.rack) == r.text({a}));
    CHECK(r.waits(r.rack));
  }
  SUBCASE("behind an instrument, then an effect after it") {
    const DeviceId op = r.add(r.rack, "module:operator", DeviceKind::Instrument);
    r.edit(ops::moveIntoChain(r.doc(), r.store.ids(), a, kAppend, r.rack));
    whole();
    fedBy(op);
    const DeviceId util = r.add(r.rack, "module:utility");
    whole();
    CHECK(r.in(r.rack) == r.text({op, a, util}));
    fedBy(op);
    CHECK(r.cabled(a, kMainPort, util));
    CHECK(r.cabled(b, kMainPort, util));
  }
  SUBCASE("beside a zone that is taken away again") {
    const DeviceId op = r.add(r.rack, "module:operator", DeviceKind::Instrument);
    r.edit(ops::moveIntoChain(r.doc(), r.store.ids(), a, kAppend, r.rack));
    const auto inPlace = [&] {
      whole();
      CHECK(r.in(r.rack) == r.text({op, a}));
      fedBy(op);
      const DeviceId mixer = rackOf(r.doc(), r.rack)->findChain(r.rack)->mixer;
      REQUIRE(mixer.valid());
      CHECK(r.cabled(a, kMainPort, mixer));
      CHECK(r.cabled(b, kMainPort, mixer));
    };
    inPlace();
    ZoneKind kind = ZoneKind::Key;
    Zone zone{100.0, 100.0, 1000.0, 1000.0};
    bool unit = false;  // taken away by the key unit
    SUBCASE("key") {}
    SUBCASE("key, by the unit") { unit = true; }
    SUBCASE("velocity") { kind = ZoneKind::Velocity, zone = Zone{0.0, 0.0, 100.0, 110.0}; }
    SUBCASE("select") { kind = ZoneKind::Select, zone = Zone{0.0, 0.0, 10.0, 10.0}; }
    r.edit(ops::setChainZone(r.doc(), r.store.ids(), r.rack, kind, zone));
    whole();
    const DeviceId zg = rackOf(r.doc(), r.rack)->findChain(r.rack)->zoneGroup(kind);
    REQUIRE(zg.valid());
    if (unit) r.edit(ops::setKeyZoneUnit(r.doc(), r.store.ids(), r.rack, KeyZoneUnit::Degree));
    else r.edit(ops::setChainZone(r.doc(), r.store.ids(), r.rack, kind, fullZone(kind, KeyZoneUnit::Hz)));
    CHECK(findDevice(r.doc(), zg).device == nullptr);
    inPlace();
    REQUIRE(r.store.undo());
    whole();
    CHECK(findDevice(r.doc(), zg).device != nullptr);
    REQUIRE(r.store.redo());
    inPlace();
  }
}

TEST_CASE("racks (AU.8b): an Audio Effect Rack passes its In on: on a MIDI track it goes behind the instrument as before") {
  Rig r;
  test_blocks::addModule(r.store, r.midi, "utility");
  const DeviceId rack = r.edit(ops::addRack(r.doc(), r.store.ids(), r.midi, false, 1)).devices.at(0);
  using Names = std::vector<std::string>;
  CHECK(r.chain(r.midi) == Names{"Basic Synth", "Chain 1", "Utility"});
  r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), nullptr, std::vector<DeviceId>{rack}));
  CHECK(r.chain(r.midi) == Names{"Basic Synth", "Utility"});
}

TEST_CASE("device sets (AU.8b): an effect pasted or loaded from a preset where the instrument is gone goes where Add puts it") {
  Rig r;
  const DeviceId util = test_blocks::addModule(r.store, r.midi, "utility");
  const DeviceId sat = test_blocks::addModule(r.store, r.midi, "saturator");
  const DeviceSet copy = r.copy({sat});
  auto blocks = ops::copyBlocks(r.doc(), std::vector<DeviceId>{sat});
  REQUIRE(blocks.ok());
  const Result<std::string> text = serializeGroupPreset(*blocks, "Warm");
  REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
  Result<PresetFile> file = parsePreset(*text, "Warm.pqpreset");
  REQUIRE_MESSAGE(file.ok(), (file.ok() ? std::string() : file.error().message));
  const DeviceSet preset = ops::deviceSetOf(std::move(file->blocks));
  REQUIRE(preset.places.size() == 1);
  r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), nullptr, std::vector<DeviceId>{sat}));  // (the Utility reaches the mixer)
  const auto feedsUtility = [&] {
    return std::any_of(wiresOf(r.doc()).begin(), wiresOf(r.doc()).end(),
                       [&](const Wire& w) { return !w.toMixer() && w.to == util && w.param.empty(); });
  };
  // A path that ends before the mixer, where the Utility, without an input, still reaches it.
  bool ended = false;
  SUBCASE("no path") {}
  SUBCASE("a path that ends at a note device") {
    ended = true;
    r.edit(ops::addDevice(r.doc(), r.store.ids(), r.midi, noteDevicePatch("arpeggiator"), DeviceKind::AudioEffect, 0));
  }
  r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), nullptr, std::vector<DeviceId>{r.onPath(r.midi, ended ? 1 : 0)}));
  REQUIRE(r.chain(r.midi).size() == (ended ? 1u : 0u));
  REQUIRE_FALSE(feedsUtility());
  const std::vector<std::string> before = r.chain(r.midi);
  test_blocks::addModule(r.store, r.midi, "saturator");
  const std::vector<std::string> added = r.chain(r.midi);
  CHECK(added.size() == before.size() + 1);
  CHECK_FALSE(feedsUtility());
  REQUIRE(r.store.undo());
  for (const DeviceSet* set : {&copy, &preset}) {
    CAPTURE(set == &preset);
    r.edit(ops::pasteDevices(r.doc(), r.store.ids(), r.midi, *set));
    CHECK(r.chain(r.midi) == added);
    CHECK_FALSE(feedsUtility());
    REQUIRE(r.store.undo());
    CHECK(r.chain(r.midi) == before);
    REQUIRE(r.store.redo());
    CHECK(r.chain(r.midi) == added);
    REQUIRE(r.store.undo());
  }
}

TEST_CASE("racks (AU.8b): a group around an empty Instrument Rack stands for an instrument too; the notes are no audio behind it") {
  Rig r;
  const DeviceId util = test_blocks::addModule(r.store, r.midi, "utility");
  const DeviceId rack = r.edit(ops::addRack(r.doc(), r.store.ids(), r.midi, true)).devices.at(0);
  const DeviceId outer = r.edit(ops::groupDevices(r.doc(), r.store.ids(), std::vector<DeviceId>{rack})).devices.at(0);
  REQUIRE(findDevice(r.doc(), rack).device->group == outer);
  const auto path = [&] {
    std::vector<DeviceId> out;
    for (const Device* d : mainPath(r.doc(), r.track(r.midi)).blocks) out.push_back(d->id);
    return out;
  };
  using Ids = std::vector<DeviceId>;
  CHECK(path() == Ids{outer, util});
  r.edit(ops::moveOnPath(r.doc(), r.store.ids(), nullptr, outer, {}, 2));
  CHECK(path() == Ids{outer, util});
  CHECK_FALSE(fedNotes(r.doc(), r.midi, util));
  r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), nullptr, Ids{outer}));
  CHECK_FALSE(fedNotes(r.doc(), r.midi, util));
  // The next instrument goes before the effect left.
  const DeviceId op = test_blocks::addModule(r.store, r.midi, "operator", 0);
  CHECK(path() == Ids{op, util});
  REQUIRE(r.store.undo());
  REQUIRE(r.store.undo());
  CHECK(path() == Ids{outer, util});
  REQUIRE(r.store.redo());
  CHECK_FALSE(fedNotes(r.doc(), r.midi, util));
}

TEST_CASE("racks (AU.8b): the instrument before an empty Instrument Rack goes: the rack gets the notes, a group with its own sound does not") {
  Rig r;
  const DeviceId util = test_blocks::addModule(r.store, r.midi, "utility");
  using Ids = std::vector<DeviceId>;
  const auto path = [&] {
    Ids out;
    for (const Device* d : mainPath(r.doc(), r.track(r.midi)).blocks) out.push_back(d->id);
    return out;
  };
  SUBCASE("an empty rack") {
    const DeviceId rack = r.edit(ops::addRack(r.doc(), r.store.ids(), r.midi, true)).devices.at(0);
    PluginRef ref;
    ref.format = "vst3";
    ref.uid = std::string(32, 'A');
    ref.name = "Ada";
    ref.mainIn = ref.mainOut = 2;
    ref.noteIn = 1;
    Device d = makePluginDevice(std::move(ref), true);
    d.id = r.store.ids().device();
    const DeviceId plugin = d.id;
    REQUIRE(r.store.dispatch(AddDevice{r.midi, std::make_shared<const Device>(std::move(d)), kAppend}).ok());
    r.edit(ops::insertOnPath(r.doc(), r.store.ids(), plugin, 0));
    REQUIRE(path() == Ids{plugin, rack, util});
    r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), &library(), Ids{plugin}));
    CHECK(path() == Ids{rack, util});
    CHECK(fedNotes(r.doc(), r.midi, rack));
    REQUIRE(r.store.undo());
    CHECK(path() == Ids{plugin, rack, util});
    REQUIRE(r.store.redo());
    CHECK(path() == Ids{rack, util});
  }
  SUBCASE("a group whose In nothing reads") {
    std::vector<WireId> reads;
    for (const Wire& w : wiresOf(r.doc()))
      if (w.from == util && w.port == kGroupInPort) reads.push_back(w.id);
    REQUIRE_FALSE(reads.empty());
    for (const WireId w : reads) REQUIRE(r.store.dispatch(RemoveWire{w}).ok());
    DeviceId block = util;  // what stands behind the instrument
    SUBCASE("on the path") {}
    SUBCASE("in an Audio Effect Rack") {
      block = r.edit(ops::groupDevices(r.doc(), r.store.ids(), Ids{util})).devices.at(0);
      REQUIRE(rackOf(r.doc(), block));
      REQUIRE_FALSE(rackOf(r.doc(), block)->instrument);
    }
    REQUIRE(path().size() == 2);
    REQUIRE(path()[1] == block);
    r.edit(ops::dissolveDevices(r.doc(), r.store.ids(), &library(), Ids{r.onPath(r.midi, 0)}));
    CHECK_FALSE(fedNotes(r.doc(), r.midi, block));
    CHECK_FALSE(fedNotes(r.doc(), r.midi, util));
  }
}
