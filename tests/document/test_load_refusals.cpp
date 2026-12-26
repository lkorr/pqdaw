// AQ.4: a project that saves also loads.
//   1. Edits that left something behind the loader refuses, so that the project saved and never opened again: each is made
//      here, then saved and loaded (chain links of a dissolved group, a mapping whose send or groove went, a knob curve on
//      a plugin), and every setter over every kind of block.
//   2. What is refused all the same costs that item and not the project: LoadOptions::repairs, checked against the project
//      without the item, against several faults at once, and over mutated files (whatever a repair returns passes the
//      strict reader).

#include <doctest/doctest.h>

#include <algorithm>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "pq/document/edit_automation.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/document/modules.h"
#include "pq/document/note_devices.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/racks.h"
#include "pq/document/serialize.h"
#include "project_gen.h"

using namespace pq::doc;
using doctest_fixture::deviceLibrary;
using nlohmann::json;

namespace {

struct Doc {
  DocumentStore store;
  Doc() { store.setDeviceLibrary(&deviceLibrary()); }
  const Project& p() const { return *store.current(); }
  IdSource& ids() { return store.ids(); }
  ops::Edit run(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const pq::Status s = store.dispatch(e->command);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
    return *e;
  }
  TrackId track(TrackKind k) { return run(ops::createTrack(p(), ids(), k)).tracks.at(0); }
  DeviceId add(TrackId t, std::string patch, uint32_t slot = kAppend) {
    return run(ops::addDevice(p(), ids(), t, std::move(patch), DeviceKind::AudioEffect, slot)).devices.at(0);
  }
  DeviceId plugin(TrackId t) {
    PluginRef r;
    r.format = "vst3";
    r.uid = "0123456789ABCDEF0123456789ABCDEF";
    r.name = "Gain";
    r.path = "C:/VST3/Gain.vst3";
    r.mainIn = r.mainOut = 2;
    PluginParamRef x;
    x.id = 1;
    x.name = "Gain";
    r.params.push_back(x);
    return run(ops::addPluginDevice(p(), ids(), t, r, false)).devices.at(0);
  }
};

// Saves, loads strictly, compares.
void requireRoundTrip(const DocumentStore& store) {
  auto text = serializeProject(*store.current(), store.view());
  REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
  auto loaded = parseProject(*text);
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  REQUIRE(*loaded->project == *store.current());
}
size_t chainLinks(const Project& p) {
  const WireList& w = wiresOf(p);
  return static_cast<size_t>(std::count_if(w.begin(), w.end(), [](const Wire& x) { return x.chain; }));
}

}  // namespace

// ---- 1. Edits ------------------------------------------------------------------------------------------------------------

TEST_CASE("AQ.4: ungrouping devices in the Device view leaves a project that loads") {
  Doc d;
  const TrackId t = d.track(TrackKind::Audio);
  const DeviceId abc[3] = {d.add(t, "module:saturator"), d.add(t, "module:utility"), d.add(t, "module:saturator")};
  const size_t links = chainLinks(d.p());
  const Snapshot before = d.store.current();
  const DeviceId rack = d.run(ops::groupDevices(d.p(), d.ids(), abc)).devices.at(0);
  CHECK(chainLinks(d.p()) > links);
  requireRoundTrip(d.store);
  d.run(ops::ungroupDevices(d.p(), d.ids(), rack));
  CHECK(chainLinks(d.p()) == links);  // was: a -> b and b -> c kept the flag, and the loader refused the project
  requireRoundTrip(d.store);
  const MainPath path = mainPath(d.p(), *findTrackPtr(d.p(), t));
  REQUIRE(path.blocks.size() == 3);
  for (size_t i = 0; i < 3; ++i) CHECK(path.blocks[i]->id == abc[i]);
  REQUIRE(d.store.undo());
  REQUIRE(d.store.undo());
  CHECK(*d.store.current() == *before);
}

