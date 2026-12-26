// TX.patching / MD.1 (docs/plans/MD.md, model.h "Modulation wires"): the document side — wire laws (a user's cable into
// a knob Depth, Raw elsewhere; Raw for the programmatic builder), the file, the declared ranges and the normalisation, wires from any output into params and inputs,
// TX.all-free: blocks off the main path (takeOffPath, the file, trackStages). GU.11: blocks only — the LFO module's
// main output is the source; the targets are native engines (an Envelope "env" on the path: attack curved, sustain
// linear; a Wavetable "wt"), atom blocks and modules.
#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/document/wire_depth.h"
#include "pq/meta/type.h"
#include "../support/blocks.h"
#include "../project_text.h"

using namespace pq::doc;
using pq::Result;

namespace {

std::string stdlibDir() { return std::string(PQ_TEST_DATA_DIR) + "/../stdlib"; }

DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(stdlibDir());
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// A MIDI track: its instrument a Wavetable engine in an instrument group (inst; test_blocks::addEngineInstrument: no
// knob curves, so the project may be relabelled as an older schema), an LFO (a Wavetable engine off the path: its
// `out` is the modulation source) and an Envelope engine after the instrument (env).
struct Doc {
  DocumentStore store;
  TrackId keys;
  DeviceId inst, lfo, env;
  Doc() {
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "Keys");
    REQUIRE(t.ok());
    REQUIRE(store.dispatch(t->command).ok());
    keys = t->tracks.at(0);
    inst = test_blocks::addEngineInstrument(store, keys, "wavetable", library(), true);  // (relabelled as schema 12)
    auto o = ops::addMetaDevice(*store.current(), store.ids(), keys, "wavetable", ops::kOffPath);
    REQUIRE(o.ok());
    REQUIRE(store.dispatch(o->command).ok());
    lfo = o->devices.at(0);
    env = engine("envelope");
  }
  DeviceId add(std::string patch, uint32_t slot = kAppend) {
    auto e = ops::addDevice(*store.current(), store.ids(), keys, std::move(patch), DeviceKind::AudioEffect, slot);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return e->devices.at(0);
  }
  // A native engine spliced in at the path's end (after the instrument group).
  DeviceId engine(const char* type) { return test_blocks::appendEngineAfter(store, keys, type); }
  WireId run(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return e->wires.empty() ? WireId{} : e->wires.at(0);
  }
  const Project& doc() const { return *store.current(); }
};

LoweredProject lowerDoc(const Project& p) {
  LowerOptions o;
  o.library = &library().library();
  o.devices = &library();
  o.slotOf = [](TrackId) { return 0u; };
  auto r = lower(p, o);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  return std::move(*r);
}

WireStatus statusOf(const LoweredProject& l, WireId w) {
  for (const WireState& s : l.wires)
    if (s.id == w) return s.status;
  FAIL("no state for the wire");
  return WireStatus::Invalid;
}

}  // namespace

