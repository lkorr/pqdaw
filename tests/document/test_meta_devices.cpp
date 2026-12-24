// TMM.10: meta modules as chain devices — voice continuity (a meta voice run: Envelope → Wavetable → Utility lowers
// to per-voice calls, a release, then the voice sum; golden text), the kinds addMetaDevice picks, a meta effect outside
// a run, the param fast path, copy / paste / presets keep the state. GU.11: native engines (`meta:<type>`) among
// blocks and module groups (the Utility, Saturator, Operator presets); no chain-input choice (a native engine's main
// input is its type's), no patch text of a device's own.
#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/library_files.h"
#include "pq/document/lower.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/document/wire_depth.h"
#include "pq/graph/atoms.h"
#include "pq/graph/infer.h"
#include "pq/graph/parse.h"
#include "pq/meta/envelope.h"
#include "pq/meta/wavetable.h"
#include "../support/blocks.h"

using namespace pq::doc;
using pq::Result;
namespace meta = pq::meta;

namespace {

std::string stdlibDir() { return std::string(PQ_TEST_DATA_DIR) + "/../stdlib"; }
std::string fixturePath(const std::string& rel) { return std::string(PQ_TEST_DATA_DIR) + "/document/fixtures/" + rel; }
std::string readFile(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
bool updateGoldens() {
  const char* v = std::getenv("PQ_UPDATE_GOLDENS");
  return v != nullptr && *v != '\0' && *v != '0';
}
void checkGolden(const std::string& name, const std::string& text) {
  const std::string path = fixturePath("meta/" + name);
  if (updateGoldens()) std::ofstream(path, std::ios::binary) << text;
  const std::string gold = readFile(path);
  CAPTURE(text);
  CHECK(text == gold);
}

DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(stdlibDir());
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// A new MIDI track's default instrument group deleted: the path empty (source → mixer), so a meta module added at
// slot 0 takes the notes, as these cases were written.
void clearHead(DocumentStore& s, TrackId t) {
  const MainPath path = mainPath(*s.current(), *findTrackPtr(*s.current(), t));
  if (path.blocks.empty()) return;
  auto e = ops::deleteDevices(*s.current(), std::vector<DeviceId>{path.blocks.front()->id});
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.dispatch(e->command).ok());
  REQUIRE(mainPath(*s.current(), *findTrackPtr(*s.current(), t)).blocks.empty());
}

std::string moduleItem(const char* key) { return std::string(kModuleItemPrefix) + key; }

// A MIDI track with Envelope → Wavetable → Utility (a module group: a global effect) on its path (outside any
// instrument group: the run's stages as chainStages reads them; groupRun puts the two meta modules into an instrument
// group). GU.4: `acc` was a Phase accumulator (a group preset now): the Envelope takes the note source the same way (any
// meta module first does).
struct MetaChain {
  DocumentStore store;
  TrackId track;
  DeviceId acc, wt, filter;
  MetaChain() {
    track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Midi)).tracks.at(0);
    clearHead(store, track);
    acc = edit(ops::addMetaDevice(doc(), store.ids(), track, "envelope", 0)).devices.at(0);
    wt = edit(ops::addMetaDevice(doc(), store.ids(), track, "wavetable")).devices.at(0);
    filter = edit(ops::addDevice(doc(), store.ids(), track, moduleItem("utility"), DeviceKind::AudioEffect)).devices.at(0);
  }
  const Project& doc() const { return *store.current(); }
  const Device& dev(DeviceId d) const { return *findDevice(doc(), d).device; }
  const Track& tr() const { return *findTrackPtr(doc(), track); }
  // IG.1-2: Ctrl+G on the run (Envelope → Wavetable): an instrument group at the note source; they run per
  // note inside it.
  DeviceId groupRun() {
    const DeviceId run[2] = {acc, wt};
    return edit(ops::groupInCircuit(store.current(), store.ids(), library(), run)).devices.at(0);
  }
  ops::Edit edit(Result<ops::Edit> e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  }
};

Result<LoweredProject> lowerIt(const Project& p, uint32_t ringSlotBase = 0) {
  LowerOptions o;
  o.ringSlotBase = ringSlotBase;
  o.library = &library().library();
  o.devices = &library();
  o.slotOf = [](TrackId) { return 0u; };
  o.metaSlotOf = [](DeviceId d, std::string_view, uint32_t i) { return d.value * 4 + i + 1; };
  return lower(p, o);
}

size_t trackIndex(const LoweredProject& lp, TrackId t) {
  for (size_t i = 0; i < lp.trackIds.size(); ++i)
    if (lp.trackIds[i] == t) return i;
  FAIL("track not lowered");
  return 0;
}

const pq::graph::Patch& trackPatch(const LoweredProject& lp, TrackId t) { return lp.patches[trackIndex(lp, t)]->patch; }

std::string calleeOf(const LoweredProject& lp, TrackId t, DeviceId d) {
  const pq::graph::Patch& p = trackPatch(lp, t);
  const auto n = p.findByName("d" + std::to_string(d.value));
  REQUIRE(n.has_value());
  return p.subcircuit(*n).patch;
}

}  // namespace

namespace {

// The stages of a track's blocks along its main path (doc::trackStages, from the note source on a MIDI track).
std::vector<ChainStage> stagesOf(const Project& p, const Track& t) { return trackStages(p, t); }
ChainSignal inOf(const Project& p, const Track& t, DeviceId d) {
  for (const ChainStage& s : stagesOf(p, t))
    if (s.device->id == d) return s.in;
  FAIL("no stage");
  return ChainSignal::None;
}
// TX.all-free: the track's main path as a list (what chainSignalAt reads).
std::vector<DevicePtr> pathList(const Project& p, const Track& t) {
  const MainPath path = mainPath(p, t);
  std::vector<DevicePtr> l = flowOrder(t, path);
  l.resize(path.blocks.size());
  return l;
}

}  // namespace