TEST_CASE("AQ.4: ungrouping a group beside the main path leaves a project that loads") {
  Doc d;
  const TrackId t = d.track(TrackKind::Audio);
  const DeviceId a = d.add(t, "module:saturator"), b = d.add(t, "module:utility"), c = d.add(t, "module:saturator"),
                 e = d.add(t, "module:utility");
  const size_t links = chainLinks(d.p());
  const DeviceId bc[2] = {b, c};
  const DeviceId g = d.run(ops::groupInCircuit(d.store.current(), d.ids(), deviceLibrary(), bc)).devices.at(0);
  d.run(ops::takeOffPath(d.p(), d.ids(), &deviceLibrary(), std::span<const DeviceId>(&g, 1)));
  d.run(ops::connectWire(d.p(), d.ids(), a, "", g, ""));  // in parallel with a -> e
  d.run(ops::connectWire(d.p(), d.ids(), g, "", e, ""));
  REQUIRE_FALSE(mainPath(d.p(), *findTrackPtr(d.p(), t)).contains(g));
  requireRoundTrip(d.store);
  d.run(ops::ungroupInCircuit(d.store.current(), d.ids(), deviceLibrary(), g));
  CHECK(findDevice(d.p(), g).device == nullptr);
  CHECK(chainLinks(d.p()) == links);
  requireRoundTrip(d.store);
}

TEST_CASE("AQ.4: a group's first block can go out while another block reads the group's In; a series' blocks can be pasted alone") {
  Doc d;
  const TrackId t = d.track(TrackKind::Audio);
  const DeviceId pre = d.add(t, "module:utility"), a = d.add(t, "module:saturator"), b = d.add(t, "module:utility");
  const DeviceId ab[2] = {a, b};
  const DeviceId g = d.run(ops::groupInCircuit(d.store.current(), d.ids(), deviceLibrary(), ab)).devices.at(0);
  const DeviceId other = d.add(t, "module:saturator", ops::kOffPath);
  d.run(ops::setDeviceGroup(d.p(), d.ids(), &deviceLibrary(), other, g));
  d.run(ops::connectWire(d.p(), d.ids(), g, std::string(kGroupInPort), other, ""));
  requireRoundTrip(d.store);
  SUBCASE("out of the group") {
    d.run(ops::setDeviceGroup(d.p(), d.ids(), &deviceLibrary(), a, DeviceId{}));  // was refused: "a chain link joins ..."
    CHECK_FALSE(findDevice(d.p(), a).device->group.valid());
    const WireList& w = wiresOf(d.p());
    CHECK(std::any_of(w.begin(), w.end(), [&](const Wire& x) { return x.from == pre && x.to == a && !x.chain; }));
    requireRoundTrip(d.store);
  }
  SUBCASE("a copy of the series without its group") {
    auto set = ops::copyBlocks(d.p(), ab);
    REQUIRE(set.ok());
    const auto ab1 = std::find_if(set->wires.begin(), set->wires.end(), [&](const Wire& x) { return x.from == a && x.to == b; });
    REQUIRE(ab1 != set->wires.end());
    CHECK_FALSE(ab1->chain);
    d.run(ops::pasteBlocks(d.p(), d.ids(), t, *set));  // was refused
    requireRoundTrip(d.store);
    d.run(ops::pasteBlocks(d.p(), d.ids(), t, *set, g));  // and into the group
    requireRoundTrip(d.store);
  }
  SUBCASE("a copy of the group keeps its series") {
    auto set = ops::copyBlocks(d.p(), std::span<const DeviceId>(&g, 1));
    REQUIRE(set.ok());
    CHECK(std::count_if(set->wires.begin(), set->wires.end(), [](const Wire& x) { return x.chain; }) == 3);  // In, a -> b, Out
    const size_t links = chainLinks(d.p());
    d.run(ops::pasteBlocks(d.p(), d.ids(), t, *set));
    CHECK(chainLinks(d.p()) == links + 3);
    requireRoundTrip(d.store);
  }
}