TEST_CASE("wire laws: a Raw wire adds in units and has no depth; a Depth wire keeps its depth and polarity") {
  Doc d;
  const WireId add = d.run(ops::connectWire(d.doc(), d.store.ids(), d.lfo, "out", d.env, "attack"));
  const WireId depth = d.run(ops::connectDepthWire(d.doc(), d.store.ids(), d.lfo, "out", d.env, "sustain", 0.4));
  const Wire* a = findWire(d.doc(), add);
  const Wire* t = findWire(d.doc(), depth);
  REQUIRE(a != nullptr);
  REQUIRE(t != nullptr);
  CHECK(a->law == WireLaw::Raw);
  CHECK(a->amount == 1.0);
  CHECK_FALSE(a->bipolar);
  CHECK(t->law == WireLaw::Depth);
  CHECK(t->amount == 0.4);
  CHECK(t->bipolar);  // a wave (±1) is naturally bipolar
  // A Raw wire has no depth or polarity to set or automate.
  CHECK_FALSE(ops::setWireAmount(d.doc(), add, 0.3).ok());
  CHECK_FALSE(d.store.dispatch(SetWireAmount{add, 0.3}).ok());
  CHECK_FALSE(ops::setWirePolarity(d.doc(), add, true).ok());
  CHECK_FALSE(d.store.dispatch(SetWirePolarity{add, true}).ok());
  CHECK(ops::setWireAmount(d.doc(), depth, -0.2).ok());
  AutomationLane lane;
  lane.id = d.store.ids().lane();
  lane.param = ParamRef::wireAmount(add);
  CHECK_FALSE(d.store.dispatch(AddAutomationLane{d.keys, std::make_shared<const AutomationLane>(lane)}).ok());
  // Lowering: the Raw wire has no depth params, its tap is in its curve's domain; the Depth one has its depth, scale and
  // offset params (`w<id>`, `wk<id>`, `wc<id>`) and a position tap.
  const LoweredProject l = lowerDoc(d.doc());
  CHECK(statusOf(l, add) == WireStatus::Lowered);
  CHECK(statusOf(l, depth) == WireStatus::Lowered);
  auto has = [&](WireId w, const char* suffix) {
    for (const LoweredParam& p : l.params)
      if (p.key == "wire" + std::to_string(w.value) + suffix) return true;
    return false;
  };
  for (const char* k : {":amount", ":scale", ":offset"}) {
    CHECK_FALSE(has(add, k));
    CHECK(has(depth, k));
  }
  REQUIRE(l.taps.size() == 2);
  // attack is on its declared Exp0 curve, so the Raw wire adds in knob position (GU.1; its tap too).
  for (const ModulationTap& tap : l.taps) CHECK(tap.domain == ModulationTap::Domain::Position);
  // The law toggles (the cable menu's Raw): structural; to Depth it takes depth 0.5 and the source's natural polarity.
  d.run(ops::setWireLaw(d.doc(), add, WireLaw::Depth));
  CHECK(findWire(d.doc(), add)->law == WireLaw::Depth);
  CHECK(findWire(d.doc(), add)->amount == kDefaultWireAmount);
  CHECK(findWire(d.doc(), add)->bipolar);
  d.run(ops::setWireLaw(d.doc(), add, WireLaw::Raw));
  CHECK(findWire(d.doc(), add)->law == WireLaw::Raw);
  CHECK(findWire(d.doc(), add)->amount == 1.0);
}