TEST_CASE("meta devices: what reaches each main input along the path decides its form (TMM.10-fix1; TX.all-free)") {
  MetaChain c;
  CHECK(inOf(c.doc(), c.tr(), c.acc) == ChainSignal::Notes);  // first on the path: the note source reaches it
  CHECK(inOf(c.doc(), c.tr(), c.wt) == ChainSignal::Voices);    // the Envelope's per-voice signal
  CHECK(inOf(c.doc(), c.tr(), c.filter) == ChainSignal::Voices);  // a module group: summed at its (global) input
  CHECK(stagesOf(c.doc(), c.tr()).back().out == ChainSignal::Audio);
  CHECK(chainSignalAt(c.doc(), pathList(c.doc(), c.tr()), true, 2) == ChainSignal::Voices);
  CHECK(chainSignalAt(c.doc(), pathList(c.doc(), c.tr()), true, 3) == ChainSignal::Audio);
  // TX.all-free: on a track a meta block's kind means nothing (its cables decide): an audio effect, any slot.
  CHECK(*ops::metaDeviceKindAt(c.doc(), meta::wavetableType(), c.track, 2) == DeviceKind::AudioEffect);
  CHECK(*ops::metaDeviceKindAt(c.doc(), meta::envelopeType(), c.track, 0) == DeviceKind::AudioEffect);
  // A second Envelope after the first: its main input takes the first one's voice signal.
  const DeviceId acc2 = c.edit(ops::addMetaDevice(c.doc(), c.store.ids(), c.track, "envelope", 1)).devices.at(0);
  CHECK(inOf(c.doc(), c.tr(), acc2) == ChainSignal::Voices);
  // An inactive device is skipped: the next one takes what it would have.
  c.edit(ops::setDevicesActive(c.doc(), std::vector<DeviceId>{c.acc}, false));
  CHECK(inOf(c.doc(), c.tr(), acc2) == ChainSignal::Notes);
  c.edit(ops::setDevicesActive(c.doc(), std::vector<DeviceId>{c.acc}, true));
  // A meta device spliced in first takes the note source; the one that was first then receives its voices (no
  // replacing), and the notes again when it is dissolved.
  const DeviceId env = c.edit(ops::addMetaDevice(c.doc(), c.store.ids(), c.track, "envelope", 0)).devices.at(0);
  CHECK(mainPath(c.doc(), c.tr()).blocks.at(0)->id == env);
  CHECK(inOf(c.doc(), c.tr(), env) == ChainSignal::Notes);
  CHECK(inOf(c.doc(), c.tr(), c.acc) == ChainSignal::Voices);
  c.edit(ops::dissolveDevices(c.doc(), c.store.ids(), &library(), std::vector<DeviceId>{env}));
  CHECK(inOf(c.doc(), c.tr(), c.acc) == ChainSignal::Notes);
  // An instrument module added to the track goes first (it takes the notes); the meta device follows it (its voices
  // are summed at the instrument group's output: the meta device receives audio).
  const DeviceId synth = c.edit(ops::addDevice(c.doc(), c.store.ids(), c.track, moduleItem("operator"), DeviceKind::Instrument)).devices.at(0);
  CHECK(mainPath(c.doc(), c.tr()).blocks.at(0)->id == synth);
  CHECK(inOf(c.doc(), c.tr(), c.acc) == ChainSignal::Audio);
  // Moving the Wavetable to the head of the path (the Device view's reorder): it takes the notes now.
  c.edit(ops::dissolveDevices(c.doc(), c.store.ids(), &library(), std::vector<DeviceId>{synth}));
  c.edit(ops::moveOnPath(c.doc(), c.store.ids(), &library(), c.wt, c.track, 0));
  CHECK(mainPath(c.doc(), c.tr()).blocks.at(0)->id == c.wt);
  CHECK(inOf(c.doc(), c.tr(), c.wt) == ChainSignal::Notes);
  CHECK(inOf(c.doc(), c.tr(), c.acc) == ChainSignal::Voices);
  // An audio track: everything receives audio.
  const TrackId audio = c.edit(ops::createTrack(c.doc(), c.store.ids(), TrackKind::Audio)).tracks.at(0);
  const DeviceId fm = c.edit(ops::addMetaDevice(c.doc(), c.store.ids(), audio, "wavetable")).devices.at(0);
  CHECK(inOf(c.doc(), *findTrackPtr(c.doc(), audio), fm) == ChainSignal::Audio);
}

TEST_CASE("meta devices: a voice run lowers per voice — calls in a row, a release, then the sum (golden)") {
  MetaChain c;
  c.groupRun();  // IG.1-2: per voice inside its instrument group (no voice runs on a path)
  Result<LoweredProject> lp = lowerIt(c.doc());
  REQUIRE_MESSAGE(lp.ok(), (lp.ok() ? std::string() : lp.error().message));
  for (const LoweredProject::DeviceError& e : lp->deviceErrors) FAIL_CHECK(e.message);
  CHECK(lp->missingDevices.empty());
  std::string text = patchText(*lp->patches[trackIndex(*lp, c.track)]);
  const std::string wtCallee = calleeOf(*lp, c.track, c.wt);
  CHECK(wtCallee.starts_with("meta_wavetable__d" + std::to_string(c.wt.value) + "__"));
  const pq::graph::Patch* wt = lp->graph.library->find(wtCallee);
  REQUIRE(wt != nullptr);
  text += "\n" + pq::graph::print(*wt);
  checkGolden("lower_meta_voice_run.txt", text);
  // IG.1-2: the Wavetable's expansion is its free form in the voice context (per voice where the notes reach it),
  // without a `done`; the group's release ramp ends the voices and its Out is summed. BR.C: the Envelope behind it (into
  // its input) holds that ramp until it is done (`!d46.done`).
  CHECK(text.find("voice_sum") != std::string::npos);
  CHECK(text.find("200 / sr") != std::string::npos);
  CHECK_FALSE(wt->findByName("done").has_value());
  // Its params are the device's own (the fast path lists them too).
  const std::vector<LoweredParam> fast = lowerParams(c.doc(), true, library());
  for (const char* name : {"phase", "position", "fold"}) {
    const std::string key = "dev" + std::to_string(c.wt.value) + ":" + name;
    CHECK(std::any_of(lp->params.begin(), lp->params.end(), [&](const LoweredParam& p) { return p.key == key; }));
    CHECK(std::any_of(fast.begin(), fast.end(), [&](const LoweredParam& p) { return p.key == key; }));
  }
  // Both modules' resources are listed (the Wavetable's table, the Envelope's tap).
  size_t tables = 0, taps = 0;
  for (const LoweredProject::MetaResource& r : lp->metaResources) {
    tables += r.device == c.wt && r.request.kind == meta::ResourceKind::FrameTable ? 1 : 0;
    taps += r.device == c.acc && r.request.kind == meta::ResourceKind::VoiceTap ? 1 : 0;
  }
  CHECK(tables == 1);
  CHECK(taps == 1);
}