TEST_CASE("AQ.4: a mapped send at -inf stays mapped, moves again and loads; it goes with its return") {
  Doc d;
  const TrackId t = d.track(TrackKind::Audio), ret = d.track(TrackKind::Return);
  const ParamRef send = ParamRef::track(ParamKind::TrackSend, t, ret);
  REQUIRE(findTrackPtr(d.p(), t)->mixer.sends.empty());
  // A new track's sends are at -inf, not stored: one can be learned all the same.
  REQUIRE(d.store.dispatch(SetControlMapping{controlMappingFor(send, "", "", 0, ControlSourceKind::Cc, 7)}).ok());
  requireRoundTrip(d.store);
  REQUIRE(d.store.dispatch(SetSendLevel{t, ret, -12.0f}).ok());
  REQUIRE(d.store.dispatch(SetSendLevel{t, ret, kMinVolumeDb}).ok());  // the knob all the way down
  CHECK(findControlMapping(d.p(), send) != nullptr);
  requireRoundTrip(d.store);  // was: "the mapped param's owner was not found", the whole project refused
  const std::optional<Command> up = ops::paramValueCommand(d.p(), send, "", -20.0);  // was dead from there on
  REQUIRE(up.has_value());
  REQUIRE(d.store.dispatch(*up).ok());
  REQUIRE(findTrackPtr(d.p(), t)->mixer.sends.size() == 1);
  CHECK(findTrackPtr(d.p(), t)->mixer.sends.front().levelDb == -20.0f);
  d.run(ops::deleteTracks(d.p(), std::span<const TrackId>(&ret, 1)));
  CHECK(findControlMapping(d.p(), send) == nullptr);
  requireRoundTrip(d.store);
  REQUIRE(d.store.undo());
  CHECK(findControlMapping(d.p(), send) != nullptr);
  // Not a send: a return's own, a track that is no return.
  CHECK_FALSE(paramTargetExists(d.p(), ParamRef::track(ParamKind::TrackSend, ret, ret)));
  CHECK_FALSE(paramTargetExists(d.p(), ParamRef::track(ParamKind::TrackSend, ret, t)));
}

TEST_CASE("AQ.4: a mapped groove knob outlives the groove's last section and goes with the groove") {
  Doc d;
  GrooveSlot slot;
  slot.id = d.ids().groove();
  slot.name = "Swing";
  slot.sections = {GrooveSection{{0, 4 * pq::kPpq}, GrooveLayers{Groove{}, grooveSwing(grooveDivide(pq::kPpq, 2), 1.0 / 3.0)}}};
  REQUIRE(d.store.dispatch(AddGroove{slot}).ok());
  const ParamRef knob = ParamRef::groove(ParamKind::GrooveHardness, slot.id, GrooveLayer::Beat);
  REQUIRE(d.store.dispatch(SetControlMapping{controlMappingFor(knob, "", "", 0, ControlSourceKind::Cc, 7)}).ok());
  requireRoundTrip(d.store);
  slot.sections.clear();
  REQUIRE(d.store.dispatch(SetGroove{slot}).ok());
  CHECK(findControlMapping(d.p(), knob) != nullptr);
  requireRoundTrip(d.store);  // was refused
  REQUIRE(d.store.dispatch(RemoveGroove{slot.id}).ok());
  CHECK(findControlMapping(d.p(), knob) == nullptr);  // was kept: refused
  requireRoundTrip(d.store);
  REQUIRE(d.store.undo());  // one step brings both back
  CHECK(findGroove(d.p(), slot.id) != nullptr);
  CHECK(findControlMapping(d.p(), knob) != nullptr);
}

TEST_CASE("AQ.4: a knob curve is refused on a plugin and on a note device") {
  Doc d;
  const TrackId t = d.track(TrackKind::Midi);
  const DeviceId pl = d.plugin(t);
  const auto log = pq::dsp::curvePreset(pq::dsp::CurvePreset::Logarithmic, 0.0, 1.0);
  CHECK_FALSE(d.store.dispatch(SetParamCurve{pl, "p1", log, true}).ok());  // was taken, and the project did not load
  CHECK_FALSE(ops::setParamCurve(d.p(), deviceLibrary(), pl, "p1", log).ok());
  CHECK_FALSE(ops::setParamCurvePreset(d.p(), deviceLibrary(), pl, "p1", pq::dsp::CurvePreset::Logarithmic).ok());
  CHECK(d.store.dispatch(SetParamCurve{pl, "p1", std::nullopt, true}).ok());  // none to take away: nothing
  requireRoundTrip(d.store);
}