TEST_CASE("wire laws (MD.1): a user's cable into a knob is a Depth cable (BR.AL: from Hz too, as a pitch); into an input or a main port, Raw") {
  Doc d;
  const DeviceId util = d.engine("wavetable");
  Wire knob;
  knob.from = d.env;
  knob.port = "out";
  knob.to = util;
  knob.param = "position";
  const WireId k = d.run(ops::connect(d.doc(), d.store.ids(), knob));
  CHECK(findWire(d.doc(), k)->law == WireLaw::Depth);
  CHECK(findWire(d.doc(), k)->amount == kDefaultWireAmount);
  CHECK_FALSE(findWire(d.doc(), k)->bipolar);  // an envelope is unipolar (0 … 1)
  Wire input = knob;
  input.param = "pos";  // the Wavetable's position INPUT
  input.from = d.lfo;
  const WireId i = d.run(ops::connect(d.doc(), d.store.ids(), input));
  CHECK(findWire(d.doc(), i)->law == WireLaw::Raw);
  Wire hz;
  hz.noteSource = d.keys;
  hz.port = "hz";
  hz.to = util;
  hz.param = "fold";
  const WireId h = d.run(ops::connect(d.doc(), d.store.ids(), hz));
  // BR.AL (was Raw: "Hz is a physical unit"): Hz declares a pitch range now, so keytracking is a Depth cable like any
  // other — bipolar around middle C (adding raw Hz to a knob that is not in Hz pinned it at the top).
  CHECK(findWire(d.doc(), h)->law == WireLaw::Depth);
  CHECK(findWire(d.doc(), h)->bipolar);
  Wire vel = hz;
  vel.port = "velocity";
  vel.param = "warp";
  const WireId v = d.run(ops::connect(d.doc(), d.store.ids(), vel));
  CHECK(findWire(d.doc(), v)->law == WireLaw::Depth);
  CHECK_FALSE(findWire(d.doc(), v)->bipolar);
  // A cable into an input cannot become a Depth cable.
  CHECK_FALSE(ops::setWireLaw(d.doc(), i, WireLaw::Depth).ok());
  // Declared ranges: an envelope 0 … 1, a wave ±1, a gate / velocity 0 … 1, Hz a pitch (middle C ± 5 octaves).
  CHECK(declaredRange(d.doc(), *findWire(d.doc(), k)) == SourceRange{0.0, 1.0});
  CHECK(declaredRange(d.doc(), *findWire(d.doc(), i)) == SourceRange{-1.0, 1.0});
  CHECK(declaredRange(d.doc(), *findWire(d.doc(), v)) == SourceRange{0.0, 1.0});
  CHECK(declaredRange(d.doc(), *findWire(d.doc(), h)) == pitchRange());
  CHECK(pitchRange().pitch);
  CHECK(pitchRange().lo == doctest::Approx(kPitchCentreHz / 32.0));
  CHECK(pitchRange().hi == doctest::Approx(kPitchCentreHz * 32.0));
  // An instrument group's In (the note) is a pitch too; a wave's output is not.
  {
    Wire in;
    in.from = d.inst;
    in.port = std::string(kGroupInPort);
    CHECK(declaredRange(d.doc(), in) == pitchRange());
  }
  // A pitch's normalisation is in cents from middle C: ±6000 → ±1 (bipolar), → 0 … 1 (unipolar).
  {
    const DepthMap pb = depthMap(pitchRange(), true), pu = depthMap(pitchRange(), false);
    CHECK(pb.scale * 6000.0 == doctest::Approx(1.0));
    CHECK(pb.offset == 0.0);
    CHECK(pu.scale * 6000.0 + pu.offset == doctest::Approx(1.0));
    CHECK(pu.offset == doctest::Approx(0.5));
  }
  // The normalisation: unipolar maps [lo, hi] to [0, 1], bipolar to [−1, 1].
  const DepthMap u = depthMap(SourceRange{0.0, 1.0}, false), b = depthMap(SourceRange{0.0, 1.0}, true);
  CHECK(u.scale == 1.0);
  CHECK(u.offset == 0.0);
  CHECK(b.scale == 2.0);
  CHECK(b.offset == -1.0);
  const DepthMap wu = depthMap(SourceRange{-1.0, 1.0}, false), wb = depthMap(SourceRange{-1.0, 1.0}, true);
  CHECK(wu.scale == 0.5);
  CHECK(wu.offset == 0.5);
  CHECK(wb.scale == 1.0);
  CHECK(wb.offset == 0.0);
}