TEST_CASE("meta devices: a lone meta instrument ends its voices with the release, not at note-off") {
  DocumentStore store;
  const TrackId t = [&] {
    auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi);
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    return e->tracks.at(0);
  }();
  clearHead(store, t);
  auto e = ops::addMetaDevice(*store.current(), store.ids(), t, "wavetable", 0);
  REQUIRE(e.ok());
  REQUIRE(store.dispatch(e->command).ok());
  {  // IG.1-2: the lone meta instrument is a Wavetable alone in an instrument group
    const DeviceId one[1] = {e->devices.at(0)};
    auto g = ops::groupInCircuit(store.current(), store.ids(), library(), one);
    REQUIRE_MESSAGE(g.ok(), (g.ok() ? std::string() : g.error().message));
    REQUIRE(store.dispatch(g->command).ok());
  }
  Result<LoweredProject> lp = lowerIt(*store.current());
  REQUIRE(lp.ok());
  const std::string text = patchText(*lp->patches[trackIndex(*lp, t)]);
  CAPTURE(text);
  CHECK(text.find("z1(") != std::string::npos);
  CHECK(text.find("200 / sr") != std::string::npos);  // 5 ms
  CHECK(text.find(".done") == std::string::npos);     // the instrument form's own done (= !gate) is not used
}

TEST_CASE("meta devices: a Wavetable moved out of its run becomes a chain audio effect; moved back, it continues the run") {
  MetaChain c;
  // After the Utility: no run. TMM.8: the Wavetable has an effect form (the chain's audio is its x: in Phase mode
  // the signal is read as a phase; Shape mode shapes it), so it plays as an effect instead of being bypassed.
  c.edit(ops::moveOnPath(c.doc(), c.store.ids(), &library(), c.wt, c.track, 3));  // TX.all-free: after the filter
  CHECK(inOf(c.doc(), c.tr(), c.wt) == ChainSignal::Audio);  // the Utility's audio reaches it (TMM.10-fix1: chainStages)
  Result<LoweredProject> lp = lowerIt(c.doc());
  REQUIRE(lp.ok());
  CHECK(lp->deviceErrors.empty());
  CHECK(trackPatch(*lp, c.track).findByName("d" + std::to_string(c.wt.value)).has_value());
  c.edit(ops::moveOnPath(c.doc(), c.store.ids(), &library(), c.wt, c.track, 1));
  Result<LoweredProject> back = lowerIt(c.doc());
  REQUIRE(back.ok());
  CHECK(back->deviceErrors.empty());
  CHECK(trackPatch(*back, c.track).findByName("d" + std::to_string(c.wt.value)).has_value());
}

TEST_CASE("meta devices: copy / paste, duplicate and a preset keep the state (params, settings, data)") {
  MetaChain c;
  // Some state: a param, a setting, data (two keyframes).
  c.edit(ops::setMetaParamValue(c.doc(), c.wt, "", "wavetable", "position", 0.4));
  c.edit(ops::setMetaSetting(c.doc(), c.wt, "", "wavetable", "warpMode", 2.0));
  auto parsed = meta::parseWavetableData(*meta::wavetableDefaultData());
  REQUIRE(parsed.ok());
  meta::WavetableData data = *parsed;
  data.keyframes.push_back(data.keyframes.front());
  data.keyframes.back().position = 1.0f;
  data.gaps.push_back(pq::dsp::GapMode::Crossfade);
  for (float& v : data.keyframes.back().cycle) v *= 0.5f;
  c.edit(ops::setMetaData(c.doc(), c.wt, "", "wavetable", meta::wavetableData(data)));
  const Device& src = c.dev(c.wt);
  REQUIRE(src.meta);
  // Paste: a new id, the same state.
  const Result<DeviceSet> copy = ops::copyDevices(c.doc(), std::vector<DeviceId>{c.wt});
  REQUIRE(copy.ok());
  const DeviceId pasted = c.edit(ops::pasteDevices(c.doc(), c.store.ids(), c.track, *copy, 2)).devices.at(0);
  const Device& p = c.dev(pasted);
  CHECK(p.id != src.id);
  CHECK(p.patch == src.patch);
  CHECK(p.kind == DeviceKind::AudioEffect);
  CHECK(p.params == src.params);
  CHECK(p.settings == src.settings);
  REQUIRE(p.meta);
  CHECK(*p.meta == *src.meta);
  // A preset file round trip (the library's format: the project's device writer and reader).
  auto written = serializePreset(src, "My Table");
  REQUIRE(written.ok());
  const std::string text = *written;
  auto back = parsePreset(text, "My Table.pqpreset");
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  REQUIRE(back->device);
  CHECK(back->device->patch == src.patch);
  CHECK(back->device->kind == src.kind);
  CHECK(back->device->params == src.params);
  CHECK(back->device->settings == src.settings);
  REQUIRE(back->device->meta);
  CHECK(*back->device->meta == *src.meta);
}

// ---- TMM.10-fix1: notes are a signal; a chain is wires (SPEC §15 2026-11-01) ----------------------------------------