// Every setter of a block's own fields over every kind of block: what a command takes, the loader takes.
TEST_CASE("AQ.4: whatever a command stores on any kind of block loads again") {
  Doc d;
  const TrackId midi = d.track(TrackKind::Midi), audio = d.track(TrackKind::Audio);
  d.add(audio, "module:saturator");  // a group with a panel, value blocks, atoms and native engines inside
  d.add(audio, "atom:tanh", ops::kOffPath);
  d.plugin(audio);
  d.add(midi, "note:arpeggiator");
  d.run(ops::addMetaDevice(d.p(), d.ids(), audio, "wavetable"));
  requireRoundTrip(d.store);
  std::vector<DeviceId> blocks;
  forEachDevice(d.p(), [&](const Device& x, const Track&) { blocks.push_back(x.id); });
  static const char* const kNames[] = {"value", "gain", "p1", "p2", "rate", "voices", "mono", "bus", "x", "steps", "value__l1"};
  uint32_t taken = 0, refused = 0;
  const auto attempt = [&](const Command& c) {
    const Snapshot before = d.store.current();
    if (!d.store.dispatch(c).ok()) {
      ++refused;
      return;
    }
    if (d.store.current() == before) return;
    ++taken;
    requireRoundTrip(d.store);
    REQUIRE(d.store.undo());
  };
  for (const DeviceId b : blocks) {
    const Device& x = *findDevice(d.p(), b).device;
    INFO("block " << x.patch);
    for (const char* name : kNames) {
      INFO("name " << name);
      for (const double v : {0.25, 3.0, -1.0}) {
        attempt(SetDeviceParam{b, name, v});
        attempt(SetDeviceSetting{b, name, v});
        attempt(SetMetaParam{b, "", name, v});
        attempt(SetMetaSetting{b, "", name, v});
      }
      attempt(SetParamCurve{b, name, pq::dsp::curvePreset(pq::dsp::CurvePreset::Linear, 0.0, 1.0), true});
    }
    attempt(RenameDevice{b, "\"n\\ame\n"});
    attempt(SetDevicePreset{b, "\"n\\ame\n"});
    attempt(SetEditorSize{b, 400.0f, 300.0f});
    attempt(SetPluginParamConfigured{b, 1, true});
    attempt(SetDeviceActive{b, false});
    for (const DeviceId g : blocks) attempt(SetDeviceGroup{b, g});
    attempt(SetDeviceGroup{b, DeviceId{}});
    attempt(MoveDevice{b, midi, kAppend});
    attempt(MoveDevice{b, audio, 0});
  }
  MESSAGE(blocks.size() << " blocks: " << taken << " commands taken, " << refused << " refused");
  CHECK(taken > 100);
}

// ---- 2. The repair -------------------------------------------------------------------------------------------------------