TEST_CASE("wire laws: any output into any param or input; a Depth wire into an input adds raw") {
  Doc d;
  const DeviceId util = d.engine("wavetable");
  const DeviceId cmp = d.add("atom:gt", ops::kOffPath);  // a bool output
  // An effect's main output (an `out`, not an export) into a param and into another device's audio input.
  const WireId outToParam = d.run(ops::connectWire(d.doc(), d.store.ids(), d.env, "out", util, "position"));
  const WireId outToInput = d.run(ops::connectWire(d.doc(), d.store.ids(), d.inst, std::string(kMainPort), util, "pos"));
  // A Depth wire into a param plays; into an input it adds raw (an input has no knob). GU.9: from an `out` too.
  const WireId depthOut = d.run(ops::connectDepthWire(d.doc(), d.store.ids(), d.env, "out", util, "fold", 0.5));
  const WireId depthIn = d.run(ops::connectDepthWire(d.doc(), d.store.ids(), d.lfo, "out", util, "x", 0.5));
  // TX.bool-real: a bool output (a comparison's) is a signal, its 0 / 1; a const input (a setting) is not a target.
  const WireId done = d.run(ops::connectWire(d.doc(), d.store.ids(), cmp, "out", util, "warp"));
  const WireId setting = d.run(ops::connectWire(d.doc(), d.store.ids(), d.lfo, "out", util, "mode"));
  const LoweredProject l = lowerDoc(d.doc());
  CHECK(statusOf(l, outToParam) == WireStatus::Lowered);
  CHECK(statusOf(l, outToInput) == WireStatus::Lowered);
  CHECK(statusOf(l, depthOut) == WireStatus::Lowered);
  CHECK(statusOf(l, depthIn) == WireStatus::Lowered);
  CHECK(statusOf(l, done) == WireStatus::Lowered);
  CHECK(statusOf(l, setting) == WireStatus::Invalid);
  // The Envelope's output into a later engine's param is no loop; that engine's output back into the Envelope's input
  // is one.
  const WireId back = d.run(ops::connectWire(d.doc(), d.store.ids(), util, "out", d.env, "in"));
  CHECK(statusOf(lowerDoc(d.doc()), back) == WireStatus::Delayed);
}

TEST_CASE("wire laws: the file writes a Depth wire's law, depth and polarity") {
  Doc d;
  d.run(ops::connectDepthWire(d.doc(), d.store.ids(), d.lfo, "out", d.env, "attack", 0.4, true));
  d.run(ops::connectDepthNoteWire(d.doc(), d.store.ids(), d.keys, "velocity", d.env, "sustain", -0.25, true));
  const DeviceId util = d.engine("wavetable");
  Result<std::string> text = pq::test::spaced(serializeProject(d.doc()));
  REQUIRE(text.ok());
  CHECK(text->find("\"law\": \"depth\"") != std::string::npos);
  CHECK(text->find("\"bipolar\": true") != std::string::npos);
  Result<LoadedProject> depthBack = parseProject(*text);
  REQUIRE(depthBack.ok());
  CHECK(*depthBack->project == d.doc());
  // A Raw wire is written without "law", "amount" and "bipolar"; reading one with an amount or a polarity is refused,
  // as is a Depth wire without an amount, and the laws MD.1 deleted ("travel", "units").
  const WireId w = d.run(ops::connectWire(d.doc(), d.store.ids(), d.lfo, "out", util, "position"));
  Result<std::string> now = serializeProject(d.doc());
  REQUIRE(now.ok());
  nlohmann::json k = nlohmann::json::parse(*now);
  nlohmann::json* added = nullptr;
  for (nlohmann::json& x : k["wires"])
    if (x["id"] == w.value) added = &x;
  REQUIRE(added != nullptr);
  CHECK_FALSE(added->contains("law"));
  CHECK_FALSE(added->contains("amount"));
  CHECK_FALSE(added->contains("bipolar"));
  Result<LoadedProject> back = parseProject(*now);
  REQUIRE(back.ok());
  CHECK(*back->project == d.doc());
  (*added)["amount"] = 0.5;
  CHECK_FALSE(parseProject(k.dump(2)).ok());
  added->erase("amount");
  (*added)["bipolar"] = true;
  CHECK_FALSE(parseProject(k.dump(2)).ok());
  added->erase("bipolar");
  (*added)["law"] = "depth";
  CHECK_FALSE(parseProject(k.dump(2)).ok());
  for (const char* gone : {"travel", "units", "add", "bend"}) {
    (*added)["law"] = gone;
    (*added)["amount"] = 0.5;
    CHECK_FALSE(parseProject(k.dump(2)).ok());
  }
}