namespace {

struct Doc {
  DocumentStore store;
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(Result<ops::Edit> e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  }
  // A new track; a MIDI track's default instrument group deleted unless `keepInstrument` (clearHead).
  TrackId track(TrackKind k, bool keepInstrument = false) {
    const TrackId t = edit(ops::createTrack(doc(), store.ids(), k)).tracks.at(0);
    if (k == TrackKind::Midi && !keepInstrument) clearHead(store, t);
    return t;
  }
  // IG.1-2: devices (on the path from its head) Ctrl+G'd into an instrument group.
  DeviceId group(std::vector<DeviceId> ds) { return edit(ops::groupInCircuit(store.current(), store.ids(), library(), ds)).devices.at(0); }
  DeviceId meta(TrackId t, const char* type, uint32_t index = kAppend) {
    return edit(ops::addMetaDevice(doc(), store.ids(), t, type, index)).devices.at(0);
  }
  Result<LoweredProject> lowered() {
    Result<LoweredProject> lp = lowerIt(doc());
    REQUIRE_MESSAGE(lp.ok(), (lp.ok() ? std::string() : lp.error().message));
    for (const LoweredProject::DeviceError& e : lp->deviceErrors) FAIL_CHECK(e.message);
    return lp;
  }
};

const pq::graph::Patch& calleePatch(const LoweredProject& lp, TrackId t, DeviceId d) {
  const pq::graph::Patch* p = lp.graph.library->find(calleeOf(lp, t, d));
  REQUIRE(p != nullptr);
  return *p;
}
pq::graph::Poly outPoly(const pq::graph::Patch& p) {
  const auto o = p.findByName("out");
  REQUIRE(o.has_value());
  return p.inputType(*o, 0).poly;
}

}  // namespace

TEST_CASE("meta devices (fix1): a Wavetable on an audio track takes the audio on its phase input (a shaper)") {
  // (GU.4: was the Phase accumulator's FM; tests/app/test_module_presets.cpp renders its preset on an audio track.)
  Doc d;
  const TrackId t = d.track(TrackKind::Audio);
  const DeviceId acc = d.meta(t, "wavetable");
  CHECK(findDevice(d.doc(), acc).device->kind == DeviceKind::AudioEffect);
  Result<LoweredProject> lp = d.lowered();
  const pq::graph::Patch& pa = calleePatch(*lp, t, acc);
  const auto hz = pa.findByName("x");
  REQUIRE(hz.has_value());
  CHECK(pa.node(*hz).kind == pq::graph::NodeKind::Input);
  CHECK(pa.outputType(*hz, 0).poly == pq::graph::Poly::Global);
  CHECK(outPoly(pa) == pq::graph::Poly::Global);
  // The call's chain input is wired (the track's signal so far).
  const pq::graph::Patch& tp = trackPatch(*lp, t);
  const auto call = tp.findByName("d" + std::to_string(acc.value));
  REQUIRE(call.has_value());
  CHECK(tp.adjacency().driver[tp.flatInput(*call, 0)] != pq::graph::kNone);
}

TEST_CASE("meta devices (fix1): an Envelope at the note source plays its envelope per note and ends the voices") {
  Doc d;
  const TrackId t = d.track(TrackKind::Midi);
  const DeviceId env = d.meta(t, "envelope", 0);
  d.group({env});  // IG.1-2: per note inside an instrument group (its In gives the Envelope's `in` nothing: 1)
  Result<LoweredProject> lp = d.lowered();
  const std::string text = patchText(*lp->patches[trackIndex(*lp, t)]);
  CAPTURE(text);
  CHECK(text.find("200 / sr") == std::string::npos);  // no 5 ms ramp: the Envelope's done ends the voice
  CHECK(text.find(".done") != std::string::npos);
}

TEST_CASE("meta devices (fix1): after an instrument group a meta device receives its (summed) audio") {
  Doc d;
  const TrackId t = d.track(TrackKind::Midi, true);  // the default instrument group first
  // (spliced in after the group: ops::addMetaDevice would append it to the group's own voice run)
  const DeviceId acc = test_blocks::appendEngineAfter(d.store, t, "wavetable");
  CHECK_FALSE(findDevice(d.doc(), acc).device->group.valid());
  CHECK(inOf(d.doc(), *findTrackPtr(d.doc(), t), acc) == ChainSignal::Audio);
  CHECK(findDevice(d.doc(), acc).device->kind == DeviceKind::AudioEffect);
  Result<LoweredProject> lp = d.lowered();
  const pq::graph::Patch& pa = calleePatch(*lp, t, acc);
  REQUIRE(pa.findByName("x").has_value());
  CHECK(pa.outputType(*pa.findByName("x"), 0).poly == pq::graph::Poly::Global);
  CHECK(outPoly(pa) == pq::graph::Poly::Global);
}