namespace {

// A project with one of each record a repair may meet, as JSON.
const json& mixedDom() {
  static const json dom = [] {
    Doc d;
    const TrackId ret = d.track(TrackKind::Return), midi = d.track(TrackKind::Midi), audio = d.track(TrackKind::Audio);
    const DeviceId ab[2] = {d.add(audio, "module:saturator"), d.add(audio, "module:utility")};
    d.run(ops::groupInCircuit(d.store.current(), d.ids(), deviceLibrary(), ab));
    d.plugin(audio);
    REQUIRE(d.store.dispatch(SetSendLevel{audio, ret, -12.0f}).ok());
    REQUIRE(d.store.dispatch(SetControlMapping{controlMappingFor(ParamRef::track(ParamKind::TrackVolume, audio), "", "", 0,
                                                                 ControlSourceKind::Cc, 7)}).ok());
    AutomationLane lane;
    lane.id = d.ids().lane();
    lane.param = ParamRef::track(ParamKind::TrackPan, midi);
    lane.points = {Breakpoint{0, 0.5f, 0.0f, d.ids().breakpoint()}};
    REQUIRE(d.store.dispatch(AddAutomationLane{midi, std::make_shared<const AutomationLane>(lane)}).ok());
    std::vector<Note> notes;
    for (int i = 0; i < 4; ++i) notes.push_back(doctest_fixture::makeNote(d.ids(), i * pq::kPpq, i));
    REQUIRE(d.store.dispatch(AddClip{midi, doctest_fixture::makeClip(d.ids(), 0, 4 * pq::kPpq, notes)}).ok());
    requireRoundTrip(d.store);
    auto text = serializeProject(d.p(), d.store.view());
    REQUIRE(text.ok());
    return json::parse(*text);
  }();
  return dom;
}
json& trackNamed(json& d, const char* kind) {
  for (json& t : d["tracks"])
    if (t["kind"] == kind) return t;
  FAIL("no track of this kind");
  return d;
}
json& deviceWith(json& track, std::string_view patchPrefix) {
  for (json& x : track["devices"])
    if (x["patch"].get<std::string>().starts_with(patchPrefix)) return x;
  FAIL("no such device");
  return track;
}
size_t cableIndex(const json& d) {  // a cable into a block
  for (size_t i = 0; i < d["wires"].size(); ++i)
    if (d["wires"][i].contains("to")) return i;
  FAIL("no cable into a block");
  return 0;
}
size_t linkIndex(const json& d) {  // a chain link
  for (size_t i = 0; i < d["wires"].size(); ++i)
    if (d["wires"][i].contains("chain")) return i;
  FAIL("no chain link");
  return 0;
}

// `harm` makes the file one the strict reader refuses; repaired, it is the project of `expected`, and each of `says` is in
// a message of its own.
void expectRepair(const std::function<void(json&)>& harm, const std::function<void(json&)>& expected, std::vector<std::string> says) {
  json bad = mixedDom(), good = mixedDom();
  harm(bad);
  expected(good);
  const auto strict = parseProject(bad.dump(1));
  REQUIRE_FALSE(strict.ok());
  std::vector<std::string> notes;
  const auto r = parseProject(bad.dump(1), {.fileName = "p.pqd", .repairs = &notes});
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  std::string all;
  for (const std::string& n : notes) all += "\n  " + n;
  CHECK_MESSAGE(notes.size() == says.size(), all);
  for (const std::string& what : says) {  // (in whatever order the reader met them)
    const auto it = std::find_if(notes.begin(), notes.end(), [&](const std::string& n) { return n.find(what) != std::string::npos; });
    CHECK_MESSAGE(it != notes.end(), what << " in" << all);
    if (it != notes.end()) notes.erase(it);
  }
  const auto want = parseProject(good.dump(1));
  REQUIRE_MESSAGE(want.ok(), (want.ok() ? std::string() : want.error().message));
  CHECK(*r->project == *want->project);
}

}  // namespace