TEST_CASE("TX.all-free: blocks off the main path — taken off it in one undo step, out of the flow, called, in the file") {
  Doc d;
  const DeviceId mod = test_blocks::appendEngineAfter(d.store, d.keys, "wavetable");
  const DeviceId sat = test_blocks::appendAfter(d.store, d.keys, "atom:tanh");
  const DeviceId devs[] = {mod, sat};
  auto e = ops::takeOffPath(d.doc(), d.store.ids(), nullptr, devs);
  REQUIRE(e.ok());
  const size_t steps = d.store.history().entries().size();
  REQUIRE(d.store.dispatch(e->command).ok());
  CHECK(d.store.history().entries().size() == steps + 1);
  const Track& t = *findTrackPtr(d.doc(), d.keys);
  const MainPath path = mainPath(d.doc(), t);
  CHECK_FALSE(path.contains(mod));
  CHECK_FALSE(path.contains(sat));
  REQUIRE(path.blocks.size() == 2);  // the instrument → the Envelope (the path closed up where they were)
  CHECK(path.blocks[1]->id == d.env);
  CHECK(path.complete);
  // trackStages lists them but leaves them out of the flow: the Envelope receives the instrument's audio.
  const std::vector<ChainStage> st = trackStages(d.doc(), t);
  auto stageOf = [&](DeviceId id) -> const ChainStage* {
    for (const ChainStage& x : st)
      if (x.device->id == id) return &x;
    return nullptr;
  };
  REQUIRE(stageOf(d.env) != nullptr);
  CHECK(stageOf(d.env)->in == ChainSignal::Audio);
  CHECK_FALSE(stageOf(d.env)->offPath);
  for (const DeviceId x : {mod, sat, d.lfo}) {
    REQUIRE(stageOf(x) != nullptr);
    CHECK(stageOf(x)->offPath);
    CHECK(stageOf(x)->in == ChainSignal::None);
  }
  // The lowering calls them (the views draw them) but they are not on the path.
  const LoweredProject l = lowerDoc(d.doc());
  const pq::graph::Patch& tp = *l.graph.tracks.at(0).patch;
  CHECK(tp.findByName("d" + std::to_string(mod.value)).has_value());
  CHECK(tp.findByName("d" + std::to_string(sat.value)).has_value());
  CHECK(l.missingDevices.empty());
  // The file keeps the wiring (there is no "free" flag any more); undo puts them back on the path.
  Result<std::string> text = serializeProject(d.doc());
  REQUIRE(text.ok());
  CHECK(text->find("\"free\"") == std::string::npos);
  Result<LoadedProject> back = parseProject(*text);
  REQUIRE(back.ok());
  CHECK(*back->project == d.doc());
  REQUIRE(d.store.undo());
  CHECK(mainPath(d.doc(), *findTrackPtr(d.doc(), d.keys)).contains(mod));
  CHECK(mainPath(d.doc(), *findTrackPtr(d.doc(), d.keys)).contains(sat));
}

TEST_CASE("TX.all-free: a meta device taken off the path no longer takes the notes; the next one on the path does") {
  DocumentStore store;
  auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "Keys");
  REQUIRE(t.ok());
  REQUIRE(store.dispatch(t->command).ok());
  const TrackId keys = t->tracks.at(0);
  {  // the default instrument group out: the path empty (source → mixer)
    const DeviceId inst = mainPath(*store.current(), *findTrackPtr(*store.current(), keys)).blocks.at(0)->id;
    auto del = ops::deleteDevices(*store.current(), std::vector<DeviceId>{inst});
    REQUIRE(del.ok());
    REQUIRE(store.dispatch(del->command).ok());
    REQUIRE(mainPath(*store.current(), *findTrackPtr(*store.current(), keys)).blocks.empty());
  }
  auto a = ops::addMetaDevice(*store.current(), store.ids(), keys, "envelope", 0);  // takes the notes (GU.4: was a PA)
  REQUIRE(a.ok());
  REQUIRE(store.dispatch(a->command).ok());
  auto b = ops::addMetaDevice(*store.current(), store.ids(), keys, "wavetable");
  REQUIRE(b.ok());
  REQUIRE(store.dispatch(b->command).ok());
  const DeviceId pa = a->devices.at(0), wt = b->devices.at(0);
  CHECK(trackStages(*store.current(), *findTrackPtr(*store.current(), keys)).at(0).in == ChainSignal::Notes);
  auto off = ops::takeOffPath(*store.current(), store.ids(), nullptr, std::vector<DeviceId>{pa});
  REQUIRE(off.ok());
  REQUIRE(store.dispatch(off->command).ok());
  const std::vector<ChainStage> st = trackStages(*store.current(), *findTrackPtr(*store.current(), keys));
  REQUIRE(st.size() == 2);
  CHECK(st[0].device->id == wt);
  CHECK(st[0].in == ChainSignal::Notes);  // the Wavetable takes the note source
  CHECK(st[1].offPath);
  REQUIRE(store.undo());
  CHECK(trackStages(*store.current(), *findTrackPtr(*store.current(), keys)).at(0).device->id == pa);
}