TEST_CASE("meta devices (fix1): the note's frequency wired to a cutoff in a circuit modulates it per voice") {
  // Inside an instrument group the note source is an ordinary signal: voice.hz (an atom block) into any input — here a
  // tan, a one-pole's cutoff warp — per voice.
  Doc d;
  const TrackId t = d.track(TrackKind::Midi, true);
  const DeviceId g = mainPath(d.doc(), *findTrackPtr(d.doc(), t)).blocks.at(0)->id;
  auto block = [&](const char* atom) {
    const DeviceId b = d.edit(ops::addDevice(d.doc(), d.store.ids(), t, std::string(kAtomDevicePrefix) + atom,
                                             DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
    d.edit(ops::setDeviceGroup(d.doc(), d.store.ids(), &library(), b, g));
    return b;
  };
  auto sig = [](const char* atom) {
    const pq::graph::Patch* p = atomBlockPatch(atom);
    REQUIRE(p != nullptr);
    return pq::graph::subcircuitSignature(*p);
  };
  const DeviceId hz = block("voice.hz"), tan = block("tan");
  d.edit(ops::connectWire(d.doc(), d.store.ids(), hz, sig("voice.hz").outputs.at(0).name, tan, sig("tan").inputs.at(0).name));
  d.edit(ops::connectWire(d.doc(), d.store.ids(), tan, sig("tan").outputs.at(0).name, g, std::string(kGroupOutPort)));
  Result<LoweredProject> lp = d.lowered();
  pq::graph::InferOptions io;
  io.library = lp->graph.library;
  auto typed = pq::graph::infer(trackPatch(*lp, t), io);
  REQUIRE_MESSAGE(typed.ok(), (typed.ok() ? std::string() : typed.error().message));
  size_t tans = 0;
  for (pq::graph::NodeIndex n = 0; n < typed->patch.nodeCount(); ++n)
    if (typed->patch.node(n).kind == pq::graph::NodeKind::Atom && typed->patch.node(n).atom == pq::graph::atomId("tan")) {
      ++tans;
      CHECK(typed->inputType(n, 0).poly == pq::graph::Poly::Voice);  // the cutoff is the note's, per voice
    }
  CHECK(tans == 1);
}

// ---- TMM.10-fix2: wires from the note source (SPEC §15 2026-11-01 "the note source is a Hz piano roll") -------------

namespace {

// The inferred type of what drives call `d<device>`'s input `pin` in track `t`'s patch (the modulated value: found in
// the typed patch by its NodeId, the calls being flattened there).
pq::graph::PortType pinType(const LoweredProject& lp, TrackId t, DeviceId device, std::string_view pin) {
  const pq::graph::Patch& tp = trackPatch(lp, t);
  const auto call = tp.findByName("d" + std::to_string(device.value));
  REQUIRE(call.has_value());
  const auto in = tp.findInput(*call, pin);
  REQUIRE(in.has_value());
  const pq::graph::WireIndex w = tp.adjacency().driver[tp.flatInput(*call, *in)];
  REQUIRE(w != pq::graph::kNone);
  const pq::graph::PortRef from = tp.wire(w).from;
  pq::graph::InferOptions io;
  io.library = lp.graph.library;
  auto typed = pq::graph::infer(tp, io);
  REQUIRE_MESSAGE(typed.ok(), (typed.ok() ? std::string() : typed.error().message));
  for (pq::graph::NodeIndex n = 0; n < typed->patch.nodeCount(); ++n) {
    const pq::graph::NodeOrigin& o = typed->origin[n];
    if (o.instance == 0 && o.what == pq::graph::NodeOrigin::What::Node && o.node == from.node) return typed->outputType(n, from.port);
  }
  FAIL("the driver is not in the typed patch");
  return {};
}

WireStatus statusOf(const LoweredProject& lp, WireId w) {
  for (const WireState& s : lp.wires)
    if (s.id == w) return s.status;
  FAIL("no wire state");
  return WireStatus::Invalid;
}

}  // namespace

TEST_CASE("meta devices (fix2): the note source's Hz wired to a meta param of its voice run modulates it per voice") {
  MetaChain c;  // Envelope (at the note source) → Wavetable (its voice run) → Utility
  c.groupRun();  // IG.1-2: the run in its instrument group
  const WireId w = c.edit(ops::connectDepthNoteWire(c.doc(), c.store.ids(), c.track, "hz", c.wt, "position")).wires.at(0);
  Result<LoweredProject> lp = lowerIt(c.doc());
  REQUIRE_MESSAGE(lp.ok(), (lp.ok() ? std::string() : lp.error().message));
  CHECK(lp->deviceErrors.empty());
  CHECK(statusOf(*lp, w) == WireStatus::Lowered);
  const std::string text = patchText(*lp->patches[trackIndex(*lp, c.track)]);
  CAPTURE(text);
  // No reducer on the signal path: the Wavetable runs per voice, so the param the note drives is per voice.
  for (const char* r : {"voice_highest(", "voice_lowest(", "voice_loudest(", "voice_last("}) CHECK(text.find(r) == std::string::npos);
  CHECK(pinType(*lp, c.track, c.wt, "position").poly == pq::graph::Poly::Voice);
  // With the rings (AQ.8: a link's) the one reducer is its ring's (bug-mod-ghost: it shows the newest voice's).
  Result<LoweredProject> ringed = lowerIt(c.doc(), 4096);
  REQUIRE(ringed.ok());
  const std::string rings = patchText(*ringed->patches[trackIndex(*ringed, c.track)]);
  CAPTURE(rings);
  auto count = [&](std::string_view what) {
    size_t n = 0;
    for (size_t at = rings.find(what); at != std::string::npos; at = rings.find(what, at + 1)) ++n;
    return n;
  };
  CHECK(count("voice_last(") == 1);
  CHECK(count("trace_tap(") == 1);
  REQUIRE(ringed->taps.size() == 1);
  CHECK(ringed->taps[0].slot > 4096);
  CHECK(rings.find("trace_tap(" + std::to_string(ringed->taps[0].slot) + ", voice_last(") != std::string::npos);
  CHECK(pinType(*ringed, c.track, c.wt, "position").poly == pq::graph::Poly::Voice);
  // The wire's amount is a param (an amount drag never recompiles); the modulated param is listed.
  const std::string amount = "wire" + std::to_string(w.value) + ":amount";
  CHECK(std::any_of(lp->params.begin(), lp->params.end(), [&](const LoweredParam& p) { return p.key == amount; }));
  CHECK(std::any_of(lp->taps.begin(), lp->taps.end(), [&](const ModulationTap& t) { return t.device == c.wt && t.param == "position"; }));
}

TEST_CASE("meta devices (fix2): the note source into a global device param goes through the wire's reducer") {
  MetaChain c;
  // A Wavetable after the Utility: on its audio, global (no voices there).
  const DeviceId fx = c.edit(ops::addMetaDevice(c.doc(), c.store.ids(), c.track, "wavetable")).devices.at(0);
  REQUIRE(inOf(c.doc(), c.tr(), fx) == ChainSignal::Audio);
  const WireId hz = c.edit(ops::connectDepthNoteWire(c.doc(), c.store.ids(), c.track, "hz", fx, "position")).wires.at(0);
  const WireId vel = c.edit(ops::connectDepthNoteWire(c.doc(), c.store.ids(), c.track, "velocity", fx, "fold")).wires.at(0);
  const WireId gate = c.edit(ops::connectDepthNoteWire(c.doc(), c.store.ids(), c.track, "gate", fx, "warp")).wires.at(0);
  c.edit(ops::setWireReducer(c.doc(), vel, WireReducer::Highest));
  Result<LoweredProject> lp = lowerIt(c.doc());
  REQUIRE_MESSAGE(lp.ok(), (lp.ok() ? std::string() : lp.error().message));
  for (const WireId w : {hz, vel, gate}) CHECK(statusOf(*lp, w) == WireStatus::Lowered);
  const std::string text = patchText(*lp->patches[trackIndex(*lp, c.track)]);
  CAPTURE(text);
  CHECK(text.find("voice_highest(voice.velocity") != std::string::npos);       // the wire's own reducer
  CHECK(text.find("voice_sum(gate_to_real(voice.gate") != std::string::npos);  // a gate reads 0 / 1, summed
  for (const char* pin : {"position", "fold", "warp"}) CHECK(pinType(*lp, c.track, fx, pin).poly == pq::graph::Poly::Global);
  // No tuning node: voice.hz is what the devices hear. BR22.C: a pitch is the newest note's (it was the voices' sum: a
  // chord's Hz added up is no pitch), held while no note plays.
  CHECK(text.find("voice_last(voice.hz") != std::string::npos);
  CHECK(text.find("voice_sum(voice.hz") == std::string::npos);
  CHECK(text.find("latch(") != std::string::npos);
  // With tuning nodes (the app's lowering) "hz" is the last node's hz, as the devices hear it (tune_voices), not the
  // root's own voice.hz (the engine's).
  LowerOptions o;
  o.library = &library().library();
  o.devices = &library();
  o.slotOf = [](TrackId) { return 0u; };
  o.metaSlotOf = [](DeviceId d, std::string_view, uint32_t i) { return d.value * 4 + i + 1; };
  o.tuningTableOf = [](TuningId, const TuningDef&) { return 0u; };
  Result<LoweredProject> tuned = lower(c.doc(), o);
  REQUIRE_MESSAGE(tuned.ok(), (tuned.ok() ? std::string() : tuned.error().message));
  const std::string tt = patchText(*tuned->patches[trackIndex(*tuned, c.track)]);
  CAPTURE(tt);
  REQUIRE(tt.find("tune_voices(") != std::string::npos);
  CHECK(tt.find("voice_sum(voice.hz") == std::string::npos);
  CHECK(pinType(*tuned, c.track, fx, "position").poly == pq::graph::Poly::Global);
}

TEST_CASE("meta devices (fix2): a note-source wire plays only while its track has voices; across tracks it leaves reduced") {
  Doc d;
  const TrackId a = d.track(TrackKind::Midi, true);  // the default instrument group: voices
  const TrackId b = d.track(TrackKind::Audio);
  const DeviceId fx = d.meta(b, "wavetable");
  const WireId w = d.edit(ops::connectDepthNoteWire(d.doc(), d.store.ids(), a, "velocity", fx, "position")).wires.at(0);
  {
    Result<LoweredProject> lp = d.lowered();
    CHECK(statusOf(*lp, w) == WireStatus::Lowered);
    const std::string m = "m" + std::to_string(w.value);
    bool modWire = false;
    for (const pq::graph::ProjectWire& gw : lp->graph.wires)
      modWire = modWire || (gw.kind == pq::graph::WireKind::Modulation && gw.from.port == m && gw.to.port == m);
    CHECK(modWire);
    const std::string src = patchText(*lp->patches[trackIndex(*lp, a)]);
    CAPTURE(src);
    CHECK(src.find("voice_sum(voice.velocity") != std::string::npos);  // reduced in the source track's patch
    CHECK(trackPatch(*lp, a).findByName(m).has_value());                 // and leaves it as export m<wire>
  }
  // IG.1-2: without an instrument the MIDI track's notes are still read (a note output is a signal of the notes,
  // whatever plays them): the wire stays Lowered, reduced by its reducer.
  const DeviceId synth[1] = {mainPath(d.doc(), *findTrackPtr(d.doc(), a)).blocks.at(0)->id};
  d.edit(ops::deleteDevices(d.doc(), synth));
  {
    Result<LoweredProject> lp = d.lowered();
    CHECK(statusOf(*lp, w) == WireStatus::Lowered);
  }
  // A note-source wire comes only from a MIDI track, from one of its note outputs.
  CHECK_FALSE(ops::connectDepthNoteWire(d.doc(), d.store.ids(), b, "hz", fx, "position").ok());
  CHECK_FALSE(ops::connectDepthNoteWire(d.doc(), d.store.ids(), a, "pitch", fx, "position").ok());
}

// Regression (bug report 2026-11-01_12-15-15, after TMM.10-fix1): meta → meta → … → stock chains lower to patches the
// compiler accepts — every track patch infers (no width mismatch inside an expansion), two Wavetables in a row included.
TEST_CASE("meta devices: meta → meta → module chains (two Wavetables in a row) lower and infer") {
  const std::vector<std::vector<std::string>> chains = {
      // (GU.4: the report's Phase accumulator is an Envelope here: a meta module first, its signal into the next.)
      {"envelope", "wavetable", "wavetable", "utility"},      // the report's chain
      {"envelope", "wavetable", "wavetable"},
      {"envelope", "wavetable", "utility"},
      {"envelope", "wavetable", "envelope", "wavetable", "utility"},
      {"wavetable", "wavetable", "utility"},
      {"envelope", "envelope", "wavetable", "saturator"},
      // A meta device after a stereo module (ChainAudio) — the report's state (a Wavetable after a stock device,
      // deleted before the shot). BR.K: the Wavetable and the Envelope read it per channel (their `out` inferred).
      {"envelope", "wavetable", "utility", "wavetable"},
      {"envelope", "wavetable", "saturator", "wavetable", "utility"},
      {"envelope", "wavetable", "utility", "envelope", "utility"},
      {"envelope", "wavetable", "utility", "envelope"},
  };
  for (const std::vector<std::string>& chain : chains) {
    std::string name;
    for (const std::string& s : chain) name += s + " ";
    CAPTURE(name);
    Doc d;
    const TrackId t = d.track(TrackKind::Midi);
    bool first = true;
    for (const std::string& s : chain) {
      if (s == "utility" || s == "saturator") d.edit(ops::addDevice(d.doc(), d.store.ids(), t, moduleItem(s.c_str()), DeviceKind::AudioEffect));
      else (void)d.meta(t, s.c_str(), first ? 0u : kAppend);
      first = false;
    }
    Result<LoweredProject> lp = d.lowered();
    CHECK(lp->missingDevices.empty());
    pq::graph::InferOptions io;
    io.library = lp->graph.library;
    auto typed = pq::graph::infer(trackPatch(*lp, t), io);
    CHECK_MESSAGE(typed.ok(), (typed.ok() ? std::string() : typed.error().message));
  }
}

// TMM.13-fix1 L6 / L8: the reader kept state nothing used — nested paths on a chain meta device (its expansion calls
// no nested modules) — and saved it back forever; and the device's own state (path "") printed as `meta[0]` in errors.
TEST_CASE("meta devices: a chain meta device holds only its own state; errors there name meta[\"\"] (TMM.13-fix1 L6, L8)") {
  MetaChain c;
  Result<std::string> text = serializeProject(c.doc(), c.store.view());
  REQUIRE(text.ok());
  nlohmann::json j = nlohmann::json::parse(*text);
  nlohmann::json* wt = nullptr;
  for (nlohmann::json& d : j["tracks"][0]["devices"])
    if (d["id"] == c.wt.value) wt = &d;
  REQUIRE(wt != nullptr);
  REQUIRE(wt->contains("meta"));
  REQUIRE((*wt)["meta"].contains(""));
  {  // a nested path beside its own state: refused
    nlohmann::json k = j;
    for (nlohmann::json& d : k["tracks"][0]["devices"])
      if (d["id"] == c.wt.value) d["meta"]["osc"] = d["meta"][""];
    Result<LoadedProject> r = parseProject(k.dump(2));
    REQUIRE_FALSE(r.ok());
    MESSAGE(r.error().message);
    CHECK(r.error().message.find("only its own state") != std::string::npos);
  }
  {  // its own state with params of its own (they are the device's): refused at meta[""]
    nlohmann::json k = j;
    for (nlohmann::json& d : k["tracks"][0]["devices"])
      if (d["id"] == c.wt.value) d["meta"][""]["params"] = nlohmann::json::object({{"position", 0.5}});
    Result<LoadedProject> r = parseProject(k.dump(2));
    REQUIRE_FALSE(r.ok());
    MESSAGE(r.error().message);
    CHECK(r.error().message.find("meta[\"\"]") != std::string::npos);
    CHECK(r.error().message.find("meta[0]") == std::string::npos);
  }
  // The store refuses the same (a command building such a device).
  auto d = std::make_shared<Device>(c.dev(c.wt));
  MetaMap m = *d->meta;
  m.push_back(MetaEntry{"osc", m.front().instance});
  d->meta = std::make_shared<const MetaMap>(std::move(m));
  d->id = c.store.ids().device();
  CHECK_FALSE(c.store.dispatch(AddDevice{c.track, d, kAppend}).ok());
}

// ---- AQ.11: control signals, and the module whose table is swept by one (wire_depth.h carriesControl; meta.h
// sweepParams / sweepChanges; pq/meta/wavetable.h "Swept") -------------------------------------------------------------

namespace {

// A MIDI track's default instrument group with a Wavetable and what modulates it, all off the path.
struct SweepRig : Doc {
  TrackId t;
  DeviceId g, wt, env;
  SweepRig() {
    t = track(TrackKind::Midi, true);
    g = mainPath(doc(), *findTrackPtr(doc(), t)).blocks.at(0)->id;
    wt = block("meta:wavetable");
    env = block("meta:envelope");
  }
  DeviceId block(const std::string& patch, DeviceId into = {}) {
    const DeviceId b = edit(ops::addDevice(doc(), store.ids(), t, patch, DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
    edit(ops::setDeviceGroup(doc(), store.ids(), &library(), b, into.valid() ? into : g));
    return b;
  }
  DeviceId atom(const char* name) { return block(std::string(kAtomDevicePrefix) + name); }
  WireId wire(DeviceId from, std::string port, DeviceId to, std::string param) {
    return edit(ops::connectWire(doc(), store.ids(), from, std::move(port), to, std::move(param))).wires.at(0);
  }
  bool control(WireId w) const {
    for (const Wire& x : wiresOf(doc()))
      if (x.id == w) {
        WiresByTarget into;
        for (const Wire& y : wiresOf(doc())) into[y.to.value].push_back(&y);
        const bool c = carriesControl(doc(), x);
        CHECK(carriesControl(doc(), x, &into) == c);
        return c;
      }
    FAIL("no such wire");
    return false;
  }
  // The lowered Wavetable reads a table (true) or runs its live path (false).
  bool swept() {
    const Result<LoweredProject> lp = lowered();
    const pq::graph::Patch& p = calleePatch(*lp, t, wt);
    bool pos = false, live = false;
    for (pq::graph::NodeIndex n = 0; n < p.nodeCount(); ++n) {
      if (p.node(n).kind != pq::graph::NodeKind::Atom) continue;
      pos = pos || p.node(n).atom == pq::graph::atomId("wavetable_pos");
      live = live || p.node(n).atom == pq::graph::atomId("wavetable_live");
    }
    CHECK(pos != live);
    size_t tables = 0;
    for (const LoweredProject::MetaResource& r : lp->metaResources)
      if (r.device == wt && r.request.kind == meta::ResourceKind::FrameTable) {
        ++tables;
        CHECK((meta::wavetableSwept(r.modulated) >= 0) == pos);
      }
    CHECK(tables == (pos ? 2 : 1));
    return pos;
  }
  void set(const char* param, double value) { edit(ops::setMetaParamValue(doc(), wt, "", "wavetable", param, value)); }
};

}  // namespace

TEST_CASE("control signals (AQ.11): knobs, notes, envelopes and arithmetic on them; nothing that makes a frequency") {
  SweepRig r;
  CHECK(r.control(r.wire(r.env, "out", r.wt, "fold")));
  // A knob; the note outputs; a velocity × an envelope (a VCA fed by one).
  const DeviceId knob = r.block(std::string(kValueDevice));
  CHECK(r.control(r.wire(knob, std::string(kValueOutput), r.wt, "warp")));
  const WireId note = r.edit(ops::connectNoteWire(r.doc(), r.store.ids(), r.t, "velocity", r.wt, "drive")).wires.at(0);
  CHECK(r.control(note));
  const DeviceId mul = r.atom("mul"), vel = r.atom("voice.velocity");
  (void)r.wire(r.env, "out", mul, "a");
  (void)r.wire(vel, "out", mul, "b");
  const WireId product = r.wire(mul, "out", r.wt, "bias");
  CHECK(r.control(product));
  // An oscillator anywhere upstream makes it audio: into the arithmetic, then into the envelope's own input.
  const DeviceId osc = r.atom("sine_hz");
  CHECK_FALSE(r.control(r.wire(osc, "out", r.wt, "pd")));
  const WireId toMul = r.wire(osc, "out", mul, "a");
  CHECK_FALSE(r.control(product));
  r.edit(ops::deleteWires(r.doc(), std::vector<WireId>{toMul}));
  CHECK(r.control(product));
  const WireId toEnv = r.wire(osc, "out", r.env, "in");
  CHECK_FALSE(r.control(product));
  r.edit(ops::deleteWires(r.doc(), std::vector<WireId>{toEnv}));
  // A loop through the arithmetic ends (what reaches it is still only control); a phase accumulator in one is refused.
  const DeviceId add = r.atom("add"), z = r.atom("z1");
  (void)r.wire(r.env, "out", add, "a");
  (void)r.wire(add, "out", z, "x");
  (void)r.wire(z, "out", add, "b");
  const WireId looped = r.wire(add, "out", r.wt, "sync");
  CHECK(r.control(looped));
  // Through a group: what reaches its Out, and that through its In.
  const DeviceId box = r.edit(ops::addDevice(r.doc(), r.store.ids(), r.t, std::string(kGroupDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  r.edit(ops::setDeviceGroup(r.doc(), r.store.ids(), &library(), box, r.g));
  const DeviceId neg = r.block("atom:neg", box);
  (void)r.wire(box, std::string(kGroupInPort), neg, "x");
  (void)r.wire(neg, "out", box, std::string(kGroupOutPort));
  (void)r.wire(r.env, "out", box, std::string(kMainPort));
  const WireId boxed = r.wire(box, std::string(kMainPort), r.wt, "phase");
  CHECK(r.control(boxed));
  const WireId audio = r.wire(osc, "out", box, std::string(kMainPort));
  CHECK_FALSE(r.control(boxed));
  r.edit(ops::deleteWires(r.doc(), std::vector<WireId>{audio}));
  CHECK(r.control(boxed));
}

TEST_CASE("meta devices (AQ.11): an Envelope on the Wavetable's fold plays a swept table; what takes it to the live path") {
  SweepRig r;
  const WireId w = r.wire(r.env, "out", r.wt, "fold");
  CHECK(r.swept());
  // The fold's own knob, the baked controls beside it and the position are param edits: only tables are rebuilt.
  for (const auto& [name, value] : {std::pair{"fold", 0.2}, std::pair{"warp", 0.4}, std::pair{"position", 0.3}}) {
    CAPTURE(name);
    r.set(name, value);
    CHECK_FALSE(r.store.lastChanges().structural());
  }
  CHECK(r.swept());
  // A resting value control that leaves 0 is a second axis: a recompile into the live path; there its moves are param
  // edits again; back at 0 the table returns. Undo and redo cross the same line.
  r.set("drive", 0.25);
  CHECK(r.store.lastChanges().structural());
  CHECK_FALSE(r.swept());
  r.set("drive", 0.5);
  CHECK_FALSE(r.store.lastChanges().structural());
  r.set("drive", 0.0);
  CHECK(r.store.lastChanges().structural());
  CHECK(r.swept());
  REQUIRE(r.store.undo());
  CHECK(r.store.lastChanges().structural());
  CHECK_FALSE(r.swept());
  REQUIRE(r.store.redo());
  CHECK(r.swept());
  // A second driven value control; a driven position; an oscillator added to the same fold: the live path.
  const WireId bias = r.wire(r.env, "out", r.wt, "bias");
  CHECK_FALSE(r.swept());
  r.edit(ops::deleteWires(r.doc(), std::vector<WireId>{bias}));
  CHECK(r.swept());
  const WireId pos = r.wire(r.env, "out", r.wt, "pos");
  CHECK_FALSE(r.swept());
  r.edit(ops::deleteWires(r.doc(), std::vector<WireId>{pos}));
  const DeviceId osc = r.atom("sine_hz");
  const WireId fm = r.wire(osc, "out", r.wt, "fold");
  CHECK_FALSE(r.swept());
  r.edit(ops::deleteWires(r.doc(), std::vector<WireId>{fm}));
  CHECK(r.swept());
  // A chosen oversampling asks for the live path.
  r.edit(ops::setMetaSetting(r.doc(), r.wt, "", "wavetable", "os", 3.0));
  CHECK_FALSE(r.swept());
  r.edit(ops::setMetaSetting(r.doc(), r.wt, "", "wavetable", "os", 0.0));
  CHECK(r.swept());
  // An automation lane is a control too; nothing driven: one baked table, and the drive's edits are param edits.
  r.edit(ops::deleteWires(r.doc(), std::vector<WireId>{w}));
  auto lane = std::make_shared<AutomationLane>();
  lane->id = r.store.ids().lane();
  lane->param = ParamRef::device(r.wt, "fold");
  lane->paramName = "fold";
  REQUIRE(r.store.dispatch(AddAutomationLane{r.t, lane}).ok());
  CHECK(r.swept());
  r.set("bias", -0.5);
  CHECK(r.store.lastChanges().structural());
  CHECK_FALSE(r.swept());
  r.set("bias", 0.0);
  CHECK(r.swept());
}