TEST_CASE("AQ.4: a repair leaves out the smallest thing that makes the project read") {
  const auto same = [](json&) {};
  SUBCASE("a chain link that is none: an ordinary cable") {
    expectRepair(
        [](json& d) {
          json& t = trackNamed(d, "audio");
          deviceWith(t, "plugin:");  // (there)
          json w = d["wires"][linkIndex(d)];
          for (json& x : t["devices"])  // its group's member steps out
            if (x["id"] == w["to"] && x.contains("group")) x.erase("group");
        },
        [](json& d) {
          json& t = trackNamed(d, "audio");
          const json member = d["wires"][linkIndex(d)]["to"];
          for (json& x : t["devices"])
            if (x["id"] == member) x.erase("group");
          for (json& w : d["wires"])
            if ((w.contains("to") && w["to"] == member) || (w.contains("from") && w["from"] == member)) w.erase("chain");
        },
        {"a cable's \"chain\" was left out", "a cable's \"chain\" was left out"});
  }
  SUBCASE("a cable to nowhere, twice the same cable") {
    const size_t cable = cableIndex(mixedDom());
    expectRepair([&](json& d) { d["wires"][cable]["to"] = 999999; }, [&](json& d) { d["wires"].erase(cable); },
                 {"a cable was left out ($.wires[" + std::to_string(cable) + "].to: no device"});
    expectRepair(
        [](json& d) {
          json w = d["wires"].back();
          w["id"] = 999999;
          d["wires"].push_back(w);
        },
        same, {"already wired"});
  }
  SUBCASE("a mapping of nothing, two of one param") {
    expectRepair([](json& d) { d["controlMappings"][0]["owner"] = 999999; }, [](json& d) { d.erase("controlMappings"); }, {"a MIDI mapping was left out"});
    expectRepair([](json& d) { d["controlMappings"].push_back(d["controlMappings"][0]); }, same, {"two mappings of one param"});
  }
  SUBCASE("a lane of nothing, a send to nowhere, an unknown output, a tuning that is gone") {
    expectRepair([](json& d) { trackNamed(d, "midi")["lanes"][0]["param"]["owner"] = 999999; },
                 [](json& d) { trackNamed(d, "midi").erase("lanes"); }, {"an automation lane was left out"});
    expectRepair([](json& d) { trackNamed(d, "audio")["mixer"]["sends"][0]["target"] = 999999; },
                 [](json& d) { trackNamed(d, "audio")["mixer"]["sends"] = json::array(); }, {"a send was left out"});
    expectRepair([](json& d) { trackNamed(d, "midi")["tuning"] = {{"main", 999999}}; }, same, {"a track's \"tuning\" was left out"});
    // The clip stays, with its notes.
    expectRepair([](json& d) { trackNamed(d, "midi")["clips"][0]["tuning"] = {{"main", 999999}}; }, same, {"a clip's \"tuning\" was left out"});
    expectRepair([](json& d) { d["defaultTuning"] = 999999; }, same, {"the project's \"defaultTuning\" was left out"});
  }
  SUBCASE("a curve on a plugin's knob: the curve goes, the plugin stays") {
    expectRepair(
        [](json& d) {
          json& t = trackNamed(d, "audio");
          json curves;
          for (json& x : t["devices"])  // any curve of the file's own, on the plugin
            if (x.contains("curves")) curves["p1"] = x["curves"].begin().value();
          REQUIRE_FALSE(curves.empty());
          deviceWith(t, "plugin:")["curves"] = curves;
        },
        same, {"a device's \"curves\" was left out"});
  }
  SUBCASE("a key this build does not know, a note out of range") {
    expectRepair([](json& d) { trackNamed(d, "midi")["sparkle"] = 3; }, same, {"\"sparkle\" was left out"});
    // A list of items under such a key goes whole (the groove sections a file of 2026-12-13 has in its timeline; a list
    // this build knows never does).
    expectRepair([](json& d) { d["timeline"]["grooveRegions"] = json::array({{{"start", 0}, {"end", 960}, {"target", 4}}}); }, same,
                 {"the project's \"grooveRegions\" was left out"});
    expectRepair([](json& d) { trackNamed(d, "midi")["clips"][0]["sparks"] = json::array({{{"id", 1}}, {{"id", 2}}}); }, same,
                 {"a clip's \"sparks\" was left out"});
    expectRepair([](json& d) { trackNamed(d, "midi")["clips"][0]["notes"][2]["velocity"] = 900; },
                 [](json& d) { trackNamed(d, "midi")["clips"][0]["notes"].erase(2); }, {"a note was left out"});
  }
  SUBCASE("several at once, each named") {
    const size_t cable = cableIndex(mixedDom());
    expectRepair(
        [&](json& d) {
          d["wires"][cable]["to"] = 999999;
          d["controlMappings"][0]["channel"] = 99;
          trackNamed(d, "midi")["sparkle"] = 3;
          trackNamed(d, "midi")["clips"][0]["notes"][0]["length"] = 0;
        },
        [&](json& d) {
          d["wires"].erase(cable);
          d.erase("controlMappings");
          trackNamed(d, "midi")["clips"][0]["notes"].erase(0);
        },
        {"\"sparkle\"", "a note was left out", "a cable was left out", "a MIDI mapping was left out"});
  }
}