// TL.1 (SPEC §15 2026-11-08 "track lanes in the circuit view"): a source wire's tap (where its cable leaves the track's
// lane in the project patch view) — one undo step, view only (a Meta change: never a compile), saved and read back; a
// wire from a device has none.
TEST_CASE("TL.1: a source wire's tap is a Meta edit, saved with the wire; a device's wire has none") {
  Doc d;
  const Wire* notes = nullptr;
  for (const Wire& w : wiresOf(*d.store.current()))
    if (w.fromNoteSource() && w.noteSource == d.keys) notes = &w;
  REQUIRE(notes != nullptr);
  const WireId id = notes->id;
  CHECK_FALSE(notes->tap.has_value());
  const size_t h0 = d.store.history().cursor();
  REQUIRE(d.store.dispatch(SetWireTap{id, 132.0f}).ok());
  CHECK(d.store.lastChanges().metaOnly());
  CHECK(d.store.history().cursor() == h0 + 1);
  REQUIRE(findWire(*d.store.current(), id)->tap.has_value());
  CHECK(*findWire(*d.store.current(), id)->tap == 132.0f);
  // Saved and read back.
  auto text = serializeProject(*d.store.current(), d.store.view());
  REQUIRE(text.ok());
  CHECK(text->find("\"tap\"") != std::string::npos);
  LoadOptions lo;
  auto back = parseProject(*text, lo);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? "" : back.error().message));
  REQUIRE(findWire(*back->project, id) != nullptr);
  CHECK(findWire(*back->project, id)->tap == std::optional<float>(132.0f));
  // Cleared (back to the view's default), undone, redone.
  REQUIRE(d.store.dispatch(SetWireTap{id, std::nullopt}).ok());
  CHECK_FALSE(findWire(*d.store.current(), id)->tap.has_value());
  REQUIRE(d.store.undo());
  CHECK(findWire(*d.store.current(), id)->tap == std::optional<float>(132.0f));
  // Refused: a wire from a device, a non-finite tap.
  const Wire* dev = nullptr;
  for (const Wire& w : wiresOf(*d.store.current()))
    if (!w.fromNoteSource()) dev = &w;
  REQUIRE(dev != nullptr);
  CHECK_FALSE(d.store.dispatch(SetWireTap{dev->id, 10.0f}).ok());
  CHECK_FALSE(d.store.dispatch(SetWireTap{id, std::numeric_limits<float>::infinity()}).ok());
}

// CB.1 (model.h WireRoute; docs/plans/CB.md): a cable's route — the offsets of its orthogonal path's free segments, one
// WireRoute per drawn stretch — is view-only state on the wire: SetWireRoute is a Meta edit of any number of wires in
// one undo step, saved as "route" and read back, trimmed of trailing automatic stretches, refused when not finite.
TEST_CASE("CB.1: a cable's route is a Meta edit of several wires at once, saved with the wire; automatic is no entry") {
  Doc d;
  std::vector<WireId> ids;
  for (const Wire& w : wiresOf(*d.store.current())) ids.push_back(w.id);
  REQUIRE(ids.size() >= 2);
  const WireId a = ids[0], b = ids[1];
  CHECK(findWire(*d.store.current(), a)->route.empty());
  const size_t h0 = d.store.history().cursor();
  const Snapshot before = d.store.current();
  // Two wires, one command: one undo step, Meta only (never a compile).
  REQUIRE(d.store.dispatch(SetWireRoute{{{a, {WireRoute{24.0f, 0.0f, 0.0f, 0.0f}}}, {b, {WireRoute{}, WireRoute{0.0f, 6.0f, -40.0f, -3.5f}}}}}).ok());
  CHECK(d.store.lastChanges().metaOnly());
  CHECK(d.store.history().cursor() == h0 + 1);
  CHECK(d.store.lastChanges().wires.size() == 2);
  CHECK(findWire(*d.store.current(), a)->route == std::vector<WireRoute>{WireRoute{24.0f, 0.0f, 0.0f, 0.0f}});
  REQUIRE(findWire(*d.store.current(), b)->route.size() == 2);  // (its first stretch automatic, its second routed)
  CHECK(findWire(*d.store.current(), b)->route[1].rail == -40.0f);
  // Saved and read back.
  auto text = serializeProject(*d.store.current(), d.store.view());
  REQUIRE(text.ok());
  CHECK(text->find("\"route\"") != std::string::npos);
  LoadOptions lo;
  auto back = parseProject(*text, lo);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? "" : back.error().message));
  CHECK(findWire(*back->project, a)->route == findWire(*d.store.current(), a)->route);
  CHECK(findWire(*back->project, b)->route == findWire(*d.store.current(), b)->route);
  // The same routes again: no change, no step. Trailing automatic stretches are dropped; all automatic: no entry.
  REQUIRE(d.store.dispatch(SetWireRoute{{{a, {WireRoute{24.0f, 0.0f, 0.0f, 0.0f}, WireRoute{}}}}}).ok());
  CHECK(d.store.history().cursor() == h0 + 1);
  REQUIRE(d.store.dispatch(SetWireRoute{{{b, {WireRoute{}, WireRoute{}}}}}).ok());
  CHECK(findWire(*d.store.current(), b)->route.empty());
  CHECK(d.store.history().cursor() == h0 + 2);
  REQUIRE(d.store.undo());
  REQUIRE(d.store.undo());
  CHECK(d.store.current() == before);
  auto plain = serializeProject(*d.store.current(), d.store.view());
  REQUIRE(plain.ok());
  CHECK(plain->find("\"route\"") == std::string::npos);
  // Refused whole: an unknown wire, a non-finite or huge offset, too many stretches.
  CHECK_FALSE(d.store.dispatch(SetWireRoute{{{a, {WireRoute{5.0f, 0.0f, 0.0f, 0.0f}}}, {WireId{0x7FFFFFF0u}, {WireRoute{1.0f, 0.0f, 0.0f, 0.0f}}}}}).ok());
  CHECK(findWire(*d.store.current(), a)->route.empty());
  CHECK_FALSE(d.store.dispatch(SetWireRoute{{{a, {WireRoute{std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f, 0.0f}}}}}).ok());
  CHECK_FALSE(d.store.dispatch(SetWireRoute{{{a, {WireRoute{0.0f, 0.0f, 2.0e5f, 0.0f}}}}}).ok());
  CHECK_FALSE(d.store.dispatch(SetWireRoute{{{a, std::vector<WireRoute>(kMaxWireRouteHops + 1, WireRoute{1.0f, 0.0f, 0.0f, 0.0f})}}}).ok());
  CHECK(d.store.history().cursor() == h0);
}