TEST_CASE("AQ.4: what no left-out piece cures is refused as before, and a good file is read as it is") {
  std::vector<std::string> notes{"(untouched)"};
  const std::string text = mixedDom().dump(1);
  const auto good = parseProject(text, {.fileName = {}, .repairs = &notes});
  REQUIRE(good.ok());
  CHECK(notes == std::vector<std::string>{"(untouched)"});
  const auto refused = [&](const std::string& bad) {
    const auto strict = parseProject(bad), repaired = parseProject(bad, {.fileName = {}, .repairs = &notes});
    REQUIRE_FALSE(strict.ok());
    REQUIRE_FALSE(repaired.ok());
    CHECK(repaired.error().message == strict.error().message);
    CHECK(repaired.error().code == strict.error().code);
    CHECK(notes == std::vector<std::string>{"(untouched)"});
  };
  refused(text.substr(0, text.size() / 2));  // cut off: no JSON
  json d = mixedDom();
  d["schemaVersion"] = kSchemaVersion + 1;
  refused(d.dump(1));
  d = mixedDom();
  d.erase("timeline");
  refused(d.dump(1));
  d = mixedDom();
  trackNamed(d, "midi").erase("devices");  // a track is never left out
  refused(d.dump(1));
  d = mixedDom();
  trackNamed(d, "midi")["mixer"] = 3;
  refused(d.dump(1));
}

TEST_CASE("AQ.4: whatever a repair of a mutated file returns passes the strict reader" * doctest::test_suite("slow")) {
  static const char* const kSwaps[] = {"\"x\"", "1", "-1", "1.5", "true", "null", "[]", "{}", "1e300", "\"1/0\"", "4294967295", "\"\"", "[1]", "{\"a\": 1}"};
  std::mt19937 rng(20261222);
  const auto pick = [&](size_t n) { return static_cast<size_t>(rng() % static_cast<uint32_t>(n)); };
  int asIs = 0, repaired = 0, refused = 0;
  size_t left = 0;
  for (int i = 0; i < 1500; ++i) {
    INFO("file " << i);
    json d = mixedDom();
    for (size_t k = 1 + pick(3); k > 0; --k) {
      std::vector<json*> nodes;
      const std::function<void(json&)> collect = [&](json& j) {
        nodes.push_back(&j);
        if (j.is_structured())
          for (json& v : j) collect(v);
      };
      collect(d);
      *nodes[1 + pick(nodes.size() - 1)] = json::parse(kSwaps[pick(std::size(kSwaps))]);
    }
    std::vector<std::string> notes;
    const auto r = parseProject(d.dump(1), {.fileName = {}, .repairs = &notes});
    if (!r.ok()) {
      ++refused;
      continue;
    }
    ++(notes.empty() ? asIs : repaired);
    left += notes.size();
    auto text = serializeProject(*r->project, r->view);
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    auto back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    REQUIRE(*back->project == *r->project);
  }
  MESSAGE(asIs << " read as they were, " << repaired << " repaired (" << left << " items left out), " << refused << " refused");
  CHECK(repaired > 5 * refused);
}

// OPT H7: without "port" / "param" a cable is one of the main ports, so a damaged name is not left out alone: it would be
// another cable.
TEST_CASE("OPT H7: a cable whose end has a damaged name goes whole; a block with a damaged kind is an audio effect") {
  const size_t cable = cableIndex(mixedDom());
  for (const char* end : {"port", "param"}) {
    CAPTURE(end);
    expectRepair([&](json& d) { d["wires"][cable][end] = 3; }, [&](json& d) { d["wires"].erase(cable); }, {"a cable was left out"});
  }
  expectRepair([](json& d) { deviceWith(trackNamed(d, "audio"), "plugin:")["kind"] = 3; }, [](json&) {}, {"a device's \"kind\" was left out"});
}