// MD.5 (audit #7): an atom block's output is bounded where its atom bounds it. The Phase Accumulator module's Out is
// amp · frac(phasor + phase) — 0 … 1 — so a cable from it into a knob is unipolar over the whole depth (it was read as
// ±1: a ring to both sides at half the span, for a source that only moves one way).
TEST_CASE("wire laws (MD.5): the Phase Accumulator's Out is a 0 … 1 source — a new cable from it is unipolar, its map 1 · s + 0") {
  Doc d;
  PhaseAccumulatorRoles pa;
  const BlockSet set = phaseAccumulatorBlocks(d.store.ids(), {}, &pa);
  auto e = ops::pasteBlocks(d.doc(), d.store.ids(), d.keys, set);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(d.store.dispatch(e->command).ok());
  const DeviceId group = e->devices.at(0);
  REQUIRE(isGroupDevice(*findDevice(d.doc(), group).device));
  Wire w;
  w.from = group;
  w.port = std::string(kMainPort);
  w.to = d.env;
  w.param = "attack";
  const WireId id = d.run(ops::connect(d.doc(), d.store.ids(), w));
  const Wire* made = findWire(d.doc(), id);
  REQUIRE(made != nullptr);
  CHECK(made->law == WireLaw::Depth);
  CHECK_FALSE(made->bipolar);
  CHECK(declaredRange(d.doc(), *made) == SourceRange{0.0, 1.0});
  const DepthMap m = depthMap(declaredRange(d.doc(), *made), made->bipolar);
  CHECK(m.scale == 1.0);
  CHECK(m.offset == 0.0);
}

// BR20.B (ticket 2026-12-20_13-16-44, fixture tests/app/fixtures/br20b_lane_knob): Basic Synth In → a Matrix (8 lanes)
// → the Phase Accumulator's Frequency knob. The Matrix passes the note's Hz on, but its output's range is not declared
// a pitch: normalised as ±1, the default depth threw the knob to 20 kHz. A new such cable starts at depth 0; a declared
// pitch (the In itself) keeps the keytracking law; a source that carries no Hz keeps the default depth. The Phase
// Accumulator, reached by that lane cable on a control, is on the 8 lanes (its controls get lane tabs).
TEST_CASE("BR20.B: a note's Hz passed on by a Matrix onto a knob starts at depth 0; the module it reaches on a control "
          "is on the lane cable") {
  auto r = loadProject(std::string(PQ_TEST_DATA_DIR) + "/app/fixtures/br20b_lane_knob");
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  const Project& p = *r->project;
  constexpr DeviceId kSynth{5}, kPhaseAcc{6}, kFrequency{7}, kMatrix{46}, kAmplitude{9};
  // The lane cable onto Frequency (wire 306) puts the Phase Accumulator on 8 lanes: Frequency has 8 lane tabs.
  const LaneWidths widths = laneWidths(p);
  CHECK(widths.onOf(kPhaseAcc) == 8);
  const DeviceLoc f = findDevice(p, kFrequency);
  REQUIRE(f.device != nullptr);
  CHECK(laneTabsWidth(widths, f.list(), *f.device) == 8);
  auto made = [&](DeviceId from, std::string port) {
    Wire w;
    w.from = from;
    w.port = std::move(port);
    w.to = kFrequency;
    w.param = std::string(kValueParam);
    defaultLaw(p, w);
    return w;
  };
  const Wire viaMatrix = made(kMatrix, std::string(kMainPort));
  CHECK(carriesNoteHz(p, viaMatrix));
  CHECK(viaMatrix.law == WireLaw::Depth);
  CHECK(viaMatrix.amount == 0.0);
  CHECK(viaMatrix.bipolar);
  const Wire fromIn = made(kSynth, std::string(kGroupInPort));  // BR.AL: a pitch, keytracking
  CHECK(declaredRange(p, fromIn).pitch);
  CHECK(fromIn.amount == kDefaultWireAmount);
  const Wire knob = made(kAmplitude, std::string(kValueOutput));  // a value block: no Hz
  CHECK_FALSE(carriesNoteHz(p, knob));
  CHECK(knob.amount == kDefaultWireAmount);
}
