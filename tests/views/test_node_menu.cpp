// TX.node-menu (SPEC §15 2026-11-02 "cables and the node menu"): the catalog (every atom, meta module, stock device and
// rack; project atoms make valid devices), the search (fuzzy, categories, compatibility, typed specs), the menu's keys,
// and every gesture with its undo — Tab spawn (free, at the pointer), a cable dropped on empty space (connected from an
// output), a backwards cable (W) from a param, Z (a VCA at 1) on a chain cable and on a wire, Tab insert (in and out,
// output only; input only at the signature level: no device lacks an output), a block dragged into a cable, dissolve (a free and a
// chain block), Ctrl-release (several targets), push-apart (settled and animated: frames stop), the band growing to hold
// a block, the circuit editor's Tab. Golden: project-node-menu (the menu over the patch view). Perf: opening the menu
// with the full catalog.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "all_free_helpers.h"
#include "pq/core/alloc_trap.h"
#include "pq/document/drum_kit.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"  // moduleBlocks
#include "pq/document/modules_math.h"
#include "pq/document/lanes.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/graph/atoms.h"
#include "pq/meta/registry.h"
#include "pq/document/note_devices.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/document/plugin_devices.h"
#include "pq/views/circuit/cables.h"
#include "pq/views/circuit/circuit_editor.h"
#include "pq/views/circuit/node_catalog.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "../ui/golden_check.h"
#include "../../src/views/src/shell/shell_widgets.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::circuit;
using namespace pq::views::project_patch;

namespace pq::views {
std::vector<doc::PluginRef> demoPluginCatalog();  // pq/views/browser/demo_index.h (its pq::library would clash with library() here)
}

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// "Keys": the default instrument group → a gain block (`util`: x · g) → a tanh block (`sat`), with a free LFO module whose
// output (its group's `y`) drives the gain block's `g`; "Bass" under it (the default instrument group). GU.11: the stock
// Utility and Saturator were leaves with param pins; their stand-ins here are atom blocks (inputs as pins: x and g, out),
// the LFO is its module (a closed group: its panel, main ports x / y).
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId keys, bass;
  doc::DeviceId synth, util, sat, lfo;
  doc::WireId lfoWire;

  Ui() {
    clearRecentNodes();
    ctx.setDeviceLibrary(&library());
    doc::DocumentStore& st = ctx.store();
    auto run = [&](const doc::ops::EditResult& e) {
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
      REQUIRE(st.dispatch(e->command).ok());
      return *e;
    };
    keys = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys")).tracks.at(0);
    bass = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, keys, "Bass")).tracks.at(0);
    synth = doc::mainPath(*st.current(), *doc::findTrackPtr(*st.current(), keys)).blocks.at(0)->id;
    util = run(doc::ops::addDevice(*st.current(), st.ids(), keys, "atom:gain", doc::DeviceKind::AudioEffect)).devices.at(0);
    sat = run(doc::ops::addDevice(*st.current(), st.ids(), keys, "atom:tanh", doc::DeviceKind::AudioEffect)).devices.at(0);
    lfo = test_blocks::addModule(st, keys, "lfo", doc::ops::kOffPath);
    lfoWire = run(doc::ops::connectWire(*st.current(), st.ids(), lfo, "y", util, "g")).wires.at(0);
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    view().focusBand(keys, false);
    d.tree().layoutNow();
    fit();
    d.tree().setFocus(&view().canvas());
  }
  // The Keys band with room on its right (empty canvas to place nodes on), zoom 1 at most.
  void fit() {
    view().sync();
    const Band& b = pp().bands[pp().bandOf(keys)];
    const ui::IRect r = view().canvas().rect();
    const double span = static_cast<double>(b.x1 + 420.0f - (b.x0 - 40.0f));
    CircuitCanvas::View v;
    v.zoom = std::min({1.0, static_cast<double>(r.w) / span, static_cast<double>(r.h) / static_cast<double>(b.h + 80.0f)});
    v.x = b.x0 - 40.0f;
    v.y = b.y - 40.0f;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }

  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const ProjectPatch& pp() const { return view().patch(); }
  size_t history() const { return ctx.store().history().cursor(); }
  const doc::Track& track(doc::TrackId t) const { return *doc::findTrackPtr(*ctx.doc(), t); }
  const doc::Device* device(doc::DeviceId id) const { return doc::findDevice(*ctx.doc(), id).device; }
  uint32_t node(doc::DeviceId id) const {
    const uint32_t n = pp().nodeOf(id);
    REQUIRE(n != kNone);
    return n;
  }
  Vec2 dev(graph::Point2 w) const { return view().canvas().toDevice(w); }
  Vec2 centre(doc::DeviceId id) const {
    const Node& n = pp().nodes[node(id)];
    return dev({n.x + n.w * 0.5f, n.y + n.h * 0.5f});
  }
  Vec2 outPin(doc::DeviceId id, std::string_view name) const {
    const Node& n = pp().nodes[node(id)];
    const int32_t k = n.output(name);
    REQUIRE(k >= 0);
    // TX.orbit-ports: where the port is drawn (an orbiting main port sits on the block's outline).
    return dev(view().canvas().portWorld(node(id), static_cast<uint32_t>(k), false));
  }
  Vec2 inPin(doc::DeviceId id, std::string_view name) const {
    const Node& n = pp().nodes[node(id)];
    const int32_t k = n.input(name);
    REQUIRE(k >= 0);
    // TX.orbit-ports: where the port is drawn (an orbiting main port sits on the block's outline).
    return dev(view().canvas().portWorld(node(id), static_cast<uint32_t>(k), true));
  }
  // Empty canvas right of the Keys band, level with its spine (world, device).
  graph::Point2 emptyWorld() const {
    const Band& b = pp().bands[pp().bandOf(keys)];
    return {b.x1 + 160.0f, b.y + 60.0f};
  }
  // The model edge of the chain cable a → b, or of a document wire.
  uint32_t chainEdge(doc::DeviceId a, doc::DeviceId b) const {
    for (uint32_t i = 0; i < pp().edges.size(); ++i) {
      const Edge& e = pp().edges[i];
      if (e.kind == EdgeKind::Chain && pp().nodes[e.from].device == a && pp().nodes[e.to].device == b) return i;
    }
    FAIL("no chain cable");
    return kNone;
  }
  uint32_t wireEdge(doc::WireId w) const {
    for (uint32_t i = 0; i < pp().edges.size(); ++i)
      if (pp().edges[i].kind == EdgeKind::Modulation && pp().edges[i].wire == w) return i;
    FAIL("no wire edge");
    return kNone;
  }
  // The drawn cable of document wire `w`, of any kind (a main link too).
  uint32_t cableOf(doc::WireId w) const {
    for (uint32_t i = 0; i < pp().edges.size(); ++i)
      if (pp().edges[i].wire == w && pp().edges[i].drawnTo == kNone) return i;  // (BR22.B: out of the jack, not the lane's lead into it)
    FAIL("no cable for the wire");
    return kNone;
  }
  // Whether nothing but an opened capsule is under device point `m` (its contents are drawn over it).
  bool clear(Vec2 m) const {
    const uint32_t n = view().canvas().nodeAt(m);
    return n == kNone || (pp().nodes[n].group && pp().nodes[n].groupOpen);
  }
  // A device point on the cable of model edge `edge`, found through the canvas's own wire hit test (straight or curved).
  Vec2 onCable(uint32_t edge) const {
    const Edge& e = pp().edges[edge];
    REQUIRE(e.points.size() >= 2);
    float x0 = e.points.front().x, x1 = x0, y0 = e.points.front().y, y1 = y0;
    for (const graph::Point2& p : e.points) x0 = std::min(x0, p.x), x1 = std::max(x1, p.x), y0 = std::min(y0, p.y), y1 = std::max(y1, p.y);
    // First the route's segments (their middles), then a grid over its box.
    for (size_t i = 0; i + 1 < e.points.size(); ++i) {
      const Vec2 m = dev({(e.points[i].x + e.points[i + 1].x) * 0.5f, (e.points[i].y + e.points[i + 1].y) * 0.5f});
      if (view().canvas().edgeAt(m) == edge && clear(m)) return m;
    }
    for (float y = y0 - 40.0f; y <= y1 + 40.0f; y += 2.0f)
      for (float x = x0; x <= x1; x += 2.0f) {
        const Vec2 m = dev({x, y});
        if (view().canvas().edgeAt(m) == edge && clear(m)) return m;
      }
    FAIL("no point on the cable");
    return {};
  }
  NodeMenu* menu() const {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<NodeMenu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  // Searches the open menu and places the entry named `name` (Enter).
  void pick(std::string_view query, std::string_view name) {
    NodeMenu* m = menu();
    REQUIRE(m != nullptr);
    m->setQuery(std::string(query));
    // (A module and a native engine may share a name: the module is preferred.)
    int32_t row = -1;
    for (const bool module : {true, false}) {
      for (int32_t i = 0; row < 0 && i < static_cast<int32_t>(m->rows().size()); ++i) {
        const NodeMenu::Row& r = m->rows()[static_cast<size_t>(i)];
        if (r.kind == NodeMenu::Row::Kind::Entry && m->catalog().entries[r.entry].name == name &&
            (!module || m->catalog().entries[r.entry].key.starts_with(doc::kModuleItemPrefix)))
          row = i;
      }
      if (row >= 0) break;
    }
    REQUIRE_MESSAGE(row >= 0, "no entry " << std::string(name));
    m->setHighlighted(row);
    REQUIRE(d.press("Return") == KeyResult::Widget);
    d.step();
    view().sync();
  }
  std::vector<doc::Wire> wires() const { return doc::wiresOf(*ctx.doc()).vec(); }
  // TX.all-free: a wire names a main port "" (doc::kMainPort); compared by the port it stands for.
  bool wired(doc::DeviceId from, std::string_view out, doc::DeviceId to, std::string_view param) const {
    for (const doc::Wire& w : wires()) {
      if (w.from != from || w.to != to) continue;
      const std::string outName = w.port.empty() ? std::string(view().mainPorts(from).out) : w.port;
      const std::string into = w.param.empty() ? std::string(view().mainPorts(to).in) : w.param;
      if (outName == out && into == param) return true;
    }
    return false;
  }
  // The track's main path (TX.all-free: what the chain was), in signal order.
  std::vector<doc::DeviceId> path(doc::TrackId t) const {
    std::vector<doc::DeviceId> v;
    for (const doc::Device* x : doc::mainPath(*ctx.doc(), track(t)).blocks) v.push_back(x->id);
    return v;
  }
  doc::DeviceId newest() const {
    doc::DeviceId best;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      for (const doc::DevicePtr& d2 : t.devices)
        if (d2->id.value > best.value) best = d2->id;
    });
    // GU.4: a module spawns its group with its blocks after it (at any depth: an Operator's operators are groups of
    // modules): the newest spawn is the outermost group of the newest block.
    if (const doc::DeviceLoc l = doc::findDevice(*ctx.doc(), best); l.device != nullptr && l.device->group.valid())
      best = doc::outermostGroup(l.track->devices, best);
    return best;
  }
};

}  // namespace

TEST_CASE("node catalog: every atom, meta module, stock device and rack; project atoms make valid free devices") {
  const auto circuitCat = nodeCatalog(NodeCatalog::Scope::Circuit, nullptr);
  const auto projectCat = nodeCatalog(NodeCatalog::Scope::Project, &library());
  CHECK(nodeCatalog(NodeCatalog::Scope::Project, &library()) == projectCat);  // built once, shared
  // Every callable atom in the circuit editor's catalog.
  for (const graph::AtomSignature& s : graph::AtomRegistry::builtin().all()) {
    if (s.has(graph::atom_flags::kInternal)) continue;
    CHECK_MESSAGE(circuitCat->find("atom:" + std::string(s.name)) != nullptr, std::string(s.name));
  }
  for (const meta::Type* t : meta::types())
    if (hasFace(*t)) {
      CHECK(circuitCat->find("meta:" + std::string(t->id)) != nullptr);
      // GU.7: in a project an engine with a module is spawned as it (the group around the engine)
      if (doc::moduleOfEngine(t->id) != nullptr) {
        CHECK(projectCat->find("meta:" + std::string(t->id)) == nullptr);
        CHECK(projectCat->find("module:" + std::string(t->id)) != nullptr);
      } else {
        CHECK(projectCat->find("meta:" + std::string(t->id)) != nullptr);
      }
    }
  for (const doc::ModuleInfo& m : doc::moduleInfos()) CHECK(projectCat->find("module:" + std::string(m.key)) != nullptr);
  CHECK(projectCat->find("device:" + std::string(doc::kValueDevice)) != nullptr);  // the value block
  CHECK(projectCat->find("rack:" + std::string(doc::kAudioEffectRack)) != nullptr);
  CHECK(projectCat->find("rack:" + std::string(doc::kInstrumentRack)) != nullptr);
  // The analysers are visualisers; instruments have no main input.
  CHECK(projectCat->find("module:spectrum")->category == NodeCategory::Visualisers);
  CHECK(projectCat->find("module:wavetable")->category == NodeCategory::MetaModules);
  CHECK(projectCat->find("module:operator")->category == NodeCategory::Instruments);
  CHECK(projectCat->find("module:operator")->hasIn);  // (GU.11: an instrument is a group: the notes enter by its main input)
  CHECK(projectCat->find("module:utility")->hasIn);
  CHECK(projectCat->find("module:vca")->hasIn);  // GU.4: the VCA is a module (its group preset)
  CHECK(projectCat->find("meta:vca") == nullptr);
  CHECK(projectCat->find("module:phase_acc")->category == NodeCategory::MetaModules);
  // Every atom offered at the project level is an atom block whose patch resolves (GU.11: "atom:<name>").
  size_t atoms = 0;
  for (const NodeEntry& e : projectCat->entries) {
    if (e.item != NodeItem::Atom) continue;
    ++atoms;
    auto patch = specBlockPatch(e.id);
    REQUIRE_MESSAGE(patch.ok(), e.id << ": " << (patch.ok() ? "" : patch.error().message));
    CHECK(*patch == std::string(doc::kAtomDevicePrefix) + e.id);
    doc::Device d;
    d.id = doc::DeviceId{900 + static_cast<uint32_t>(atoms)};
    d.patch = *patch;
    CHECK_MESSAGE(library().patchOf(d) != nullptr, e.id);
    const doc::DeviceInfo* info = library().infoOf(d);
    REQUIRE_MESSAGE(info != nullptr, e.id);
    CHECK_MESSAGE(info->kind == doc::DeviceKind::AudioEffect, e.id);
  }
  CHECK(atoms >= 40);
}

TEST_CASE("OPT K node catalog: the Drum Machine and the Drum Sequencer are offered only while nothing is shelved") {
  FakeTransport port;
  ViewContext ctx{port};
  for (const bool shelved : {true, false, true}) {
    ctx.setShelved(shelved ? ShelvedViews{} : kNothingShelved);
    const auto c = nodeCatalog(NodeCatalog::Scope::Project, ctx);
    CHECK((c->find("module:drum_machine") == nullptr) == shelved);
    CHECK((c->find("device:note:drum_sequencer") == nullptr) == shelved);
    CHECK(c->find("module:drum_sampler") != nullptr);
    CHECK(c->find("device:note:arpeggiator") != nullptr);
    bool found = false;  // by its name, as one types it
    for (const NodeHit& h : searchNodes(*c, "drum machine", NodeTab::All, NodeFilter::None)) found = found || c->entries[h.entry].name == "Drum Machine";
    CHECK(found != shelved);
  }
}

TEST_CASE("node catalog: typed specs — literals, operators with an operand, atoms, params; main ports from the signature") {
  CHECK(nodeSpecValid("tanh", NodeCatalog::Scope::Project));
  CHECK(nodeSpecValid("0.5", NodeCatalog::Scope::Circuit));
  CHECK(nodeSpecValid("440Hz", NodeCatalog::Scope::Circuit));
  CHECK(nodeSpecValid("* 2", NodeCatalog::Scope::Circuit));
  CHECK(nodeSpecValid("param cutoff = 1kHz", NodeCatalog::Scope::Circuit));
  CHECK_FALSE(nodeSpecValid("* 2", NodeCatalog::Scope::Project));  // GU.11: an operand has no block of its own
  CHECK(nodeSpecValid("meta_wavetable", NodeCatalog::Scope::Project));  // (GU.4: was meta_vca, a module now)
  CHECK_FALSE(nodeSpecValid("in x : audio", NodeCatalog::Scope::Project));  // a port, not a node
  CHECK(nodeSpecValid("in x : audio", NodeCatalog::Scope::Circuit));
  CHECK_FALSE(nodeSpecValid("no_such_thing", NodeCatalog::Scope::Project));
  CHECK_FALSE(nodeSpecValid("* x", NodeCatalog::Scope::Circuit));  // an operand is a literal
  CHECK(splitSpec("* 2").node == "*");
  CHECK(splitSpec("* 2").operand == "2");
  CHECK(splitSpec("-3dB").operand.empty());  // a negative literal, not an operator
  // GU.11: the project places a typed spec only as one atom block; a literal or an operand has no block of its own.
  CHECK_FALSE(specBlockPatch("0.5").ok());
  CHECK_FALSE(specBlockPatch("* 2").ok());
  CHECK_FALSE(nodeSpecValid("0.5", NodeCatalog::Scope::Project));
  REQUIRE(specBlockPatch("tanh").ok());
  CHECK(*specBlockPatch("tanh") == "atom:tanh");
  // The value block (what a literal is now): an output-only block, no main input.
  MainPorts mp = mainPortsOf(graph::subcircuitSignature(doc::valuePatch()), &doc::valuePatch(), false);
  CHECK(mp.in.empty());
  CHECK_FALSE(mp.out.empty());
  // An atom block (`mul`): in and out.
  const graph::Patch* mul = doc::atomBlockPatch("mul");
  REQUIRE(mul != nullptr);
  mp = mainPortsOf(graph::subcircuitSignature(*mul), mul, false);
  CHECK_FALSE(mp.in.empty());
  CHECK_FALSE(mp.out.empty());
  // An input-only signature (no device has one: describeDevice needs an output) has no main output.
  graph::SubcircuitRef sink;
  sink.inputs.push_back({"x", graph::portType(graph::Kind::Real, graph::Rate::Audio), false});
  mp = mainPortsOf(sink, nullptr, false);
  CHECK(mp.in == "x");
  CHECK(mp.out.empty());
  // An instrument takes the notes: no main input.
  graph::SubcircuitRef inst;
  inst.inputs.push_back({"x", graph::portType(graph::Kind::Real, graph::Rate::Audio), false});
  inst.outputs.push_back({"out", graph::portType(graph::Kind::Real, graph::Rate::Audio, graph::Poly::Voice), false});
  CHECK(mainPortsOf(inst, nullptr, true).in.empty());
}

TEST_CASE("node catalog: a module's params are its controls — the constants inside its circuit are not among them") {
  FakeTransport port;
  ViewContext ctx{port};
  const std::shared_ptr<const NodeCatalog> cat = nodeCatalog(NodeCatalog::Scope::Project, ctx);
  REQUIRE(cat != nullptr);
  size_t modules = 0, constants = 0;
  for (const doc::ModuleInfo& m : doc::moduleInfos()) {
    const std::string key = std::string(doc::kModuleItemPrefix) + std::string(m.key);
    const auto e = std::find_if(cat->entries.begin(), cat->entries.end(), [&](const NodeEntry& x) { return x.key == key; });
    if (e == cat->entries.end()) continue;
    ++modules;
    // As many params as value blocks with a range, and none named like one without (a module may have both by one name).
    const doc::BlockSet set = doc::moduleBlocks(m.kind);
    size_t controls = 0;
    for (const doc::DevicePtr& d : set.devices) {
      if (!doc::isValueDevice(*d) || d->group != set.devices.front()->id || d->name == doc::kPaReference) continue;
      const dsp::Curve* c = d->curve(doc::kValueParam);
      if (c == nullptr) continue;
      if (c->min == c->max) ++constants;
      else ++controls;
    }
    CHECK_MESSAGE(e->params.size() == controls, key);
    for (const auto& p : e->params) {
      char* end = nullptr;
      (void)std::strtod(p.name.c_str(), &end);
      CHECK_MESSAGE((p.name.empty() || *end != 0), key << " lists a param named " << p.name);
    }
  }
  CHECK(modules > 10);
  CHECK(constants > 0);  // (there is something to leave out)
}

TEST_CASE("node search: fuzzy over names, aliases and descriptions; categories; compatible first; Recent") {
  const auto c = nodeCatalog(NodeCatalog::Scope::Project, &library());
  auto first = [&](std::string_view q, NodeTab tab = NodeTab::All, NodeFilter f = NodeFilter::None) -> std::string {
    const auto hits = searchNodes(*c, q, tab, f);
    return hits.empty() ? std::string() : c->entries[hits.front().entry].name;
  };
  CHECK(first("wvs") == "Wavetable Synth");  // a subsequence, word starts
  CHECK(first("utl") == "Utility");
  CHECK(first("vca") == "VCA");
  CHECK(first("phase acc") == "Phase Accumulator");  // every term
  CHECK(first("*") == "mul");               // an operator's symbol (alias)
  {  // descriptions (substrings); TM.1: an atom after the modules that match too
    const auto hits = searchNodes(*c, "one-sample delay", NodeTab::All, NodeFilter::None);
    bool z1 = false;
    for (const NodeHit& h : hits) z1 = z1 || c->entries[h.entry].name == "z1";
    CHECK(z1);
  }
  CHECK(first("spectrum", NodeTab::Visualisers) == "Spectrum");
  CHECK(first("utility", NodeTab::Visualisers).empty());  // the tab filters
  CHECK(first("", NodeTab::MidiEffects) == "Arpeggiator");  // AR.1: the note device types (test_arp_placement.cpp)
  // Compatible first: from an output, nodes with an input before the rest (an instrument has none).
  {
    const auto hits = searchNodes(*c, "", NodeTab::All, NodeFilter::WithInput);
    bool seenIncompatible = false;
    for (const NodeHit& h : hits) {
      if (!h.compatible) seenIncompatible = true;
      else CHECK_FALSE(seenIncompatible);
      CHECK(h.compatible == (c->entries[h.entry].hasIn && !c->entries[h.entry].notesIn));  // AR.1: never a Notes input
    }
    CHECK(seenIncompatible);
  }
  // Recent: newest first.
  clearRecentNodes();
  noteRecentNode("module:vca");
  noteRecentNode("module:utility");
  noteRecentNode("module:vca");
  const auto rec = recentNodes();
  const auto hits = searchNodes(*c, "", NodeTab::Recent, NodeFilter::None, rec);
  REQUIRE(hits.size() == 2);
  CHECK(c->entries[hits[0].entry].name == "VCA");
  CHECK(c->entries[hits[1].entry].name == "Utility");
  clearRecentNodes();
}

TEST_CASE("node search (TM.1): atoms are search-only — none with an empty query, after every other category with one") {
  for (const auto scope : {NodeCatalog::Scope::Project, NodeCatalog::Scope::Circuit}) {
    const auto c = nodeCatalog(scope, &library());
    bool anyAtom = false;
    for (const NodeEntry& e : c->entries) anyAtom = anyAtom || e.category == NodeCategory::Atoms;
    REQUIRE(anyAtom);
    // Empty query: no atom in All, Modules or Recent (even one placed recently); All starts with the modules.
    for (const NodeTab t : {NodeTab::All, NodeTab::MetaModules}) {
      const auto hits = searchNodes(*c, "  ", t, NodeFilter::None);
      REQUIRE_FALSE(hits.empty());
      CHECK(c->entries[hits.front().entry].category == NodeCategory::MetaModules);
      for (const NodeHit& h : hits) CHECK(c->entries[h.entry].category != NodeCategory::Atoms);
    }
    clearRecentNodes();
    const NodeEntry* tanh = nullptr;
    for (const NodeEntry& e : c->entries)
      if (e.category == NodeCategory::Atoms && e.name == "tanh") tanh = &e;
    REQUIRE(tanh != nullptr);
    noteRecentNode(tanh->key);
    const auto rec = recentNodes();
    CHECK(searchNodes(*c, "", NodeTab::Recent, NodeFilter::None, rec).empty());
    const auto recQ = searchNodes(*c, "tanh", NodeTab::Recent, NodeFilter::None, rec);  // a query still finds it
    REQUIRE(recQ.size() == 1);
    CHECK(&c->entries[recQ[0].entry] == tanh);
    clearRecentNodes();
    // The exact name first, whatever the case, ahead of the modules that match too.
    for (const std::string_view q : {"tanh", "TANH", "abs"}) {
      const auto hits = searchNodes(*c, q, NodeTab::All, NodeFilter::None);
      REQUIRE_FALSE(hits.empty());
      CHECK_MESSAGE(c->entries[hits.front().entry].category == NodeCategory::Atoms, q << ": " << c->entries[hits.front().entry].name);
      std::string folded(q);
      for (char& ch : folded) ch = static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
      CHECK(c->entries[hits.front().entry].foldedName == folded);
    }
    {  // Two exact names (the Noise module, the noise atom): the module, however it is typed (BR22.L: the case decided).
      const auto lower = searchNodes(*c, "noise", NodeTab::All, NodeFilter::None);
      REQUIRE(lower.size() >= 2);
      CHECK(c->entries[lower[0].entry].name == "Noise");
      CHECK(c->entries[lower[1].entry].name == "noise");
    }
    // A query: atoms in All, after every matching module / instrument / effect (but an exact name, first); never in
    // another tab.
    for (const std::string_view q : {"delay", "noise", "env", "filter", "tanh", "sine"}) {
      const auto hits = searchNodes(*c, q, NodeTab::All, NodeFilter::None);
      bool seenAtom = false, atom = false;
      for (const NodeHit& h : hits) {
        const bool a = c->entries[h.entry].category == NodeCategory::Atoms;
        atom = atom || a;
        if (c->entries[h.entry].foldedName == q) continue;  // an exact name: first (above)
        if (a) seenAtom = true;
        else CHECK_MESSAGE(!seenAtom, q << ": " << c->entries[h.entry].name << " after an atom");
      }
      if (q == "tanh" || q == "noise") CHECK_MESSAGE(atom, q);
      for (const NodeTab t : {NodeTab::MetaModules, NodeTab::Instruments})
        for (const NodeHit& h : searchNodes(*c, q, t, NodeFilter::None)) CHECK(c->entries[h.entry].category != NodeCategory::Atoms);
    }
  }
}

// BR22.L: "eq" + Enter placed the comparison atom.
TEST_CASE("BR22.L node search: a module named by the query (all of its name, or its first words) comes before the atom of that name") {
  const auto c = nodeCatalog(NodeCatalog::Scope::Project, &library());
  auto first = [&](std::string_view q) -> const NodeEntry& {
    const auto hits = searchNodes(*c, q, NodeTab::All, NodeFilter::None);
    REQUIRE_FALSE(hits.empty());
    return c->entries[hits.front().entry];
  };
  const std::pair<std::string_view, std::string_view> want[] = {
      {"eq", "EQ"},           {"delay", "Delay Tap"},       {"noise", "Noise"},          // (the atoms eq, delay, noise before)
      {"filter", "Auto Filter"}, {"reverb", "Reverb"},      {"chorus", "Chorus-Ensemble"}, {"compressor", "Compressor"},
      {"lfo", "LFO"},         {"envelope", "Envelope"},     {"saturator", "Saturator"},  {"pan", "Auto Pan"},
      {"gain", "gain"},       {"sin", "sin"},               {"tanh", "tanh"},            {"svf", "svf"},  // no module of that name
  };
  for (const auto& [q, name] : want) {
    CHECK_MESSAGE(first(q).name == name, q << " gives " << first(q).name);
    if (name != q) CHECK(first(q).category != NodeCategory::Atoms);
  }
  // The atom is still there, right after the modules it shares its name with.
  const auto hits = searchNodes(*c, "eq", NodeTab::All, NodeFilter::None);
  size_t k = 0;
  while (k < hits.size() && c->entries[hits[k].entry].category != NodeCategory::Atoms) ++k;
  REQUIRE(k < hits.size());
  CHECK(k <= 4);
  CHECK(c->entries[hits[k].entry].name == "eq");
}

TEST_CASE("BR22.L node menu (real dispatch): Tab, eq, Return places the EQ module; delay the Delay Tap") {
  for (const auto& [typed, module] : {std::pair{"eq", "eq"}, std::pair{"delay", "delay_tap"}}) {
    CAPTURE(typed);
    Ui u;
    const auto count = [&] {
      int32_t n = 0;
      doc::forEachTrack(*u.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
        doc::forEachDeviceIn(t.devices, [&](const doc::Device& d) { n += d.module == module && !d.group.valid() ? 1 : 0; });
      });
      return n;
    };
    const int32_t n0 = count();
    u.d.move(u.dev(u.emptyWorld()));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.d.type(typed);
    u.d.press("Return");
    u.d.step();
    CHECK(count() == n0 + 1);
  }
}

TEST_CASE("node menu: Tab opens it at the pointer, typing goes in, keys move and switch tabs, Esc closes, Enter spawns") {
  Ui u;
  const graph::Point2 at = u.emptyWorld();
  u.d.move(u.dev(at));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  NodeMenu* m = u.menu();
  REQUIRE(m != nullptr);
  CHECK(u.d.tree().focus() == m);
  const ui::IRect r = m->rect();
  // Its top-left just right of and below the pointer, or (no room on the right) its top-right just left of it
  // (TX.node-menu-fix1: kPointerGap, so the point where the node goes stays in sight): inside the window.
  const float g = NodeMenu::kPointerGap;
  const bool atPointer = std::abs(static_cast<float>(r.x) - (u.dev(at).x + g)) <= 1.0f || std::abs(static_cast<float>(r.right()) - (u.dev(at).x - g)) <= 1.0f;
  CHECK_MESSAGE(atPointer, "menu " << r.x << "," << r.y << " " << r.w << "x" << r.h << " pointer " << u.dev(at).x << "," << u.dev(at).y);
  CHECK((std::abs(static_cast<float>(r.y) - (u.dev(at).y + g)) <= 1.0f || r.bottom() == 900));
  CHECK(r.right() <= 1600);
  CHECK(m->tab() == NodeTab::MetaModules);  // TM.1: it opens on Modules
  // Typing goes straight in (no click on the field).
  u.d.type("utl");
  CHECK(m->query() == "utl");
  REQUIRE(m->highlightedEntry() != nullptr);
  CHECK(m->highlightedEntry()->name == "Utility");
  // Down / Up move; Tab / Shift+Tab switch the category.
  const int32_t hi = m->highlighted();
  u.d.press("Down");
  CHECK(m->highlighted() >= hi);
  u.d.press("Up");
  CHECK(m->highlighted() == hi);
  CHECK(m->tab() == NodeTab::All);  // TM.1: it opened on Modules; a query searches All until a tab is picked
  u.d.press("Tab");
  CHECK(m->tab() == NodeTab::Instruments);
  u.d.press("Shift+Tab");
  CHECK(m->tab() == NodeTab::All);
  u.d.press("Backspace");
  CHECK(m->query() == "ut");
  u.d.press("Escape");
  u.d.step();
  CHECK(u.menu() == nullptr);
  // Enter spawns the highlighted node at the pointer: a free block, one undo step.
  const doc::Snapshot start = u.ctx.doc();
  const size_t h0 = u.history();
  u.d.move(u.dev(at));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.type("saturator");
  REQUIRE(u.menu() != nullptr);
  REQUIRE(u.menu()->highlightedEntry() != nullptr);
  CHECK(u.menu()->highlightedEntry()->name == "Saturator");
  u.d.press("Return");
  u.d.step();
  u.view().sync();
  CHECK(u.menu() == nullptr);
  CHECK(u.history() == h0 + 1);
  const doc::DeviceId made = u.newest();
  REQUIRE(u.device(made) != nullptr);
  // GU.10: "Saturator" is the stock preset (a module: its group) — the tests' stand-in patch of that name comes after it.
  CHECK(doc::isGroupDevice(*u.device(made)));
  CHECK(u.device(made)->name == "Saturator");
  CHECK(all_free::offPath(*u.ctx.doc(), made));
  const Node& n = u.pp().nodes[u.node(made)];
  CHECK(std::abs(n.x + n.w * 0.5f - at.x) <= 2.0f);
  CHECK(n.y <= at.y);  // (a module closes to its panel once placed: centred across, its panel hangs from the spot)
  CHECK(at.y <= n.y + n.h);
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  CHECK(recentNodes().front() == "module:saturator");
  REQUIRE(u.ctx.undo());
  CHECK(u.ctx.doc() == start);
}

// TX.node-menu-fix1 (the user's crash, dump pqdaw.exe.15024 at 65b90690): a CLICK on a row places the node and closes
// the menu inside its own onPointer(Down); the tree then captured the press for the menu — a widget already removed
// from the tree (in the overlay's graveyard). The next frame destroyed it and the app's cursor query
// (UiTree::cursor → captured_->cursorAt) called through a freed vtable. Freed memory is poisoned here, and every step
// is followed by the app's own sequence (update, then cursor()), through real event dispatch.
TEST_CASE("node menu: a click on a row places the node — the closed menu is never captured (poisoned frees)") {
  Ui u;
  const graph::Point2 at = u.emptyWorld();
  auto frame = [&] {
    u.d.step();
    (void)u.d.tree().cursor();  // the app's loop: ui->update(now), then applyCursor(ui->cursor())
  };
  auto clickRow = [&](std::string_view query, std::string_view name) {
    NodeMenu* m = u.menu();
    REQUIRE(m != nullptr);
    u.d.type(query);
    frame();
    // GU.10: the tests' stand-in patches share their names with the stock presets (modules): the patch is preferred.
    int32_t row = -1;
    for (const bool device : {true, false}) {
      for (int32_t i = 0; row < 0 && i < static_cast<int32_t>(m->rows().size()); ++i) {
        const NodeMenu::Row& r = m->rows()[static_cast<size_t>(i)];
        if (r.kind == NodeMenu::Row::Kind::Entry && m->catalog().entries[r.entry].name == name &&
            (!device || m->catalog().entries[r.entry].key.starts_with("device:")))
          row = i;
      }
      if (row >= 0) break;
    }
    REQUIRE(row >= 0);
    const ui::IRect rr = m->rowRect(row);
    REQUIRE_FALSE(rr.empty());
    const Vec2 p{static_cast<float>(rr.x + rr.w / 2), static_cast<float>(rr.y + rr.h / 2)};
    u.d.move(p);
    frame();
    const size_t h0 = u.history();
    {
      alloc_trap::PoisonFrees poison;
      u.d.down(p);
      CHECK(u.d.tree().captured() != static_cast<Widget*>(m));
      frame();  // the graveyard empties: the menu is freed (poisoned)
      frame();
      u.d.move({p.x + 3.0f, p.y + 2.0f});
      frame();
      u.d.up({p.x + 3.0f, p.y + 2.0f});
      frame();
      u.d.advance(0.5);  // push-apart / cable frames
      (void)u.d.tree().cursor();
    }
    u.view().sync();
    CHECK(u.history() == h0 + 1);
    CHECK(u.menu() == nullptr);
    CHECK(u.d.tree().focus() == &u.view().canvas());  // the keys go back to the canvas
  };
  // Tab on empty canvas, a click on "Saturator".
  u.d.move(u.dev(at));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  frame();
  clickRow("saturator", "Saturator");
  // Animated push-apart: Tab over the block just placed, a click (the spawn pushes it; frames run while it glides).
  u.view().setPushAnimated(true);
  u.view().canvas().setCablesAnimated(true);
  u.d.move(u.centre(u.newest()));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  frame();
  clickRow("vca", "VCA");
  // Tab over a cable (insert), a click.
  u.d.move(u.onCable(u.wireEdge(u.lfoWire)));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  frame();
  clickRow("saturator", "Saturator");
  // A cable dropped on empty space, a click. TX.block-drag: the spot is found (the blocks placed above were pushed apart
  // where the overlap rule put them; below them, or right of them, is empty).
  Vec2 empty{-1.0f, -1.0f};
  for (int k = 0; k < 24 && empty.x < 0.0f; ++k) {
    const Vec2 c = u.dev({at.x + 40.0f + 160.0f * static_cast<float>(k % 3), at.y + 170.0f + 60.0f * static_cast<float>(k / 3)});
    if (u.view().canvas().rect().contains(c) && u.view().canvas().nodeAt(c) == kNone && !u.view().canvas().pinAt(c).valid() &&
        u.view().canvas().edgeAt(c) == kNone)
      empty = c;
  }
  REQUIRE(empty.x >= 0.0f);
  u.d.drag(u.outPin(u.sat, "out"), empty, 6);
  frame();
  REQUIRE(u.menu() != nullptr);
  clickRow("utility", "Utility");
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
}

// TX.node-menu-fix1: every gesture of the node menu and the cables through real event dispatch (pointer and key events
// into the tree, as the window delivers them), animations on (push-apart glides, swinging cables), freed memory
// poisoned throughout, and the app's frame sequence (update, then the cursor query) after every event: Enter and a click
// in the menu, Z, Tab on a cable, a Shift-drag into a cable, dissolve, Ctrl-release, W backwards cable → menu, a cable dropped →
// menu → Esc, while playing, at the far zoom, into an opened group.
TEST_CASE("node menu: every gesture through real dispatch, animated, poisoned frees — no stale widget, index or node") {
  Ui u;
  u.view().setPushAnimated(true);
  u.view().canvas().setCablesAnimated(true);
  alloc_trap::PoisonFrees poison;
  auto frame = [&] {
    u.d.step();
    (void)u.d.tree().cursor();
  };
  auto settle = [&] {
    for (int i = 0; i < 90; ++i) frame();
    u.view().sync();
  };
  const graph::Point2 at = u.emptyWorld();
  size_t h = u.history();
  // Tab + Enter on empty canvas.
  u.d.move(u.dev(at));
  frame();
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  frame();
  u.d.type("tanh");
  frame();
  REQUIRE(u.d.keyDown(key::kReturn) == KeyResult::Widget);
  frame();
  u.d.keyUp(key::kReturn);
  frame();
  CHECK(u.menu() == nullptr);
  CHECK(u.d.tree().focus() == &u.view().canvas());
  settle();
  CHECK(u.history() == ++h);
  // Tab again right over that block (push-apart while the next events arrive).
  u.d.move(u.centre(u.newest()));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.type("abs");
  frame();
  REQUIRE(u.d.press("Return") == KeyResult::Widget);
  for (int i = 0; i < 4; ++i) {
    u.d.move({u.dev(at).x + static_cast<float>(i) * 7.0f, u.dev(at).y});
    frame();
  }
  settle();
  CHECK(u.history() == ++h);
  // Z over the chain cable Utility → Saturator.
  u.d.move(u.onCable(u.chainEdge(u.util, u.sat)));
  frame();
  u.d.keyDown('z');
  frame();
  u.d.keyUp('z');
  frame();
  settle();
  CHECK(u.history() == ++h);
  // Tab on the LFO's wire, Enter.
  u.d.move(u.onCable(u.wireEdge(u.lfoWire)));
  frame();
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.type("saturator");
  frame();
  REQUIRE(u.d.press("Return") == KeyResult::Widget);
  frame();
  settle();
  CHECK(u.history() == ++h);
  const doc::DeviceId inserted = u.newest();
  // Dissolve it (BR21.D: Delete heals), a frame between press and release.
  {
    const uint32_t sn = u.view().scene().sceneNode[u.node(inserted)];
    const uint32_t one[1] = {sn};
    u.view().canvas().select(one, {});
    u.d.tree().setFocus(&u.view().canvas());
    REQUIRE(u.d.keyDown(key::kDelete, mod::kNone) == KeyResult::Widget);
    frame();
    u.d.keyUp(key::kDelete, mod::kNone);
    frame();
    settle();
  }
  CHECK(u.history() == ++h);
  CHECK(u.device(inserted) == nullptr);
  // Shift-drag a free block into the LFO's wire, frames during the drag.
  REQUIRE(u.view().addFreeDevice(u.keys, "module:saturator"));
  settle();
  h = u.history();
  {
    const doc::DeviceId s2 = u.newest();
    doc::WireId lw;
    for (const doc::Wire& w : u.wires())
      if (w.from == u.lfo && w.port == "y") lw = w.id;
    REQUIRE(lw.valid());
    const Vec2 on = u.onCable(u.wireEdge(lw));
    const Vec2 from = u.centre(s2);
    u.d.down(from, PointerButton::Left, mod::kShift);
    frame();
    for (int k = 1; k <= 6; ++k) {
      u.d.move({from.x + (on.x - from.x) * static_cast<float>(k) / 6.0f, from.y + (on.y - from.y) * static_cast<float>(k) / 6.0f}, mod::kShift);
      frame();
    }
    u.d.up(on, PointerButton::Left, mod::kShift);
    frame();
    settle();
    CHECK(u.history() == ++h);
  }
  // Ctrl-release: the LFO's jack onto the Saturator's input with Ctrl held; frames while the cable is held; a click
  // on the Utility's input; then another Ctrl-release and Esc.
  {
    const Vec2 jack = u.outPin(u.lfo, "y");
    const Vec2 satIn = u.inPin(u.sat, "x");
    u.d.down(jack);
    frame();
    u.d.move({(jack.x + satIn.x) * 0.5f, (jack.y + satIn.y) * 0.5f});
    frame();
    u.d.move(satIn, mod::kCtrl);
    frame();
    u.d.up(satIn, PointerButton::Left, mod::kCtrl);
    frame();
    settle();
    CHECK(u.history() == ++h);
    CHECK(u.view().canvas().stickyWire());
    const Vec2 utilIn = u.inPin(u.util, "x");
    u.d.move(utilIn);
    frame();
    u.d.down(utilIn, PointerButton::Left, mod::kCtrl);
    frame();
    u.d.up(utilIn, PointerButton::Left, mod::kCtrl);
    frame();
    settle();
    CHECK(u.history() == ++h);
    CHECK(u.view().canvas().stickyWire());
    u.d.press("Escape");
    frame();
    CHECK_FALSE(u.view().canvas().stickyWire());
  }
  // W + drag out of the Utility's gain onto empty space: the menu (sources first); Enter places one wired.
  {
    const graph::Point2 below{at.x + 60.0f, at.y + 190.0f};
    u.d.keyDown('w');
    const Vec2 g = u.inPin(u.util, "g");
    u.d.down(g);
    frame();
    for (int k = 1; k <= 5; ++k) {
      const Vec2 b = u.dev(below);
      u.d.move({g.x + (b.x - g.x) * static_cast<float>(k) / 5.0f, g.y + (b.y - g.y) * static_cast<float>(k) / 5.0f});
      frame();
    }
    u.d.up(u.dev(below));
    u.d.keyUp('w');
    frame();
    REQUIRE(u.menu() != nullptr);
    u.d.type("lfo");
    frame();
    REQUIRE(u.d.press("Return") == KeyResult::Widget);
    frame();
    settle();
    CHECK(u.history() == ++h);
  }
  // A cable dropped on empty space: the menu; Esc closes it, the canvas has the keys again, nothing changed.
  {
    // (GU.11: the spawned LFO is a module — its panel is large: the drop point is searched clear of every block)
    graph::Point2 drop{at.x + 260.0f, at.y + 40.0f};
    {
      const ui::IRect cr = u.view().canvas().rect();
      auto clear = [&](graph::Point2 w) {
        const Vec2 p = u.dev(w);
        return p.x > cr.x + 20 && p.y > cr.y + 20 && p.x < cr.right() - 20 && p.y < cr.bottom() - 20 &&
               u.view().canvas().nodeAt(p) == kNone && u.view().canvas().edgeAt(p) == kNone;
      };
      bool found = clear(drop);
      for (float dy = 0.0f; !found && dy <= 300.0f; dy += 20.0f)
        for (float dx = 260.0f; !found && dx >= -200.0f; dx -= 20.0f)
          if (clear({at.x + dx, at.y + 40.0f + dy})) drop = {at.x + dx, at.y + 40.0f + dy}, found = true;
      REQUIRE(found);
    }
    u.d.drag(u.outPin(u.sat, "out"), u.dev(drop), 6);
    frame();
    REQUIRE(u.menu() != nullptr);
    u.d.press("Escape");
    frame();
    CHECK(u.menu() == nullptr);
    CHECK(u.d.tree().focus() == &u.view().canvas());
    CHECK(u.history() == h);
  }
  // While playing: Tab + Enter, cables glowing.
  u.port.play(0);
  u.view().canvas().wakeCables();
  u.d.move(u.dev({at.x + 40.0f, at.y - 10.0f}));
  frame();
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  REQUIRE_MESSAGE(u.menu() != nullptr, u.ctx.status());
  u.d.type("vca");
  frame();
  REQUIRE_MESSAGE(u.menu() != nullptr, u.ctx.status());
  CHECK(u.d.tree().focus() == u.menu());
  REQUIRE(u.d.press("Return") == KeyResult::Widget);
  settle();
  CHECK(u.history() == ++h);
  u.port.stop();
  // Far zoom: Tab + Enter.
  {
    CircuitCanvas::View v = u.view().canvas().view();
    v.zoom = 0.12;
    u.view().canvas().setView(v);
    frame();
    const ui::IRect r = u.view().canvas().rect();
    u.d.move({static_cast<float>(r.x + r.w - 60), static_cast<float>(r.y + r.h - 60)});
    frame();
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.d.type("tanh");
      frame();
    REQUIRE(u.d.press("Return") == KeyResult::Widget);
    settle();
    CHECK(u.history() == ++h);
  }
  // Into an opened group: the series after the instrument grouped, its capsule open; Tab inside it + Enter.
  {
    u.view().focusBand(u.keys, false);
    frame();
    std::vector<doc::DeviceId> sel;  // the series after the instrument (the Utility, Z's VCA, the Saturator)
    for (const doc::DevicePtr& dv : u.track(u.keys).devices)
      if (!all_free::offPath(*u.ctx.doc(), dv->id) && dv->id != u.synth && sel.size() < 3) sel.push_back(dv->id);
    REQUIRE_MESSAGE(u.view().groupDevices(sel), u.ctx.status());
    settle();
    h = u.history();
    uint32_t cap = kNone;
    for (uint32_t i = 0; i < u.pp().nodes.size(); ++i)
      if (u.pp().nodes[i].group) cap = i;
    REQUIRE(cap != kNone);
    u.view().setGroupOpen(u.pp().nodes[cap].device, true);
    settle();
    for (uint32_t i = 0; i < u.pp().nodes.size(); ++i)
      if (u.pp().nodes[i].group) cap = i;
    const Node& c = u.pp().nodes[cap];
    u.d.move(u.dev({c.x + c.w - 20.0f, c.y + c.h - 14.0f}));
    frame();
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.d.type("tanh");
      frame();
    REQUIRE(u.d.press("Return") == KeyResult::Widget);
    settle();
    CHECK(u.history() == ++h);
  }
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
}

// TX.node-menu-fix1: a document change during a gesture (an undo while a block or a cable from it is dragged) rebuilds
// the model under the gesture's indices. They are found again by identity; a gesture whose block went away ends without
// an edit, and nothing reads a stale index (poisoned frees, app frame sequence).
TEST_CASE("project patch: an undo during a block drag or a cable drag ends the gesture — no stale index") {
  Ui u;
  u.view().canvas().setCablesAnimated(true);
  alloc_trap::PoisonFrees poison;
  auto frame = [&] {
    u.d.step();
    (void)u.d.tree().cursor();
  };
  const graph::Point2 at = u.emptyWorld();
  for (int pass = 0; pass < 2; ++pass) {
    u.d.move(u.dev(at));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.d.type("tanh");  // (GU.10: an atom block — its output is `out`; "saturator" is a module now)
      REQUIRE(u.d.press("Return") == KeyResult::Widget);
    frame();
    u.view().sync();
    const size_t h0 = u.history();
    const doc::DeviceId made = u.newest();
    REQUIRE(u.device(made) != nullptr);
    // pass 0: the block itself; pass 1: a cable out of its output.
    const Vec2 from = pass == 0 ? u.centre(made) : u.outPin(made, "out");
    const Vec2 to = u.inPin(u.util, "g");
    u.d.down(from);
    frame();
    for (int k = 1; k <= 3; ++k) {
      u.d.move({from.x + (to.x - from.x) * static_cast<float>(k) / 6.0f, from.y + (to.y - from.y) * static_cast<float>(k) / 6.0f});
      frame();
    }
    CHECK(u.view().canvas().drag() == (pass == 0 ? ProjectCanvas::Drag::MoveDevice : ProjectCanvas::Drag::Wire));
    REQUIRE(u.ctx.undo());  // the block goes (the spawn undone) while it is dragged
    frame();
    CHECK(u.view().canvas().drag() == ProjectCanvas::Drag::None);
    for (int k = 4; k <= 6; ++k) {
      u.d.move({from.x + (to.x - from.x) * static_cast<float>(k) / 6.0f, from.y + (to.y - from.y) * static_cast<float>(k) / 6.0f});
      frame();
    }
    u.d.up(to);
    frame();
    u.d.advance(0.5);
    CHECK(u.history() == h0 - 1);  // nothing made by the release
    CHECK(u.device(made) == nullptr);
    CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  }
  // A block dragged while ANOTHER block goes: the drag goes on with the block found again.
  {
    u.d.move(u.dev(at));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.d.type("tanh");
      REQUIRE(u.d.press("Return") == KeyResult::Widget);
    frame();
    u.view().sync();
    const doc::DeviceId other = u.newest();
    const Vec2 from = u.centre(u.lfo);
    u.d.down(from);
    for (int k = 1; k <= 3; ++k) {
      u.d.move({from.x + 10.0f * static_cast<float>(k), from.y + 4.0f * static_cast<float>(k)});
      frame();
    }
    const doc::DeviceId gone[1] = {other};
    auto e = doc::ops::deleteDevices(*u.ctx.doc(), gone);
    REQUIRE(e.ok());
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
    frame();
    CHECK(u.view().canvas().drag() == ProjectCanvas::Drag::MoveDevice);
    u.d.move({from.x + 50.0f, from.y + 20.0f});
    frame();
    u.d.up({from.x + 50.0f, from.y + 20.0f});
    frame();
    u.view().sync();
    const Node& n = u.pp().nodes[u.node(u.lfo)];
    const Vec2 c = u.dev({n.x + n.w * 0.5f, n.y + n.h * 0.5f});
    CHECK(std::abs(c.x - (from.x + 50.0f)) <= 2.0f);  // it moved where it was dropped
  }
}

// TX.node-menu-fix1: a new connection is drawn as the real cable (the canvas's loose cable): out of the port, trailing
// the pointer and swinging, snapped (highlighted) onto the port or control a release connects; released, the new cable
// keeps its motion (it is awake, not popped to its rest shape) and frames stop after; dropped on empty space it hangs
// to the node menu until the spawned node's cable takes it over; Esc / a cancel removes it; W and Ctrl-release too.
TEST_CASE("node menu: a new connection is the real cable on the pointer — snaps, trails, keeps its motion when dropped") {
  Ui u;
  CircuitCanvas& cv = u.view().canvas();
  cv.setCablesAnimated(true);
  u.view().setPushAnimated(true);
  auto frames = [&](int n) {
    for (int i = 0; i < n; ++i) u.d.step();
  };
  const Vec2 jack = u.outPin(u.lfo, "y");
  const Vec2 satIn = u.inPin(u.sat, "x");
  // Out of the LFO's jack: a cable from the port, its free end at the pointer.
  u.d.down(jack);
  CHECK(cv.looseCable());
  const Vec2 mid{(jack.x + satIn.x) * 0.5f, (jack.y + satIn.y) * 0.5f + 60.0f};
  for (int k = 1; k <= 8; ++k) {
    u.d.move({jack.x + (mid.x - jack.x) * static_cast<float>(k) / 8.0f, jack.y + (mid.y - jack.y) * static_cast<float>(k) / 8.0f});
    u.d.step();
  }
  {
    const auto p = cv.looseCablePoints();
    REQUIRE(p.size() >= 2);
    const graph::Point2 port = p.front(), end = p.back();
    const Node& ln = u.pp().nodes[u.node(u.lfo)];
    // (TX.orbit-ports: the LFO module's main output orbits its outline: the cable starts where the port is drawn)
    const graph::Point2 pw = u.view().canvas().portWorld(u.node(u.lfo), static_cast<uint32_t>(ln.output("y")), false);
    CHECK(std::abs(port.x - pw.x) <= 0.01f);
    CHECK(std::abs(port.y - pw.y) <= 0.01f);
    CHECK(std::abs(u.dev(end).x - mid.x) <= 1.0f);
    CHECK(std::abs(u.dev(end).y - mid.y) <= 1.0f);
    CHECK(cv.looseCableMoving());  // it swings after the pointer
    CHECK_FALSE(cv.looseCableSnapped());
    CHECK(u.view().canvas().drag() == ProjectCanvas::Drag::Wire);
  }
  // Over the Saturator's input: snapped, its end on that pin.
  u.d.move(satIn);
  u.d.step();
  CHECK(cv.looseCableSnapped());
  {
    const Node& sn = u.pp().nodes[u.node(u.sat)];
    // TX.orbit-ports: on the port where it is drawn (the Saturator's main input orbits its panel).
    const graph::Point2 pin = u.view().canvas().portWorld(u.node(u.sat), static_cast<uint32_t>(sn.input("x")), true);
    const graph::Point2 end = cv.looseCablePoints().back();
    CHECK(std::abs(end.x - pin.x) <= 0.01f);
    CHECK(std::abs(end.y - pin.y) <= 0.01f);
  }
  // Released: connected. CB.1: into an input it is a signal cable — orthogonal, on its path at once: the loose rope
  // goes and nothing swings (a cable onto a control would take the rope's motion over: test_cable_source / wiring).
  const size_t h0 = u.history();
  u.d.up(satIn);
  CHECK(u.history() == h0 + 1);
  CHECK_FALSE(cv.looseCable());
  CHECK_FALSE(cv.cablesMoving());
  // … and frames stop within 2 s.
  frames(1);
  u.d.advance(2.0);
  CHECK_FALSE(cv.cablesMoving());
  const uint64_t idle = u.d.framesDrawn();
  u.d.advance(1.0);
  CHECK(u.d.framesDrawn() == idle);
  // Esc during a drag: the cable goes, nothing is made.
  u.d.down(jack);
  u.d.move({jack.x + 40.0f, jack.y + 30.0f});
  CHECK(cv.looseCable());
  u.d.press("Escape");
  CHECK_FALSE(cv.looseCable());
  u.d.up({jack.x + 40.0f, jack.y + 30.0f});
  CHECK(u.history() == h0 + 1);
  // Dropped on empty space: it hangs to the menu (asleep: no frames while the menu is idle), the spawned node's cable
  // takes it over.
  const Vec2 empty = u.dev({u.emptyWorld().x + 40.0f, u.emptyWorld().y + 150.0f});
  u.d.drag(u.outPin(u.sat, "out"), empty, 6);
  REQUIRE(u.menu() != nullptr);
  CHECK(cv.looseCable());
  u.d.advance(2.0);
  const uint64_t menuIdle = u.d.framesDrawn();
  u.d.advance(0.5);
  CHECK(u.d.framesDrawn() == menuIdle);
  CHECK(cv.looseCable());
  u.d.type("utility");
  REQUIRE(u.d.press("Return") == KeyResult::Widget);
  CHECK(u.history() == h0 + 2);
  CHECK(cv.cablesMoving());  // the spawned node's cable swings on from the loose one
  u.d.step();
  CHECK_FALSE(cv.looseCable());
  // W + drag out of the Utility's gain: a cable out of the param, snapped onto a block's main output.
  u.d.advance(2.0);
  u.d.keyDown('w');
  u.d.down(u.inPin(u.util, "g"));
  CHECK(cv.looseCable());
  u.d.move(u.centre(u.synth));
  u.d.step();
  CHECK(cv.looseCableSnapped());
  u.d.up(u.centre(u.synth));
  u.d.keyUp('w');
  CHECK(u.history() == h0 + 3);
  CHECK_FALSE(cv.looseCable());
  CHECK_FALSE(cv.cablesMoving());  // CB.1: into the input `g`: a signal cable, still
  // Ctrl-release: the made connection's cable takes the motion, a new loose cable stays on the pointer; Esc drops it.
  u.d.advance(2.0);
  u.d.down(jack);
  u.d.move({jack.x + 20.0f, jack.y + 40.0f});
  u.d.move(u.inPin(u.util, "x"), mod::kCtrl);
  u.d.up(u.inPin(u.util, "x"), PointerButton::Left, mod::kCtrl);
  CHECK(u.history() == h0 + 4);
  CHECK(u.view().canvas().stickyWire());
  CHECK(cv.looseCable());
  CHECK(cv.looseCableMoving());  // (CB.1: the made cable is orthogonal and still; the new loose rope is what moves)
  u.d.move({jack.x + 60.0f, jack.y + 80.0f});
  u.d.step();
  CHECK(cv.looseCable());
  u.d.press("Escape");
  CHECK_FALSE(cv.looseCable());
  CHECK_FALSE(u.view().canvas().stickyWire());
  u.d.advance(2.5);
  const uint64_t f = u.d.framesDrawn();
  u.d.advance(1.0);
  CHECK(u.d.framesDrawn() == f);  // idle again: no frames
}

// TX.node-menu-fix1: the menu opens with a short fade (frames for kOpenSeconds, then none while it is idle), beside the
// pointer with the spawn point marked (gone when it closes); Tab over a cable shows that cable selected while the menu
// is open (the selection comes back on Esc); a node spawned from a dropped cable meets it with its input pin; the menu
// fits a small window.
TEST_CASE("node menu: open animation then idle; spawn mark; the insert cable shown; a dropped cable meets the input; fits") {
  Ui u;
  const graph::Point2 at = u.emptyWorld();
  u.d.move(u.dev(at));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  NodeMenu* m = u.menu();
  REQUIRE(m != nullptr);
  CHECK(m->openProgress() < 1.0f);
  REQUIRE(u.view().spawnMark().has_value());
  CHECK(std::abs(u.view().spawnMark()->x - at.x) <= 0.5f);
  const uint64_t f0 = u.d.framesDrawn();
  u.d.advance(0.25);
  CHECK(m->openProgress() == 1.0f);
  CHECK(u.d.framesDrawn() > f0 + 2);  // it animated
  const uint64_t f1 = u.d.framesDrawn();
  u.d.advance(0.5);
  CHECK(u.d.framesDrawn() == f1);  // then idle: no frames
  u.d.press("Escape");
  u.d.step();
  CHECK(u.menu() == nullptr);
  CHECK_FALSE(u.view().spawnMark().has_value());
  CHECK(u.d.tree().focus() == &u.view().canvas());
  // Tab over the LFO's wire: that cable selected while the menu is open; Esc gives the selection back.
  {
    const uint32_t sn = u.view().scene().sceneNode[u.node(u.sat)];
    const uint32_t one[1] = {sn};
    u.view().canvas().select(one, {});
    const uint32_t edge = u.wireEdge(u.lfoWire);
    u.d.move(u.onCable(edge));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    REQUIRE(u.menu() != nullptr);
    REQUIRE(u.view().canvas().selection().wires.size() == 1);
    CHECK(u.view().scene().modelEdge[u.view().canvas().selection().wires[0]] == edge);
    CHECK(u.view().canvas().selection().nodes.empty());
    u.d.press("Escape");
    CHECK(u.view().canvas().selection().nodes.size() == 1);
    CHECK(u.view().canvas().selection().wires.empty());
  }
  // A cable from the Saturator's output dropped on empty space: the Utility it spawns has its input pin there.
  {
    // (GU.11: the Utility module is taller than the stock panel was: dropped lower, it fits below the band's title strip
    // — placeAt never puts a block above it)
    const graph::Point2 drop{at.x + 40.0f, at.y + 140.0f};
    u.d.drag(u.outPin(u.sat, "out"), u.dev(drop), 6);
    REQUIRE(u.menu() != nullptr);
    u.pick("utility", "Utility");
    const doc::DeviceId made = u.newest();
    const Node& n = u.pp().nodes[u.node(made)];
    const int32_t k = n.input(u.view().mainPorts(made).in);
    REQUIRE(k >= 0);
    const graph::Point2 pin = inPortPoint(n, static_cast<size_t>(k));  // TX.orbit-ports: its orbiting input, settled
    CAPTURE(pin.x);
    CAPTURE(pin.y);
    CAPTURE(drop.x);
    CAPTURE(drop.y);
    // (an orbiting port settles in whole-unit nudges: within a unit and a half)
    CHECK(std::abs(pin.x - drop.x) <= 1.5f);
    CHECK(std::abs(pin.y - drop.y) <= 1.5f);
  }
  // A small window: the menu fits inside it.
  u.d.resize(640, 420);
  u.d.tree().layoutNow();
  u.d.move({300.0f, 200.0f});
  u.d.tree().setFocus(&u.view().canvas());
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  REQUIRE(u.menu() != nullptr);
  u.d.tree().layoutNow();
  const ui::IRect r = u.menu()->rect();
  CHECK(r.x >= 0);
  CHECK(r.y >= 0);
  CHECK(r.right() <= 640);
  CHECK(r.bottom() <= 420);
  u.d.press("Escape");
}
TEST_CASE("node menu: a typed spec places that one node (an atom; `* 2` has none); an instrument is a block like any (TX.all-free)") {
  Ui u;
  const graph::Point2 at = u.emptyWorld();
  const size_t h0 = u.history();
  u.d.move(u.dev(at));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.type("* 2");
  REQUIRE(u.menu() != nullptr);
  CHECK_FALSE(u.menu()->specOffered());  // GU.11: an operand has no block of its own (wire a Value block)
  // A typed atom (an operator's symbol: no entry is named so): its atom block.
  for (int i = 0; i < 2; ++i) u.d.press("Backspace");  // "*"
  u.d.step();
  REQUIRE(u.menu()->specOffered());
  CHECK(u.menu()->rows().front().kind == NodeMenu::Row::Kind::Spec);
  u.menu()->setHighlighted(0);
  u.d.press("Return");
  u.d.step();
  CHECK(u.history() == h0 + 1);
  const doc::DeviceId mul = u.newest();
  REQUIRE(u.device(mul) != nullptr);
  CHECK(u.device(mul)->patch == "atom:mul");
  CHECK(all_free::offPath(*u.ctx.doc(), mul));
  const MainPorts mp = u.view().mainPorts(mul);
  CHECK_FALSE(mp.in.empty());
  CHECK_FALSE(mp.out.empty());
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  // An instrument module: TX.all-free — a block like any other, placed where the menu opened, off the path until
  // cabled (the path keeps its instrument). One step.
  u.d.move(u.dev(at));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.pick("operator", "Operator");
  CHECK(u.history() == h0 + 2);
  const doc::DeviceId op = u.newest();
  REQUIRE(u.device(op) != nullptr);
  CHECK(u.device(op)->name == "Operator");
  CHECK(doc::isGroupDevice(*u.device(op)));
  CHECK(all_free::offPath(*u.ctx.doc(), op));
  CHECK(u.path(u.keys).front() == u.synth);
  REQUIRE(u.ctx.undo());
  REQUIRE(u.ctx.undo());
  CHECK(u.history() == h0);
}

TEST_CASE("node menu: a cable from an output dropped on empty space spawns a node wired from it; one undo step") {
  Ui u;
  const size_t h0 = u.history();
  const doc::Snapshot start = u.ctx.doc();
  const graph::Point2 at = u.emptyWorld();
  u.d.drag(u.outPin(u.sat, "out"), u.dev(at), 6);
  NodeMenu* m = u.menu();
  REQUIRE(m != nullptr);
  CHECK(u.history() == h0);  // nothing yet
  // Compatible first: the first entry has an input.
  for (const NodeMenu::Row& r : m->rows())
    if (r.kind == NodeMenu::Row::Kind::Entry) {
      CHECK(r.compatible);
      CHECK(m->catalog().entries[r.entry].hasIn);
      break;
    }
  u.pick("vca", "VCA");
  CHECK(u.history() == h0 + 1);
  const doc::DeviceId vca = u.newest();
  REQUIRE(u.device(vca) != nullptr);
  CHECK(doc::isGroupDevice(*u.device(vca)));  // GU.4: the VCA module's group
  CHECK(u.device(vca)->name == "VCA");
  CHECK(all_free::offPath(*u.ctx.doc(), vca));
  const MainPorts mp = u.view().mainPorts(vca);
  REQUIRE_FALSE(mp.in.empty());
  CHECK(u.wired(u.sat, "out", vca, mp.in));
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  REQUIRE(u.ctx.undo());
  CHECK(u.ctx.doc() == start);
}

TEST_CASE("node menu: W + drag out of a param pin is a backwards cable — onto an output, or a spawned source's output") {
  Ui u;
  const size_t h0 = u.history();
  // The Utility's gain has a pin (its LFO wire); W held, dragged onto the Saturator's output: that output drives it.
  const Vec2 gain = u.inPin(u.util, "g");
  u.d.keyDown('w');
  u.d.drag(gain, u.outPin(u.sat, "out"), 6);
  u.d.keyUp('w');
  CHECK(u.history() == h0 + 1);
  CHECK(u.wired(u.sat, "out", u.util, "g"));
  // Onto empty space: the menu offers sources first; the spawned node's main output drives the param.
  u.d.keyDown('w');
  u.d.drag(u.inPin(u.util, "g"), u.dev(u.emptyWorld()), 6);
  u.d.keyUp('w');
  NodeMenu* m = u.menu();
  REQUIRE(m != nullptr);
  for (const NodeMenu::Row& r : m->rows())
    if (r.kind == NodeMenu::Row::Kind::Entry) {
      CHECK(m->catalog().entries[r.entry].hasOut);
      break;
    }
  u.pick("phase acc", "Phase Accumulator");
  CHECK(u.history() == h0 + 2);
  const doc::DeviceId acc = u.newest();
  REQUIRE(u.device(acc) != nullptr);
  CHECK(doc::isGroupDevice(*u.device(acc)));  // GU.4: the Phase Accumulator module's group
  CHECK(u.device(acc)->name == "Phase Accumulator");
  CHECK(u.wired(acc, u.view().mainPorts(acc).out, u.util, "g"));
  for (int i = 0; i < 2; ++i) REQUIRE(u.ctx.undo());
  CHECK(u.history() == h0);
}

TEST_CASE("node menu: Z over a chain cable inserts a VCA at 1 in the chain; over a wire between its ends; one step each") {
  Ui u;
  const size_t h0 = u.history();
  const doc::Snapshot start = u.ctx.doc();
  // A VCA at its default is x1 (the sound is unchanged): GU.4, its module's knob at 0.7 on the VCA's law.
  CHECK(dsp::evalCurve(doc::vcaCurve(), 0.7) == doctest::Approx(1.0).epsilon(1e-9));
  // The chain cable Utility → Saturator.
  u.d.move(u.onCable(u.chainEdge(u.util, u.sat)));
  u.d.keyDown('z');
  u.d.keyUp('z');
  u.view().sync();
  CHECK(u.history() == h0 + 1);
  const std::vector<doc::DeviceId> list = u.path(u.keys);  // TX.all-free: spliced into the main path
  REQUIRE(list.size() == 4);
  CHECK(list[1] == u.util);
  REQUIRE(u.device(list[2]) != nullptr);
  CHECK(doc::isGroupDevice(*u.device(list[2])));  // the VCA module (its knob at 0.7: x1)
  CHECK(u.device(list[2])->name == "VCA");
  CHECK(list[3] == u.sat);
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  // The LFO's wire into the Utility's gain: LFO → VCA → gain, the VCA free.
  u.d.move(u.onCable(u.wireEdge(u.lfoWire)));
  u.d.keyDown('z');
  u.d.keyUp('z');
  u.view().sync();
  CHECK(u.history() == h0 + 2);
  const doc::DeviceId vca = u.newest();
  REQUIRE(u.device(vca) != nullptr);
  CHECK(all_free::offPath(*u.ctx.doc(), vca));
  CHECK(doc::findWire(*u.ctx.doc(), u.lfoWire) == nullptr);
  const MainPorts mp = u.view().mainPorts(vca);
  CHECK(u.wired(u.lfo, "y", vca, mp.in));
  CHECK(u.wired(vca, mp.out, u.util, "g"));
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  // Z over nothing does nothing.
  u.d.move(u.dev(u.emptyWorld()));
  u.d.keyDown('z');
  u.d.keyUp('z');
  CHECK(u.history() == h0 + 2);
  for (int i = 0; i < 2; ++i) REQUIRE(u.ctx.undo());
  CHECK(u.ctx.doc() == start);
}

TEST_CASE("node menu: Tab over a cable inserts the chosen node — in and out, output only; the note cable is a path link (TX.all-free)") {
  Ui u;
  const size_t h0 = u.history();
  // In and out: a Saturator into the LFO's wire.
  u.d.move(u.onCable(u.wireEdge(u.lfoWire)));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  REQUIRE(u.menu() != nullptr);
  u.pick("saturator", "Saturator");
  CHECK(u.history() == h0 + 1);
  const doc::DeviceId s2 = u.newest();
  const MainPorts mp = u.view().mainPorts(s2);
  REQUIRE_FALSE(mp.in.empty());
  CHECK(u.wired(u.lfo, "y", s2, mp.in));
  CHECK(u.wired(s2, mp.out, u.util, "g"));
  CHECK(doc::findWire(*u.ctx.doc(), u.lfoWire) == nullptr);
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  // (bug-spawn-resize: it lands where Tab was pressed, at its size on screen; moved down out of the way, its cable into g
  // has a clear stretch for the next Tab.)
  u.view().nudge(s2.value, 0.0f, 300.0f);
  u.view().sync();
  // Output only: a Value block put into the cable Saturator → g: the value drives g, the Saturator's wire goes.
  doc::WireId into;
  for (const doc::Wire& w : u.wires())
    if (w.from == s2 && w.to == u.util) into = w.id;
  REQUIRE(into.valid());
  u.d.move(u.onCable(u.wireEdge(into)));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  REQUIRE(u.menu() != nullptr);
  u.pick("value", "Value");
  CHECK(u.history() == h0 + 2);
  const doc::DeviceId half = u.newest();
  REQUIRE(u.device(half) != nullptr);
  CHECK(u.view().mainPorts(half).in.empty());
  CHECK(u.wired(half, u.view().mainPorts(half).out, u.util, "g"));
  for (const doc::Wire& w : u.wires()) CHECK_FALSE((w.from == s2 && w.to == u.util));
  for (const doc::Wire& w : u.wires()) CHECK_FALSE(w.to == half);  // nothing into it
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  // TX.all-free: the note cable (the source → the instrument) is a link of the main path like any: a VCA goes in at
  // the head of the path (what the notes reach first), one step.
  uint32_t notes = kNone;
  for (uint32_t i = 0; i < u.pp().edges.size(); ++i)
    if (u.pp().edges[i].kind == EdgeKind::Notes && u.pp().nodes[u.pp().edges[i].to].device == u.synth) notes = i;
  REQUIRE(notes != kNone);
  CHECK(u.view().insertVca(notes));
  u.view().sync();
  CHECK(u.history() == h0 + 3);
  REQUIRE(u.device(u.path(u.keys).front()) != nullptr);
  CHECK(u.device(u.path(u.keys).front())->name == "VCA");
  CHECK(u.path(u.keys).at(1) == u.synth);
  for (int i = 0; i < 3; ++i) REQUIRE(u.ctx.undo());
  CHECK(u.history() == h0);
}

// TX.insert-group (user bug: Z on a cable into a Phase Accumulator put the VCA inside it): a block inserted on a cable
// goes where the cable is drawn — the innermost group holding both its ends (doc::wireContainer). A cable from outside
// into a module's control or its main input, or from its output, stays outside; one between two of a group's blocks, or
// into its Out terminal, is inside it; one from a nested group's block into a module nested beside it is in their
// common group. Z and the Tab menu, through real key dispatch; each one undo step, the cable's two ends kept (the VCA
// at its default: × 1).
TEST_CASE("node menu: Z and Tab on a cable insert into the cable's group — not into the module the cable reaches") {
  Ui u;
  doc::DocumentStore& st = u.ctx.store();
  const doc::DeviceId pa = test_blocks::addModule(st, u.keys, "phase_acc", doc::ops::kOffPath);
  auto in = [&](std::string_view name) {
    const doc::DeviceId id = test_blocks::member(*u.ctx.doc(), pa, name);
    REQUIRE_MESSAGE(id.valid(), std::string(name));
    return id;
  };
  const doc::DeviceId freq = in(doc::kPaFrequency), phasor = in("phasor"), addPhase = in("+ phase"), amp = in("× amp");
  auto connect = [&](doc::DeviceId from, std::string_view port, doc::DeviceId to, std::string_view param) {
    auto e = doc::ops::connectWire(*st.current(), st.ids(), from, std::string(port), to, std::string(param));
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return e->wires.at(0);
  };
  auto find = [&](doc::DeviceId from, std::string_view port, doc::DeviceId to, std::string_view param) {
    for (const doc::Wire& w : u.wires())
      if (w.from == from && w.port == port && w.to == to && w.param == param) return w.id;
    FAIL("no such wire");
    return doc::WireId{};
  };
  const doc::WireId intoFreq = connect(u.lfo, "y", freq, doc::kValueParam);
  const doc::WireId intoMain = connect(u.lfo, "y", pa, doc::kMainPort);
  const doc::WireId fromPa = connect(pa, doc::kMainPort, u.sat, "x");
  const doc::WireId inner = find(phasor, "out", addPhase, "a");
  const doc::WireId intoOut = find(amp, "out", pa, doc::kGroupOutPort);
  // The newest VCA module (Ui::newest gives the outermost group of the newest block: the PA when the VCA is inside it).
  auto newestVca = [&] {
    doc::DeviceId best;
    for (const doc::DevicePtr& d : u.track(u.keys).devices)
      if (doc::isGroupDevice(*d) && d->name == "VCA" && d->id.value > best.value) best = d->id;
    return best;
  };
  struct Case {
    const char* what;
    doc::WireId wire;
    doc::DeviceId group;  // where the inserted block belongs (invalid: the track's top level)
  };
  const Case cases[] = {
      {"LFO -> the PA's Frequency control", intoFreq, {}},
      {"LFO -> the PA's main input", intoMain, {}},
      {"the PA's output -> Saturator", fromPa, {}},
      {"inside the PA, between two of its blocks", inner, pa},
      {"inside the PA, a block -> its Out terminal", intoOut, pa},
  };
  u.view().setGroupOpen(pa, true);
  u.fit();
  for (const Case& c : cases) {
    // The helper first, then the gestures.
    const doc::Wire w = *doc::findWire(*u.ctx.doc(), c.wire);
    const doc::WireContainer at = doc::wireContainer(*u.ctx.doc(), w);
    CHECK_MESSAGE(at.track == u.keys, c.what);
    CHECK_MESSAGE(at.group == c.group, c.what);
    for (const bool tab : {false, true}) {
      const std::string label = std::string(c.what) + (tab ? " (Tab)" : " (Z)");
      INFO(label);
      u.view().sync();
      const doc::Snapshot start = u.ctx.doc();
      const size_t h0 = u.history();
      u.d.move(u.onCable(u.cableOf(c.wire)));
      if (tab) {
        REQUIRE(u.d.press("Tab") == KeyResult::Widget);
        u.pick("vca", "VCA");
      } else {
        u.d.keyDown('z');
        u.d.keyUp('z');
        u.view().sync();
      }
      REQUIRE(u.history() == h0 + 1);
      const doc::DeviceId vca = newestVca();
      REQUIRE(u.device(vca) != nullptr);
      CHECK(u.device(vca)->group == c.group);
      CHECK(doc::findDevice(*u.ctx.doc(), vca).track->id == u.keys);
      // The cable's two ends kept: its source -> the VCA -> its target (the VCA at its default: × 1).
      CHECK(doc::findWire(*u.ctx.doc(), c.wire) == nullptr);
      const MainPorts mp = u.view().mainPorts(vca);
      bool fromSource = false, intoTarget = false;
      for (const doc::Wire& x : u.wires()) {
        fromSource = fromSource || (x.from == w.from && x.port == w.port && x.to == vca && (x.param.empty() || x.param == mp.in));
        intoTarget = intoTarget || (x.from == vca && (x.port.empty() || x.port == mp.out) && x.to == w.to && x.param == w.param);
      }
      CHECK(fromSource);
      CHECK(intoTarget);
      CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
      REQUIRE(u.ctx.undo());
      CHECK(u.ctx.doc() == start);
    }
  }
  // Nested: the PA inside the LFO's group; a cable from an LFO block into the PA's Phase is drawn in the LFO's group
  // (their common one), not in the PA.
  REQUIRE(u.view().setDeviceGroup(pa, u.lfo));
  doc::DeviceId lfoOut;
  for (const doc::Wire& w : u.wires())
    if (w.to == u.lfo && w.param == doc::kGroupOutPort) lfoOut = w.from;
  REQUIRE(lfoOut.valid());
  const doc::WireId nested = connect(lfoOut, "out", in(doc::kPaPhase), doc::kValueParam);
  CHECK(doc::wireContainer(*u.ctx.doc(), *doc::findWire(*u.ctx.doc(), nested)).group == u.lfo);
  u.view().setGroupOpen(u.lfo, true);
  u.fit();
  const size_t h0 = u.history();
  u.d.move(u.onCable(u.cableOf(nested)));
  u.d.keyDown('z');
  u.d.keyUp('z');
  u.view().sync();
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.device(newestVca()) != nullptr);
  CHECK(u.device(newestVca())->group == u.lfo);
}

TEST_CASE("node menu: Shift-drag a block over a cable highlights it and puts the block into it; Delete dissolves it, "
          "Ctrl+Delete deletes it plainly (BR21.D)") {
  Ui u;
  REQUIRE(u.view().addFreeDevice(u.keys, "module:saturator"));
  u.d.step();
  u.view().sync();
  const doc::DeviceId s2 = u.newest();
  const size_t h0 = u.history();
  const uint32_t edge = u.wireEdge(u.lfoWire);
  const Vec2 on = u.onCable(edge);
  const Vec2 from = u.centre(s2);
  u.d.down(from, PointerButton::Left, mod::kShift);
  u.d.move({(from.x + on.x) * 0.5f, (from.y + on.y) * 0.5f}, mod::kShift);
  u.d.move(on, mod::kShift);
  CHECK(u.view().canvas().seriesDrop().edge == edge);
  CHECK(u.view().canvas().markedWire() != UINT32_MAX);  // the cable shown as a selected one (CD.1: the selection stays)
  u.d.up(on, PointerButton::Left, mod::kShift);
  u.d.step();
  u.view().sync();
  CHECK(u.history() == h0 + 1);
  const MainPorts mp = u.view().mainPorts(s2);
  CHECK(u.wired(u.lfo, "y", s2, mp.in));
  CHECK(u.wired(s2, mp.out, u.util, "g"));
  CHECK(doc::findWire(*u.ctx.doc(), u.lfoWire) == nullptr);
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  // BR21.D: Ctrl+Delete on the selected block deletes it plainly: its cables go with it, the LFO drives nothing. One step.
  {
    const uint32_t sn = u.view().scene().sceneNode[u.node(s2)];
    const uint32_t one[1] = {sn};
    u.view().canvas().select(one, {});
    u.d.tree().setFocus(&u.view().canvas());
    u.d.press("Ctrl+Delete");
    u.d.step();
    u.view().sync();
  }
  CHECK(u.history() == h0 + 2);
  CHECK(u.device(s2) == nullptr);
  CHECK_FALSE(u.wired(u.lfo, "y", u.util, "g"));
  REQUIRE(u.ctx.undo());
  u.view().sync();
  REQUIRE(u.device(s2) != nullptr);
  // Dissolve (BR21.D: Delete on the selected block heals): it goes; the LFO drives the gain again. One step.
  {
    const uint32_t sn = u.view().scene().sceneNode[u.node(s2)];
    const uint32_t one[1] = {sn};
    u.view().canvas().select(one, {});
    u.d.tree().setFocus(&u.view().canvas());
    u.d.press("Delete");
    u.d.step();
    u.view().sync();
  }
  CHECK(u.history() == h0 + 2);
  CHECK(u.device(s2) == nullptr);
  CHECK(u.wired(u.lfo, "y", u.util, "g"));
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  // A chain block: its output's wire is fed by the block before it in the chain (the chain closes up by itself).
  {
    auto e = doc::ops::connectWire(*u.ctx.doc(), u.ctx.store().ids(), u.util, "out", u.lfo, "x");
    REQUIRE(e.ok());
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
    REQUIRE(u.view().dissolve(u.util));
    CHECK(u.device(u.util) == nullptr);
    CHECK(u.wired(u.synth, "y", u.lfo, "x"));
    CHECK(u.history() == h0 + 4);
    REQUIRE(u.ctx.undo());
    REQUIRE(u.ctx.undo());
  }
  for (int i = 0; i < 2; ++i) REQUIRE(u.ctx.undo());
  CHECK(u.history() == h0);
  CHECK(doc::findWire(*u.ctx.doc(), u.lfoWire) != nullptr);
}

// BR.AB / BR.AC (bug 2026-12-10_17-36-32: "connect wire to wire which merges with a vca"; the user: "two signals going
// into a single vca would just act as a sum"): a cable drawn out of an output and released on a cable (along it, not on
// a jack): a VCA goes into that cable near the drop and the dropped cable goes into its In too — the two sum.
TEST_CASE("node menu (BR.AB / BR.AC): a cable dropped on a cable merges into it through a VCA (both into its In, × 1) — hover, one undo step, groups, lanes") {
  Ui u;
  doc::DocumentStore& st = u.ctx.store();
  const doc::DeviceId lfo2 = test_blocks::addModule(st, u.keys, "lfo", doc::ops::kOffPath);  // the merged source
  u.view().sync();
  u.fit();
  auto newestVca = [&] {
    doc::DeviceId best;
    for (const doc::DevicePtr& d : u.track(u.keys).devices)
      if (doc::isGroupDevice(*d) && d->name == "VCA" && d->id.value > best.value) best = d->id;
    return best;
  };
  // The dropped cable sums with the cable's own source into the VCA's In: two cables there (the lowering adds them, both
  // lowered), nothing into its Value block, the knob at its default × 1 (out = cable + dropped).
  auto checkMerge = [&](doc::DeviceId vca, doc::DeviceId src, std::string_view port, doc::DeviceId cableSrc) {
    const doc::DeviceId value = test_blocks::member(*u.ctx.doc(), vca, doc::kVcaValueName);
    REQUIRE(value.valid());
    const doc::Device& vd = *u.device(value);
    REQUIRE(vd.params.size() == 1);
    REQUIRE(vd.curves.size() == 1);
    CHECK(dsp::evalCurve(*vd.curves[0].curve, vd.params[0].value) == doctest::Approx(1.0).epsilon(1e-9));
    const std::string in = u.view().mainPorts(vca).in;
    int merged = 0, fromCable = 0, into = 0;
    std::vector<doc::WireId> ins;
    for (const doc::Wire& w : u.wires()) {
      CHECK_FALSE((w.to == value && w.param == doc::kValueParam));
      if (w.to != vca || !(w.param == in || w.param == doc::kMainPort || w.param.empty())) continue;
      ++into;
      ins.push_back(w.id);
      if (w.from == src && (w.port == port || (w.port.empty() && u.view().mainPorts(src).out == port))) {
        ++merged;
        CHECK_FALSE(w.depth());
      }
      if (w.from == cableSrc) ++fromCable;
    }
    CHECK(merged == 1);
    CHECK(fromCable == 1);
    CHECK(into == 2);
    for (const doc::WireId id : ins) {
      bool lowered = false;
      for (const doc::WireState& ws : u.view().lowered()->wires) lowered = lowered || (ws.id == id && ws.status == doc::WireStatus::Lowered);
      CHECK_MESSAGE(lowered, "wire " << id.value << " into the VCA's In is not lowered");
    }
  };
  // Drags out of `src`.`port` onto `on` (pressed, moved in steps — real dispatch); `hover`: the cable it is over then.
  auto dropOn = [&](doc::DeviceId src, std::string_view port, Vec2 on, uint32_t hover) {
    const Vec2 from = u.outPin(src, port);
    u.d.down(from);
    for (int i = 1; i <= 6; ++i) u.d.move({from.x + (on.x - from.x) * static_cast<float>(i) / 6.0f, from.y + (on.y - from.y) * static_cast<float>(i) / 6.0f});
    CHECK(u.view().canvas().mergeEdge() == hover);
    if (hover != kNone) CHECK(u.view().canvas().selection().wires.size() == 1);  // the cable shown selected
    u.d.up(on);
    u.d.step();
    u.view().sync();
  };
  SUBCASE("onto the chain cable: a VCA in the path, the LFO summed into its In; near the drop, on no block; undo restores the cable") {
    const doc::Snapshot start = u.ctx.doc();
    const size_t h0 = u.history();
    const doc::WireId chain = u.pp().edges[u.chainEdge(u.util, u.sat)].wire;
    const Vec2 on = u.onCable(u.chainEdge(u.util, u.sat));
    const graph::Point2 onWorld = u.view().canvas().toWorld(on);
    dropOn(lfo2, "y", on, u.chainEdge(u.util, u.sat));
    REQUIRE(u.history() == h0 + 1);
    CHECK(u.view().canvas().mergeEdge() == kNone);
    CHECK(u.ctx.status().find("Drop on the cable") == std::string::npos);  // BR22.H: the hint goes with the drag
    CHECK(doc::findWire(*u.ctx.doc(), chain) == nullptr);
    const std::vector<doc::DeviceId> list = u.path(u.keys);  // spliced into the main path (TX.all-free)
    REQUIRE(list.size() == 4);
    CHECK(list[1] == u.util);
    const doc::DeviceId vca = list[2];
    CHECK(vca == newestVca());
    CHECK(list[3] == u.sat);
    checkMerge(vca, lfo2, "y", u.util);
    // Placed at the drop (its centre near it) and on no other block.
    const Node& vn = u.pp().nodes[u.node(vca)];
    CHECK(std::hypot(vn.x + vn.w * 0.5f - onWorld.x, vn.y + vn.h * 0.5f - onWorld.y) < 4.0f * std::max(vn.w, vn.h));
    for (const Node& n : u.pp().nodes)
      if (n.kind == NodeKind::Device && n.device != vca && n.capsule == kNone && !n.groupOpen)
        CHECK_MESSAGE((n.x + n.w <= vn.x || vn.x + vn.w <= n.x || n.y + n.h <= vn.y || vn.y + vn.h <= n.y), "overlaps device " << n.device.value);
    CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
    REQUIRE(u.ctx.undo());
    CHECK(u.ctx.doc() == start);
    CHECK(doc::findWire(*u.ctx.doc(), chain) != nullptr);
  }
  SUBCASE("onto a modulation wire: LFO -> VCA -> the gain block's g; moving off the cable drops the highlight") {
    const doc::Snapshot start = u.ctx.doc();
    const size_t h0 = u.history();
    const Vec2 on = u.onCable(u.wireEdge(u.lfoWire));
    // Hovered, then moved away to empty canvas: no cable shown, and the drop there is the node menu as ever.
    const Vec2 from = u.outPin(lfo2, "y");
    u.d.down(from);
    u.d.move({(from.x + on.x) * 0.5f, (from.y + on.y) * 0.5f});
    u.d.move(on);
    CHECK(u.view().canvas().mergeEdge() == u.wireEdge(u.lfoWire));
    const Vec2 empty = u.dev(u.emptyWorld());
    u.d.move(empty);
    CHECK(u.ctx.status().find("Drop on the cable") == std::string::npos);  // BR22.H: the hint goes with the drag
    CHECK(u.view().canvas().mergeEdge() == kNone);
    CHECK(u.view().canvas().selection().wires.empty());
    u.d.up(empty);
    u.d.step();
    CHECK(u.menu() != nullptr);
    CHECK(u.history() == h0);
    REQUIRE(u.d.press("Escape") != KeyResult::Unhandled);
    u.d.step();
    u.view().sync();
    // Dropped on it this time.
    dropOn(lfo2, "y", u.onCable(u.wireEdge(u.lfoWire)), u.wireEdge(u.lfoWire));
    REQUIRE(u.history() == h0 + 1);
    const doc::DeviceId vca = newestVca();
    REQUIRE(vca.valid());
    const MainPorts mp = u.view().mainPorts(vca);
    CHECK(doc::findWire(*u.ctx.doc(), u.lfoWire) == nullptr);
    CHECK(u.wired(u.lfo, "y", vca, mp.in));
    CHECK(u.wired(vca, mp.out, u.util, "g"));
    checkMerge(vca, lfo2, "y", u.lfo);
    CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
    REQUIRE(u.ctx.undo());
    CHECK(u.ctx.doc() == start);
  }
  SUBCASE("inside an opened group: the VCA goes into that group") {
    const doc::DeviceId pa = test_blocks::addModule(st, u.keys, "phase_acc", doc::ops::kOffPath);
    const doc::DeviceId phasor = test_blocks::member(*u.ctx.doc(), pa, "phasor");
    const doc::DeviceId addPhase = test_blocks::member(*u.ctx.doc(), pa, "+ phase");
    doc::WireId inner;
    for (const doc::Wire& w : u.wires())
      if (w.from == phasor && w.port == "out" && w.to == addPhase && w.param == "a") inner = w.id;
    REQUIRE(inner.valid());
    u.view().setGroupOpen(pa, true);
    u.fit();
    const doc::Snapshot start = u.ctx.doc();
    const size_t h0 = u.history();
    dropOn(lfo2, "y", u.onCable(u.cableOf(inner)), u.cableOf(inner));
    REQUIRE(u.history() == h0 + 1);
    const doc::DeviceId vca = newestVca();
    REQUIRE(u.device(vca) != nullptr);
    CHECK(u.device(vca)->group == pa);
    CHECK(doc::findWire(*u.ctx.doc(), inner) == nullptr);
    CHECK(u.wired(phasor, "out", vca, u.view().mainPorts(vca).in));
    checkMerge(vca, lfo2, "y", phasor);
    CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
    REQUIRE(u.ctx.undo());
    CHECK(u.ctx.doc() == start);
  }
  SUBCASE("onto a lane cable (the shot: Lanes -> Merge): the cables through the VCA keep its lanes") {
    const doc::DeviceId lanes = test_blocks::addModule(st, u.keys, "lanes", doc::ops::kOffPath);
    const doc::DeviceId merge = test_blocks::addModule(st, u.keys, "merge", doc::ops::kOffPath);
    auto e = doc::ops::connectWire(*st.current(), st.ids(), lanes, std::string(doc::kMainPort), merge, std::string(doc::kMainPort));
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    const doc::WireId laneWire = e->wires.at(0);
    const doc::LaneShape shape = doc::laneWidths(*u.ctx.doc()).shapeOf(laneWire);
    REQUIRE(shape.valid());
    u.view().sync();
    u.fit();
    dropOn(lfo2, "y", u.onCable(u.cableOf(laneWire)), u.cableOf(laneWire));
    const doc::DeviceId vca = newestVca();
    REQUIRE(vca.valid());
    const doc::LaneWidths lw = doc::laneWidths(*u.ctx.doc());
    int through = 0;
    for (const doc::Wire& w : u.wires())
      if ((w.from == lanes && w.to == vca) || (w.from == vca && w.to == merge)) {
        ++through;
        CHECK(lw.shapeOf(w.id) == shape);
      }
    CHECK(through == 2);
    CHECK(lw.conflicts.empty());
  }
}

// BR.M (bug 2026-11-28_18-14-29): the user's shape — the notes → an Arpeggiator → the instrument group (opened) → more
// blocks on the path, an off-path block, a second track under it; every block placed away from its slot.
namespace {
struct DissolveShape {
  Ui u;
  doc::DeviceId arp;
  // Every block's world place (top-level blocks, group members, the other band's), by device id.
  using Places = std::vector<std::pair<uint32_t, graph::Point2>>;
  Places before;

  DissolveShape() {
    const auto e = doc::ops::addDevice(*u.ctx.doc(), u.ctx.store().ids(), u.keys, doc::noteDevicePatch("arpeggiator"),
                                       doc::DeviceKind::AudioEffect);
    REQUIRE(e.ok());
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
    arp = u.newest();
    REQUIRE(arp.valid());
    REQUIRE(u.path(u.keys) == std::vector<doc::DeviceId>{arp, u.synth, u.util, u.sat});
    u.view().sync();
    const std::array<std::pair<doc::DeviceId, Vec2>, 5> moves{{{arp, {84, 53}}, {u.synth, {-40, 120}}, {u.util, {60, -30}},
                                                              {u.sat, {200, 90}}, {u.lfo, {-30, 40}}}};
    for (const auto& [id, by] : moves) {
      const uint32_t one[1] = {id.value};
      u.view().nudge(one, by.x, by.y);
    }
    u.view().sync();
    before = shown();
    REQUIRE(before.size() >= 6);
  }
  Places shown() const {
    Places out;
    for (const Node& n : u.pp().nodes)
      if (n.kind == NodeKind::Device && n.device.valid()) out.push_back({n.device.value, {n.x, n.y}});
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return out;
  }
  // Every block of `before` but the dissolved one shown exactly where it was (and nothing else).
  void same(const char* when) const {
    const bool gone = u.device(arp) == nullptr;
    const Places now = shown();
    for (const auto& [id, at] : before) {
      if (id == arp.value && gone) continue;
      const auto it = std::find_if(now.begin(), now.end(), [&](const auto& p) { return p.first == id; });
      REQUIRE_MESSAGE(it != now.end(), when << ": block " << id << " not shown");
      CHECK_MESSAGE(std::fabs(it->second.x - at.x) < 0.5f, when << ": block " << id << " x " << at.x << " -> " << it->second.x);
      CHECK_MESSAGE(std::fabs(it->second.y - at.y) < 0.5f, when << ": block " << id << " y " << at.y << " -> " << it->second.y);
    }
    CHECK(now.size() == before.size() - (gone ? 1u : 0u));
  }
  // The dissolve's document result: the Arpeggiator gone, the notes run into the instrument, every other block there.
  void dissolved(const char* when) const {
    CHECK(u.device(arp) == nullptr);
    CHECK(u.path(u.keys) == std::vector<doc::DeviceId>{u.synth, u.util, u.sat});
    for (const doc::DeviceId d : {u.synth, u.util, u.sat, u.lfo}) CHECK_MESSAGE(u.device(d) != nullptr, when);
    same(when);
  }
};
}  // namespace

// Dissolving the Arpeggiator through real dispatch (selected, Delete: BR21.D) removes it and joins the notes to the
// instrument; no other block, group member or band moves, nor on undo / redo.
TEST_CASE("node menu: dissolve keeps every other block where it was — the path's slots shift, the blocks do not") {
  DissolveShape s;
  Ui& u = s.u;
  const size_t h0 = u.history();
  const uint32_t sn = u.view().scene().sceneNode[u.node(s.arp)];
  const uint32_t one[1] = {sn};
  u.view().canvas().select(one, {});
  u.d.tree().setFocus(&u.view().canvas());
  u.d.press("Delete");
  u.d.step();
  u.view().sync();
  CHECK(u.history() == h0 + 1);
  s.dissolved("dissolved");
  REQUIRE(u.ctx.undo());
  u.view().sync();
  REQUIRE(u.device(s.arp) != nullptr);
  CHECK(u.path(u.keys) == std::vector<doc::DeviceId>{s.arp, u.synth, u.util, u.sat});
  s.same("undone");
  REQUIRE(u.ctx.redo());
  u.view().sync();
  s.dissolved("redone");
}

// The op itself (ops::dissolveDevices, as the Device view's Delete dispatches it — no circuit gesture): the same.
TEST_CASE("node menu: ops::dissolveDevices from outside the circuit moves no other block either") {
  DissolveShape s;
  Ui& u = s.u;
  const doc::DeviceId ids[1] = {s.arp};
  const auto e = doc::ops::dissolveDevices(*u.ctx.doc(), u.ctx.store().ids(), &library(), ids);
  REQUIRE(e.ok());
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  u.view().sync();
  s.dissolved("dissolved");
  REQUIRE(u.ctx.undo());
  u.view().sync();
  s.same("undone");
}

TEST_CASE("node menu: a cable released with Ctrl held keeps a new one on the pointer — several targets, one step each") {
  Ui u;
  const size_t h0 = u.history();
  // The LFO's jack onto the Saturator's input pin, Ctrl held: connected, and a cable from the jack stays on the pointer.
  const Vec2 jack = u.outPin(u.lfo, "y");
  const Vec2 satIn = u.inPin(u.sat, "x");
  u.d.down(jack);
  u.d.move({(jack.x + satIn.x) * 0.5f, (jack.y + satIn.y) * 0.5f});
  u.d.move(satIn, mod::kCtrl);
  u.d.up(satIn, PointerButton::Left, mod::kCtrl);
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(u.wired(u.lfo, "y", u.sat, "x"));
  CHECK(u.view().canvas().stickyWire());
  // A plain click on the Utility's input wires it too and ends.
  const Vec2 utilIn = u.inPin(u.util, "x");
  u.d.move(utilIn);
  u.d.click(utilIn);
  u.d.step();
  CHECK(u.history() == h0 + 2);
  CHECK(u.wired(u.lfo, "y", u.util, "x"));
  CHECK_FALSE(u.view().canvas().stickyWire());
  // A plain release ends (no cable kept).
  u.d.drag(u.outPin(u.lfo, "y"), u.inPin(u.synth, "x") , 4);
  CHECK_FALSE(u.view().canvas().stickyWire());
  // (GU.11: the instrument group's main input takes it: wired, one more step)
  while (u.history() > h0) REQUIRE(u.ctx.undo());
  CHECK(u.history() == h0);
}

TEST_CASE("node menu: push-apart — a spawn onto a block lands beside it, a block moved onto it pushes them apart (settled, "
          "animated: frames stop); bands grow") {
  Ui u;
  auto rectOf = [&](doc::DeviceId id) {
    const Node& n = u.pp().nodes[u.node(id)];
    return std::array<float, 4>{n.x, n.y, n.x + n.w, n.y + n.h};
  };
  auto apart = [&](doc::DeviceId a, doc::DeviceId b) {
    const auto ra = rectOf(a), rb = rectOf(b);
    return ra[2] + ProjectPatchView::kPushGap - 1.0f <= rb[0] || rb[2] + ProjectPatchView::kPushGap - 1.0f <= ra[0] ||
           ra[3] + ProjectPatchView::kPushGap - 1.0f <= rb[1] || rb[3] + ProjectPatchView::kPushGap - 1.0f <= ra[1];
  };
  // Onto the free LFO (bug-spawn-resize): the new block at the nearest free spot, a gap from it; the LFO stays.
  const Node& ln = u.pp().nodes[u.node(u.lfo)];
  const graph::Point2 onLfo{ln.x + ln.w * 0.5f, ln.y + ln.h * 0.5f};
  const std::array<float, 4> lfo0 = rectOf(u.lfo);
  const doc::DeviceId a = u.view().spawnNode(ProjectPatchView::specChoice("tanh"), onLfo);
  REQUIRE(a.valid());
  CHECK_FALSE(u.view().pushing());
  CHECK(apart(a, u.lfo));
  CHECK(rectOf(u.lfo) == lfo0);
  CHECK(u.view().overlappingBlocks().empty());
  // Animated: a block moved onto the LFO pushes them apart — frames while they move, none once settled.
  u.view().setPushAnimated(true);
  const doc::DeviceId b = u.view().spawnNode(ProjectPatchView::specChoice("tanh"), u.emptyWorld());
  REQUIRE(b.valid());
  CHECK_FALSE(u.view().pushing());
  {
    const Node& bn = u.pp().nodes[u.node(b)];
    const Node& l = u.pp().nodes[u.node(u.lfo)];
    u.view().nudge(b.value, l.x + l.w * 0.5f - (bn.x + bn.w * 0.5f), l.y + l.h * 0.5f - (bn.y + bn.h * 0.5f));
  }
  CHECK(u.view().pushing());
  const uint64_t f0 = u.d.framesDrawn();
  u.d.advance(2.0);
  CHECK_FALSE(u.view().pushing());
  CHECK(u.d.framesDrawn() > f0);
  CHECK(u.view().pushFrames() > 2);
  CHECK(u.view().pushFrames() < 240);  // settled well before the cap
  CHECK(apart(b, u.lfo));
  CHECK(apart(b, a));
  const uint64_t f1 = u.d.framesDrawn();
  u.d.advance(1.0);
  CHECK(u.d.framesDrawn() == f1);  // idle: no frames
  // The band grows to hold a block placed past its bottom edge; the band below moves down by as much.
  const uint32_t kb = u.pp().bandOf(u.keys), bb = u.pp().bandOf(u.bass);
  const float h0 = u.pp().bands[kb].h, y0 = u.pp().bands[bb].y;
  const Node& an = u.pp().nodes[u.node(a)];
  const float past = u.pp().bands[kb].y + h0 + 80.0f - (an.y + an.h);
  u.view().nudge(a.value, 0.0f, past);
  const Node& moved = u.pp().nodes[u.node(a)];
  const Band& grown = u.pp().bands[kb];
  CHECK(grown.y + grown.h >= moved.y + moved.h + metrics::kBandPad);
  CHECK(u.pp().bands[bb].y - y0 == doctest::Approx(grown.h - h0));
  CHECK(u.pp().bands[bb].y >= grown.y + grown.h);
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
}

TEST_CASE("node menu: the circuit editor — Tab at the pointer, an atom, a meta module, `* 2` (the operator and its operand)") {
  TestDriver d{1200, 700};
  auto& root = d.setRoot<Widget>("root");
  root.setLayout(LayoutKind::Stack);
  (void)root.add<OverlayLayer>("overlay");
  d.tree().layoutNow();
  auto doc = PatchEditor::fromText(std::string(PQ_TEST_DATA_DIR) + "/../stdlib/editor_ui_test.pqp",
                                   "patch Drive {\n  in x : audio\n  out y : audio\n  y = tanh(x)\n}\n");
  REQUIRE(doc.ok());
  CircuitEditor* ed = openCircuitEditor(root, std::move(*doc));
  REQUIRE(ed != nullptr);
  d.tree().layoutNow();
  d.tree().setFocus(&ed->canvas());
  const size_t n0 = ed->document().drawn(0).nodeCount();
  const ui::IRect r = ed->canvas().rect();
  const Vec2 at{static_cast<float>(r.x + r.w / 3), static_cast<float>(r.y + r.h / 3)};
  auto menuOf = [&]() -> NodeMenu* {
    auto* layer = OverlayLayer::of(root);
    for (size_t i = layer->childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<NodeMenu*>(&layer->child(i))) return m;
    return nullptr;
  };
  d.move(at);
  REQUIRE(d.press("Tab") == KeyResult::Widget);
  NodeMenu* m = menuOf();
  REQUIRE(m != nullptr);
  CHECK(m->catalog().scope == NodeCatalog::Scope::Circuit);
  // TM.1: the first tab (topmost in the rail) is Modules, and it is the one open; there is no Atoms tab and an empty
  // query lists no atom.
  CHECK(m->tab() == NodeTab::MetaModules);
  CHECK(tabName(NodeTab::MetaModules) == "Modules");
  for (uint8_t t = 1; t < static_cast<uint8_t>(NodeTab::Count); ++t) {
    CHECK(m->tabRect(NodeTab::MetaModules).y < m->tabRect(static_cast<NodeTab>(t)).y);
    CHECK(tabName(static_cast<NodeTab>(t)) != "Atoms");
  }
  REQUIRE_FALSE(m->rows().empty());
  for (const auto& row : m->rows()) CHECK(row.category != NodeCategory::Atoms);
  d.type("x");  // a query lights All; cleared, the menu is back on Modules
  CHECK(m->tab() == NodeTab::All);
  d.press("Backspace");
  CHECK(m->tab() == NodeTab::MetaModules);
  // Typing an atom's name searches All (no tab picked yet); its exact name comes first — BR22.L: after the module of
  // that name, Noise (noise was the first): Down and Return place the atom.
  d.type("noise");
  CHECK(m->tab() == NodeTab::All);
  REQUIRE(m->highlightedEntry() != nullptr);
  CHECK(m->highlightedEntry()->name == "Noise");
  d.press("Down");
  CHECK(m->highlightedEntry()->name == "noise");
  d.press("Return");
  d.step();
  CHECK(ed->document().drawn(0).nodeCount() == n0 + 1);
  {
    const graph::Patch& p = ed->document().drawn(0);
    bool found = false;
    for (graph::NodeIndex k = 0; k < p.nodeCount(); ++k)
      if (p.node(k).kind == graph::NodeKind::Atom && graph::atomSignature(p.node(k).atom).name == "noise") {
        found = true;
        CHECK(std::abs(p.layout(k).x - ed->canvas().toWorld(at).x) <= 4.0f);  // at the pointer
      }
    CHECK(found);
  }
  // A meta module: its call. (GU.4: the Envelope; the VCA is a module now, a project block.)
  d.move(at);
  REQUIRE(d.press("Tab") == KeyResult::Widget);
  d.type("envelope");
  REQUIRE(menuOf() != nullptr);
  REQUIRE(menuOf()->highlightedEntry() != nullptr);
  d.press("Return");
  d.step();
  CHECK_MESSAGE(ed->document().text().find("meta_envelope(") != std::string::npos, ed->status() << " | " << ed->document().text());
  // `* 2`: the multiply and its literal operand, one history step.
  const size_t steps = ed->document().historySize();
  d.move(at);
  REQUIRE(d.press("Tab") == KeyResult::Widget);
  d.type("* 2");
  REQUIRE(menuOf() != nullptr);
  CHECK(menuOf()->specOffered());
  d.press("Return");
  d.step();
  CHECK(ed->document().historySize() == steps + 1);
  CHECK_MESSAGE(ed->document().text().find("mul(b: 2)") != std::string::npos, ed->status() << " | " << ed->document().text());
  // A wire from `x`'s output released on empty space: the menu (nodes with an input first); the node arrives wired from
  // `x`, one history step.
  {
    const CircuitScene& sc = *ed->canvas().scene();
    const graph::Patch& p = ed->document().drawn(0);
    const auto xi = p.findByName("x");
    REQUIRE(xi.has_value());
    Vec2 from{};
    bool found = false;
    for (const ScenePin& pin : sc.pins)
      if (pin.node == *xi && !pin.input) {
        from = ed->canvas().toDevice({pin.x, pin.y});
        found = true;
      }
    REQUIRE(found);
    const Vec2 to{static_cast<float>(r.x + r.w / 2), static_cast<float>(r.bottom() - 60)};
    REQUIRE(ed->canvas().hitTest(to).kind == CanvasHit::Kind::None);
    const size_t before = ed->document().historySize();
    d.drag(from, to, 6);
    NodeMenu* wm = menuOf();
    REQUIRE(wm != nullptr);
    for (const NodeMenu::Row& row : wm->rows())
      if (row.kind == NodeMenu::Row::Kind::Entry) {
        CHECK(wm->catalog().entries[row.entry].hasIn);
        break;
      }
    d.type("abs");
    REQUIRE(wm->highlightedEntry() != nullptr);
    CHECK(wm->highlightedEntry()->name == "abs");
    d.press("Return");
    d.step();
    CHECK(ed->document().historySize() == before + 1);
    CHECK_MESSAGE(ed->document().text().find("abs(x)") != std::string::npos, ed->status() << " | " << ed->document().text());
  }
  d.tree().setRoot(std::make_unique<Widget>());
}

TEST_CASE("node menu: opening it with the full catalog is fast (within a 60 Hz frame)" * doctest::test_suite("perf")) {
  Ui u;
  const Vec2 at = u.dev(u.emptyWorld());
  double worst = 0.0;
  for (int i = 0; i < 20; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    NodeMenu* m = u.view().openSpawnMenu(at);
    u.d.tree().layoutNow();
    u.d.step();  // the frame that shows it
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE(m != nullptr);
    worst = std::max(worst, i == 0 ? 0.0 : ms);  // the first one may build the catalog (cached after)
    u.d.press("Escape");
    u.d.step();
  }
  MESSAGE("node menu open + layout + step (the painted frame: pq_bench_project_patch), worst of 19: " << worst << " ms");
#if PQ_OPTIMIZED
  CHECK(worst <= 16.0);
#endif
}

// ---- TL.7 (user 2026-11-09: "an empty track will basically just have a long cable stretch out … then you can clearly
// just fit in modules and audio effects inbetween") --------------------------------------------------------------------

TEST_CASE("TL.7: an empty audio track is one long, nearly straight cable from its lane's left end to its mixer at the "
          "right end; Z on it inserts an effect between them; a MIDI lane's cable leaves right of its port chips") {
  Ui u;
  doc::DocumentStore& st = u.ctx.store();
  auto made = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, u.bass, "Loop");
  REQUIRE(made.ok());
  REQUIRE(st.dispatch(made->command).ok());
  const doc::TrackId loop = made->tracks.at(0);
  u.view().sync();
  u.d.tree().layoutNow();
  const ProjectPatch& pp = u.pp();
  const uint32_t bi = pp.bandOf(loop);
  REQUIRE(bi != kNone);
  const Band& b = pp.bands[bi];
  REQUIRE(b.source != kNone);
  REQUIRE(pp.nodes[b.source].kind == NodeKind::Lane);
  REQUIRE(b.mixer != kNone);
  const Node& m = pp.nodes[b.mixer];
  // The mixer: at the lanes' right end, its input on the band's spine (nothing else on it: its own pin row sets it).
  CHECK(m.x + m.w == doctest::Approx(pp.laneX1 + metrics::kLaneInset - 12.0f));
  CHECK(m.y + pinOffset(m, 0) == doctest::Approx(b.y + metrics::kTitle + std::max(metrics::kPinTop, pinOffset(m, 0))));
  // BR.input-port: the lane's link is drawn into the band's input socket at its left edge; the one cable goes on from
  // the socket into the mixer (the same wire).
  REQUIRE(b.input != kNone);
  uint32_t trace = kNone, cable = kNone;
  for (uint32_t i = 0; i < pp.edges.size(); ++i) {
    if (pp.edges[i].from == b.source) {
      CHECK(trace == kNone);
      trace = i;
    }
    if (pp.edges[i].from == b.input) {
      CHECK(cable == kNone);
      cable = i;
    }
  }
  REQUIRE(trace != kNone);
  REQUIRE(cable != kNone);
  CHECK(pp.edges[trace].to == b.mixer);
  CHECK(pp.edges[trace].drawnTo == b.input);
  CHECK_FALSE(pp.edges[trace].cable);
  const Edge& e = pp.edges[cable];
  CHECK(e.to == b.mixer);
  CHECK(e.cable);
  CHECK(e.wire == pp.edges[trace].wire);
  CHECK(e.points.front().x == doctest::Approx(b.x0 + metrics::kInputInset));
  REQUIRE(e.points.size() == 2);
  const graph::Point2 a = e.points.front(), z = e.points.back();
  const float chord = std::hypot(z.x - a.x, z.y - a.y);
  CHECK(chord > 600.0f);  // it stretches across
  // CB.1: a signal cable — orthogonal from the socket to the mixer's input (no rope, no sag): out to the right, one
  // vertical, in from the left.
  CHECK(e.ortho);
  {
    uint32_t sw = kNone;
    for (uint32_t w = 0; w < u.view().scene().modelEdge.size(); ++w)
      if (u.view().scene().modelEdge[w] == cable) sw = w;
    REQUIRE(sw != kNone);
    const std::span<const graph::Point2> pts = u.view().canvas().cablePoints(sw);
    REQUIRE(pts.size() >= 2);
    CHECK(pts.size() <= 4);
    for (size_t k = 0; k + 1 < pts.size(); ++k) CHECK((pts[k].x == pts[k + 1].x || pts[k].y == pts[k + 1].y));
    CHECK(pts.front() == a);
    CHECK(pts.back() == z);
  }

  // Z over that cable (real dispatch): an effect on the track's main path, between the lane's left end and the mixer.
  {
    const Band bb = b;  // (the view may rebuild its model below)
    const ui::IRect r = u.view().canvas().rect();
    const double span = static_cast<double>(bb.x1 + 40.0f - (bb.x0 - 40.0f));
    CircuitCanvas::View v;
    v.zoom = std::min({1.0, static_cast<double>(r.w) / span, static_cast<double>(r.h) / static_cast<double>(bb.h + 80.0f)});
    v.x = bb.x0 - 40.0f;
    v.y = bb.y - 40.0f;
    u.view().canvas().setView(v);
    u.d.tree().layoutNow();
    u.d.step();
  }
  const size_t h0 = u.history();
  // The pointer on the cable halfway along (bug-spawn-resize: Z places the VCA at the pointer).
  Vec2 halfway{-1.0f, -1.0f};
  {
    const Edge& ce = u.pp().edges[cable];
    const float mx = (ce.points.front().x + ce.points.back().x) * 0.5f;
    // (CB.1: the cable is orthogonal — at its middle x it is the path's vertical: the point halfway down that, so the
    // block placed at the pointer has room above and below it in the band.)
    const float ya = std::min(ce.points.front().y, ce.points.back().y), yb = std::max(ce.points.front().y, ce.points.back().y);
    std::vector<Vec2> on;
    for (float y = ya - 80.0f; y <= yb + 80.0f; y += 1.0f)
      if (const Vec2 p = u.dev({mx, y}); u.view().canvas().edgeAt(p) == cable && u.clear(p)) on.push_back(p);
    if (!on.empty()) halfway = on[on.size() / 2];
  }
  REQUIRE(halfway.x >= 0.0f);
  const graph::Point2 pointer = u.view().canvas().toWorld(halfway);
  u.d.move(halfway);
  u.d.keyDown('z');
  u.d.keyUp('z');
  u.view().sync();
  CHECK(u.history() == h0 + 1);
  const std::vector<doc::DeviceId> list = u.path(loop);
  REQUIRE(list.size() == 1);
  REQUIRE(u.device(list[0]) != nullptr);
  CHECK(u.device(list[0])->name == "VCA");
  {
    const ProjectPatch& q = u.pp();
    const Band& lb = q.bands[q.bandOf(loop)];
    const Node& vca = q.nodes[u.node(list[0])];
    const Node& mx = q.nodes[lb.mixer];
    CHECK(vca.x > q.laneX0);
    CHECK(vca.x + vca.w < mx.x);
    CHECK(mx.x + mx.w == doctest::Approx(q.laneX1 + metrics::kLaneInset - 12.0f));  // the mixer stayed at the end
    CHECK(vca.y >= lb.y + metrics::kTitle);  // in its band (Z places it where the cable was, on the pointer)
    CHECK(vca.y + vca.h <= lb.laneY);
    CHECK(std::fabs(vca.x + vca.w * 0.5f - pointer.x) < 1.0f);  // nothing there: at the pointer
    // (CB.1: the cable's vertical is short and near the band's top: the block is kept inside the band, so it covers
    // the pointer rather than being centred on it — the rope used to sag to where there was room)
    // CB.2 (checked with the numbers: pointer y 1068, block 138 tall at its spawn scale 1.15, band top 1000 + the 20 of
    // its title strip): centred on the pointer its top would be at 999 — 21 above the title strip's bottom — and
    // placeAt never puts a block above that ("never above its band's title strip"): so it is exactly there. Not the
    // cable's doing: the rope only happened to sag further down the band.
    CHECK(pointer.y >= vca.y);
    CHECK(pointer.y <= vca.y + vca.h);
    CHECK(std::fabs(vca.y - std::max(pointer.y - 0.5f * vca.h, lb.y + metrics::kTitle)) < 1.0f);
    // The lane's cable now into the VCA, still from the lane's left end.
    bool found = false;
    for (const Edge& f : q.edges)
      if (f.from == lb.source) {
        CHECK(f.to == u.node(list[0]));
        CHECK(f.tapX == doctest::Approx(q.laneX0));
        found = true;
      }
    CHECK(found);
  }
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  REQUIRE(u.ctx.undo());

  // A MIDI lane: BR22.B — its notes go out of the lane's left end into the band's input jack, and a cable of the same
  // wire on from the jack (a press on a chip still starts a new cable).
  {
    const ProjectPatch& q = u.pp();
    const Band& kb = q.bands[q.bandOf(u.keys)];
    REQUIRE(kb.input != kNone);
    const Node& lane = q.nodes[kb.source];
    bool found = false;
    for (const Edge& f : q.edges)
      if (f.from == kb.source && f.kind == EdgeKind::Notes) {
        CHECK(f.drawnTo == kb.input);
        REQUIRE(f.points.size() >= 2);
        CHECK(f.points.front().x == doctest::Approx(lane.x));
        CHECK(f.points.back().x == doctest::Approx(q.nodes[kb.input].x));
        bool on = false;
        for (const Edge& g : q.edges) on = on || (g.from == kb.input && g.wire == f.wire && g.to == f.to);
        CHECK(on);
        found = true;
      }
    CHECK(found);
  }
}

TEST_CASE("render: project-node-menu matches the golden image") {
  const char* name = "project-node-menu";
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(name, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(name, {}, w, h, {}, o, &library());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(name) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &d));
  MESSAGE(std::string(name) << ": " << pq::ui::test::describe(d));
}

TEST_CASE("render: project-node-menu-plugins (PB.2: the Plugins tab, vendors as secondary text) matches the golden image") {
  const char* name = "project-node-menu-plugins";
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(name, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(name, {}, w, h, {}, o, &library());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(name) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &d));
  MESSAGE(std::string(name) << ": " << pq::ui::test::describe(d));
}

// PB.2: the scanned plugins in the node menu: a Plugins tab (Plugin instruments / Plugin effects, the vendor as each
// row's secondary text), filtered by typing (name or vendor); a pick adds the plugin exactly as a browser drop does
// (loadDeviceItem at the end of the track's chain: the same op, one undo step).
TEST_CASE("node menu (PB.2): Tab, the Plugins tab, type, pick — the plugin is added as a browser drop adds it, one undo step") {
  Ui u;
  u.ctx.setPluginCatalog([] { return demoPluginCatalog(); });
  const graph::Point2 at = u.emptyWorld();
  u.d.move(u.dev(at));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  NodeMenu* m = u.menu();
  REQUIRE(m != nullptr);
  m->finishOpening();
  u.d.tree().layoutNow();
  u.d.click({static_cast<float>(m->tabRect(NodeTab::Plugins).x + 20), static_cast<float>(m->tabRect(NodeTab::Plugins).y + m->tabRect(NodeTab::Plugins).h / 2)});
  REQUIRE(u.menu() == m);
  CHECK(m->tab() == NodeTab::Plugins);
  // Instruments, then effects; one entry per plugin (its default format), the vendor as its detail.
  std::vector<std::string> shown;
  for (const NodeMenu::Row& r : m->rows())
    shown.push_back(r.kind == NodeMenu::Row::Kind::Header ? "#" + std::string(categoryName(r.category)) : m->catalog().entries[r.entry].name);
  CHECK(shown == std::vector<std::string>{"#Plugin instruments", "pq_test_synth", "#Plugin effects", "Tape Echo", "pq_test_fx"});
  REQUIRE(m->highlightedEntry() != nullptr);
  CHECK(m->highlightedEntry()->detail == "pqdaw tests");
  CHECK(m->highlightedEntry()->item == NodeItem::Plugin);
  // Typed: by name, and by vendor (focus stayed in the menu after the tab click).
  u.d.type("echo works");
  CHECK(m->query() == "echo works");
  shown.clear();
  for (const NodeMenu::Row& r : m->rows())
    if (r.kind == NodeMenu::Row::Kind::Entry) shown.push_back(m->catalog().entries[r.entry].name);
  CHECK(shown == std::vector<std::string>{"Tape Echo"});
  for (int i = 0; i < 10; ++i) u.d.press("Backspace");
  u.d.type("tape");
  REQUIRE(m->highlightedEntry() != nullptr);
  CHECK(m->highlightedEntry()->name == "Tape Echo");
  CHECK(m->highlightedEntry()->detail == "Echo Works");
  // Pick it with a click on its row.
  const doc::Snapshot start = u.ctx.doc();
  const size_t h0 = u.history();
  const ui::IRect row = m->rowRect(m->highlighted());
  REQUIRE(row.h > 0);
  u.d.click({static_cast<float>(row.x + row.w / 3), static_cast<float>(row.y + row.h / 2)});
  u.d.step();
  u.view().sync();
  CHECK(u.menu() == nullptr);
  CHECK(u.history() == h0 + 1);  // one undo step
  const doc::DeviceId made = u.newest();
  const doc::Device* dv = u.device(made);
  REQUIRE(dv != nullptr);
  REQUIRE(doc::isPluginDevice(*dv));
  CHECK(dv->plugin->name == "Tape Echo");
  CHECK(dv->plugin->format == "vst3");
  CHECK(doc::findDevice(*u.ctx.doc(), made).track->id == u.keys);
  // As the browser's drop adds it (loadDeviceItem, kAppend): the last block of the track's chain; undo takes it away.
  CHECK(u.path(u.keys).back() == made);
  CHECK(dv->kind == doc::DeviceKind::AudioEffect);
  REQUIRE(u.ctx.undo());
  CHECK(u.ctx.doc() == start);
}

// PB.3: an effect plugin picked from a cable's node menu goes onto that cable as any effect does (PB.2 placed it at the
// end of the track's chain, unwired, and Tab on a cable refused it): Tab over a cable → spliced in (the cable's source
// → its main input, its main output → the cable's target); a cable dropped on empty space → wired from it. Each one
// undo step (the plugin is added as a browser drop adds it, inside the same gesture). By real dispatch: Tab, the
// Plugins tab, typed, Return.
namespace {
void pickPlugin(NodeMenu* m, ui::TestDriver& d, std::string_view query, std::string_view name) {
  REQUIRE(m != nullptr);
  m->finishOpening();
  d.tree().layoutNow();
  const ui::IRect tab = m->tabRect(NodeTab::Plugins);
  d.click({static_cast<float>(tab.x + 20), static_cast<float>(tab.y + tab.h / 2)});
  REQUIRE(m->tab() == NodeTab::Plugins);
  d.type(query);
  REQUIRE(m->highlightedEntry() != nullptr);
  REQUIRE(m->highlightedEntry()->name == name);
  REQUIRE(d.press("Return") == KeyResult::Widget);
  d.step();
}
}  // namespace

TEST_CASE("node menu (PB.3): an effect plugin from a cable's Tab menu is spliced into the cable; from a dropped cable, wired from it — one undo step each") {
  Ui u;
  u.ctx.setPluginCatalog([] { return demoPluginCatalog(); });
  // ---- Tab over a cable: spliced in ----
  {
    const size_t h0 = u.history();
    const doc::Snapshot start = u.ctx.doc();
    u.d.move(u.onCable(u.wireEdge(u.lfoWire)));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.d.step();
    pickPlugin(u.menu(), u.d, "tape", "Tape Echo");
    u.view().sync();
    CHECK(u.menu() == nullptr);
    CHECK(u.history() == h0 + 1);  // one undo step
    const doc::DeviceId fx = u.newest();
    const doc::Device* dv = u.device(fx);
    REQUIRE(dv != nullptr);
    REQUIRE(doc::isPluginDevice(*dv));
    CHECK(dv->plugin->name == "Tape Echo");
    CHECK(dv->kind == doc::DeviceKind::AudioEffect);
    CHECK(all_free::offPath(*u.ctx.doc(), fx));  // not appended to the chain: a block on the cable
    const MainPorts mp = u.view().mainPorts(fx);
    REQUIRE_FALSE(mp.in.empty());
    REQUIRE_FALSE(mp.out.empty());
    CHECK(u.wired(u.lfo, "y", fx, mp.in));
    CHECK(u.wired(fx, mp.out, u.util, "g"));
    CHECK(doc::findWire(*u.ctx.doc(), u.lfoWire) == nullptr);
    CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
    REQUIRE(u.ctx.undo());
    CHECK(u.ctx.doc() == start);  // the plugin and the splice: gone in one step
    u.view().sync();
  }
  // ---- a cable from an output dropped on empty space: wired from it ----
  {
    const size_t h0 = u.history();
    const doc::Snapshot start = u.ctx.doc();
    const graph::Point2 at = u.emptyWorld();
    u.d.drag(u.outPin(u.sat, "out"), u.dev(at), 6);
    pickPlugin(u.menu(), u.d, "tape", "Tape Echo");
    u.view().sync();
    CHECK(u.history() == h0 + 1);
    const doc::DeviceId fx = u.newest();
    const doc::Device* dv = u.device(fx);
    REQUIRE(dv != nullptr);
    REQUIRE(doc::isPluginDevice(*dv));
    CHECK(all_free::offPath(*u.ctx.doc(), fx));
    const MainPorts mp = u.view().mainPorts(fx);
    REQUIRE_FALSE(mp.in.empty());
    CHECK(u.wired(u.sat, "out", fx, mp.in));
    CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
    REQUIRE(u.ctx.undo());
    CHECK(u.ctx.doc() == start);
  }
  // ---- an instrument plugin on a cable that is not the notes: refused with the reason, nothing added ----
  {
    const size_t h0 = u.history();
    u.view().sync();
    u.d.move(u.onCable(u.wireEdge(u.lfoWire)));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.d.step();
    pickPlugin(u.menu(), u.d, "synth", "pq_test_synth");
    CHECK(u.history() == h0);
    CHECK_MESSAGE(u.ctx.status().find("instrument") != std::string::npos, u.ctx.status());
  }
}

TEST_CASE("render: project-cable-drag matches the golden image") {
  const char* name = "project-cable-drag";
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(name, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(name, {}, w, h, {}, o, &library());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(name) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &d));
  MESSAGE(std::string(name) << ": " << pq::ui::test::describe(d));
}

TEST_CASE("node menu (GU.10): the stock presets spawn as their group presets — Utility closed as its panel, one undo step "
          "— real dispatch") {
  Ui u;
  const graph::Point2 at = u.emptyWorld();
  const size_t h0 = u.history();
  u.d.move(u.dev(at));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.type("utility");
  REQUIRE(u.menu() != nullptr);
  // (The tests' stand-in Utility patch is listed too: walk down to the module.)
  for (int k = 0; k < 8 && (u.menu()->highlightedEntry() == nullptr || u.menu()->highlightedEntry()->key != "module:utility"); ++k)
    u.d.press("Down");
  REQUIRE(u.menu()->highlightedEntry() != nullptr);
  REQUIRE(u.menu()->highlightedEntry()->key == "module:utility");
  u.d.press("Return");
  u.d.step();
  u.view().sync();
  CHECK(u.menu() == nullptr);
  CHECK(u.history() == h0 + 1);
  const doc::DeviceId made = u.newest();
  const doc::Device* g = u.device(made);
  REQUIRE(g != nullptr);
  CHECK(doc::isGroupDevice(*g));
  CHECK(g->name == "Utility");
  REQUIRE(g->panel != nullptr);
  CHECK(g->panel->elements.size() == 12);
  CHECK(doc::groupMembersDeep(u.track(u.keys).devices, made).size() > 40);  // its atom and value blocks
  const Node& n = u.pp().nodes[u.node(made)];
  CHECK(n.group);
  CHECK_FALSE(n.groupOpen);  // a panelled group spawns closed: its panel
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  REQUIRE(u.ctx.undo());
  CHECK(u.device(made) == nullptr);
}

// ---- TX.ports-always (bug report 2026-11-12_21-24-59: "a placed envelope doesnt have an input or output node … make sure
// that literally everything has a clean, clickable and interactable input/output node") -----------------------------------
// The cause: a closed block inside an OPENED group (the user placed the Envelope with the pointer over the instrument
// group's capsule) kept its main ports on its edges instead of orbiting, and a block drawn as a panel or a group's panel
// draws no jacks: nothing showed its ports until a cable's plug sat there. Now every closed block's main ports orbit,
// wherever it sits; only an atom block's circuit symbol keeps its leads (stubs the canvas draws).

namespace {

// A world point inside the opened instrument group's capsule, clear of its blocks, pins and cables.
graph::Point2 insideCapsule(const Ui& u) {
  const uint32_t c = u.node(u.synth);
  const Node& cap = u.pp().nodes[c];
  REQUIRE(cap.group);
  REQUIRE(cap.groupOpen);
  for (float y = cap.y + metrics::kCapsuleTitle + 16.0f; y < cap.y + cap.h - 24.0f; y += 8.0f)
    // (BR.patch-io: clear of the frame's socket column on its left, where the In terminal was: a block placed centred
    // at the frame's very edge would hang out of the band)
    for (float x = cap.x + 64.0f; x < cap.x + cap.w - 24.0f; x += 8.0f) {
      const Vec2 p = u.dev({x, y});
      if (u.view().canvas().nodeAt(p) == c && !u.view().canvas().pinAt(p).valid() && u.view().canvas().edgeAt(p) == kNone)
        return {x, y};
    }
  FAIL("no empty point in the capsule");
  return {};
}

// Block `id`'s main input / output (as its document signature says it has them): in the scene, drawn (an orbiting port
// the canvas paints, or a lead stub: a symbol's, an opened group's In / Out terminal's), hit there by the canvas (hover)
// and by the press's pin test (the view centred on it first: hit tests are of what is on screen).
void checkMainPorts(Ui& u, doc::DeviceId id, std::string_view whatV) {
  const std::string what(whatV);
  const uint32_t i = u.node(id);
  const doc::MainPorts mp = u.view().mainPorts(id);
  for (const bool input : {true, false}) {
    if ((input ? mp.in : mp.out).empty()) continue;
    const std::string side = what + (input ? " in" : " out");
    // A closed block: its own main port. An opened group (a capsule, no block): its In terminal's output, its Out
    // terminal's input (where cables reach its inside).
    uint32_t at = i;
    int32_t k = -1;
    bool pinInput = input;
    const Node& n = u.pp().nodes[i];
    if (n.group && n.groupOpen) {
      for (uint32_t t = 0; t < u.pp().nodes.size(); ++t) {
        const Node& m = u.pp().nodes[t];
        if (m.kind != NodeKind::Terminal || m.device != id || (input ? m.outputs.empty() : m.inputs.empty())) continue;
        at = t;
        k = 0;
        pinInput = !input;
      }
    } else {
      k = input ? n.mainIn : (n.outputs.empty() ? -1 : 0);
    }
    REQUIRE_MESSAGE(k >= 0, side << ": no port");
    const uint32_t p = u.view().canvas().scenePin(at, static_cast<uint32_t>(k), pinInput);
    REQUIRE_MESSAGE(p != kNone, side << ": no scene pin");
    const circuit::ScenePin& pin = (*u.view().canvas().scene()).pins[p];
    CHECK_MESSAGE(pin.visible, side << ": invisible");
    CHECK_MESSAGE((pin.orbit || pin.stub > 0.0f || pin.socket != 0), side << ": nothing draws it");  // (BR.patch-io: a frame socket)
    if (pin.orbit) CHECK_MESSAGE((pinInput ? u.pp().nodes[at].orbitIn.on : u.pp().nodes[at].orbitOut.on), side);
    const graph::Point2 w = u.view().canvas().portWorld(at, static_cast<uint32_t>(k), pinInput);
    {
      CircuitCanvas::View v = u.view().canvas().view();
      const ui::IRect r = u.view().canvas().rect();
      const float s = u.view().canvas().deviceScale();
      v.x = w.x - static_cast<float>(r.w) * 0.5f / s;
      v.y = w.y - static_cast<float>(r.h) * 0.5f / s;
      u.view().canvas().setView(v);
    }
    const Vec2 dv = u.dev(w);
    const circuit::CanvasHit h = u.view().canvas().hitTest(dv);
    CHECK_MESSAGE((h.kind == circuit::CanvasHit::Kind::Pin && h.index == p),
                  side << ": not hit (kind " << static_cast<int>(h.kind) << " index " << h.index << ", pin " << p << ")");
    const ProjectCanvas::PinHit ph = u.view().canvas().pinAt(dv);
    // BR.patch-io: an opened group's main Out is a socket on its frame — the Out terminal's input inside, the capsule's
    // own output outside, at one point: a press (no cable being drawn) is the output's (it draws from the group).
    const bool outSocket = n.group && n.groupOpen && !input;
    const uint32_t wantNode = outSocket ? i : at;
    const bool wantInput = outSocket ? false : pinInput;
    CHECK_MESSAGE((ph.node == wantNode && ph.port == (outSocket ? 0u : static_cast<uint32_t>(k)) && ph.input == wantInput),
                  side << ": not pressable (got node " << ph.node << " port " << ph.port << " input " << ph.input << ", want " << wantNode << " " << k << ")");
    // A real press there (window → canvas): an output starts a cable, an orbiting input slides; Esc cancels.
    if (!wantInput || pin.orbit) {
      u.d.move(dv);
      u.d.down(dv);
      CHECK_MESSAGE(u.view().canvas().drag() == (wantInput ? ProjectCanvas::Drag::Port : ProjectCanvas::Drag::Wire),
                    side << ": a press there is not the port's (drag " << static_cast<int>(u.view().canvas().drag()) << ")");
      u.d.press("Escape");
      u.d.up(dv);
    }
  }
}

// A real cable drag (window → canvas): pressed on `from`, out along `dir` (off its block's edge), onto `to`, released.
void dragCable(Ui& u, Vec2 from, Vec2 dir, Vec2 to) {
  u.d.move(from);
  u.d.down(from);
  for (int k = 1; k <= 4; ++k) u.d.move({from.x + dir.x * 12.0f * static_cast<float>(k), from.y + dir.y * 12.0f * static_cast<float>(k)});
  CHECK(u.view().canvas().drag() == ProjectCanvas::Drag::Wire);
  for (int k = 1; k <= 8; ++k) {
    const float t = static_cast<float>(k) / 8.0f;
    const Vec2 a{from.x + dir.x * 48.0f, from.y + dir.y * 48.0f};
    u.d.move({a.x + (to.x - a.x) * t, a.y + (to.y - a.y) * t});
  }
  u.d.up(to);
  u.d.step();
  u.view().sync();
}

}  // namespace

TEST_CASE("node menu (TX.ports-always): an Envelope placed in an opened group with Tab shows its ports; cables out of "
          "and into it — real dispatch") {
  Ui u;
  // As the user did: the pointer over the instrument group's capsule, Tab, "enve", Enter.
  const graph::Point2 at = insideCapsule(u);
  const size_t h0 = u.history();
  u.d.move(u.dev(at));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.type("enve");
  REQUIRE(u.menu() != nullptr);
  REQUIRE(u.menu()->highlightedEntry() != nullptr);
  CHECK(u.menu()->highlightedEntry()->key == "module:envelope");
  u.d.press("Return");
  u.d.step();
  u.view().sync();
  REQUIRE(u.history() == h0 + 1);
  // The new module: the newest group directly inside the opened instrument group, as in the report.
  doc::DeviceId env;
  for (const doc::DevicePtr& d : u.track(u.keys).devices)
    if (doc::isGroupDevice(*d) && d->group == u.synth && d->id.value > env.value) env = d->id;
  REQUIRE(u.device(env) != nullptr);
  CHECK(u.device(env)->name == "Envelope");
  {
    const Node& n = u.pp().nodes[u.node(env)];
    CHECK(n.capsule == u.node(u.synth));
    CHECK(n.groupPanel);  // closed: its panel
    CHECK(n.orbitIn.on);
    CHECK(n.orbitOut.on);
  }
  checkMainPorts(u, env, "Envelope");
  u.fit();
  // Hovering its output port rings it (the canvas's hover is that pin).
  const uint32_t ei = u.node(env);
  const uint32_t outPin = u.view().canvas().scenePin(ei, 0, false);
  u.d.move(u.dev(u.view().canvas().portWorld(ei, 0, false)));
  u.d.step();
  CHECK(u.view().canvas().hovered().kind == circuit::CanvasHit::Kind::Pin);
  CHECK(u.view().canvas().hovered().index == outPin);

  // A target with a free main input: a VCA module placed at the top level.
  u.d.move(u.dev(u.emptyWorld()));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.pick("vca", "VCA");
  const doc::DeviceId vca = u.newest();
  REQUIRE(vca != env);
  checkMainPorts(u, vca, "VCA");
  // The view round the three blocks the cables join (bug-spawn-resize: placed at the pointer at their size on screen,
  // the Envelope may reach left of the band's start, which fit() does not show).
  {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (const doc::DeviceId id : {env, vca, u.lfo}) {
      const Node& n = u.pp().nodes[u.node(id)];
      x0 = std::min(x0, n.x), y0 = std::min(y0, n.y), x1 = std::max(x1, n.x + n.w), y1 = std::max(y1, n.y + n.h);
    }
    const ui::IRect r = u.view().canvas().rect();
    CircuitCanvas::View v;
    v.zoom = std::min({1.0, static_cast<double>(r.w) / (x1 - x0 + 160.0f), static_cast<double>(r.h) / (y1 - y0 + 160.0f)});
    v.x = x0 - 80.0f;
    v.y = y0 - 80.0f;
    u.view().canvas().setView(v);
    u.d.tree().layoutNow();
    u.d.step();
  }
  const std::string envIn = u.view().mainPorts(env).in, envOut = u.view().mainPorts(env).out;
  const std::string vcaIn = u.view().mainPorts(vca).in, lfoOut = u.view().mainPorts(u.lfo).out;

  // The Envelope's output → the VCA's input: one wire, one undo step.
  auto portDev = [&](doc::DeviceId d, bool input) {
    const uint32_t i = u.node(d);
    const Node& n = u.pp().nodes[i];
    const Vec2 p = u.dev(u.view().canvas().portWorld(i, input ? static_cast<uint32_t>(n.mainIn) : 0u, input));
    REQUIRE(u.view().canvas().rect().contains(p));
    return p;
  };
  auto outward = [&](doc::DeviceId d, Vec2 p) {  // off the block's outline, from its centre through the port
    const Node& n = u.pp().nodes[u.node(d)];
    const Vec2 c = u.dev(n.outline.centre());
    const float len = std::max(1e-3f, std::hypot(p.x - c.x, p.y - c.y));
    return Vec2{(p.x - c.x) / len, (p.y - c.y) / len};
  };
  size_t h1 = u.history();
  {
    const Vec2 from = portDev(env, false);
    dragCable(u, from, outward(env, from), portDev(vca, true));
  }
  CHECK(u.history() == h1 + 1);
  CHECK(u.wired(env, envOut, vca, vcaIn));
  // Another block's output (the free LFO module's) → the Envelope's input: one wire, one undo step.
  h1 = u.history();
  {
    const Vec2 from = portDev(u.lfo, false);
    dragCable(u, from, outward(u.lfo, from), portDev(env, true));
  }
  CHECK(u.history() == h1 + 1);
  CHECK(u.wired(u.lfo, lfoOut, env, envIn));
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  // Both undo, one step each.
  REQUIRE(u.ctx.undo());
  CHECK_FALSE(u.wired(u.lfo, lfoOut, env, envIn));
  CHECK(u.wired(env, envOut, vca, vcaIn));
  REQUIRE(u.ctx.undo());
  CHECK_FALSE(u.wired(env, envOut, vca, vcaIn));
}

TEST_CASE("node menu (TX.ports-always): every catalog entry placed unwired — top level and in an opened group — shows its "
          "main ports, hit where drawn") {
  Ui u;
  const std::shared_ptr<const NodeCatalog> cat = nodeCatalog(NodeCatalog::Scope::Project, u.ctx);
  REQUIRE(cat != nullptr);
  REQUIRE(cat->entries.size() > 20);
  // (Found again for each placement: a spawn pushes the blocks it lands on apart, view state that its undo keeps.)
  size_t placed = 0, refused = 0;
  for (const NodeEntry& e : cat->entries) {
    for (const bool inside : {false, true}) {
      u.fit();
      const graph::Point2 at = inside ? insideCapsule(u) : u.emptyWorld();
      const doc::Snapshot before = u.ctx.doc();
      const doc::DeviceId d = u.view().spawnNode(ProjectPatchView::choiceOf(e), at);
      if (!d.valid()) {  // only an instrument may be refused (inside the instrument group), AR.1: or a note device
        // (it sits on a track's notes link, never in a group: checks.cpp)
        CHECK_MESSAGE((e.instrument || (inside && e.notesIn)), e.key << " refused: " << u.ctx.status());
        MESSAGE(e.key << std::string(inside ? " refused in the group: " : " refused: ") << u.ctx.status());
        ++refused;
        continue;
      }
      u.view().sync();
      ++placed;
      const doc::Device* dv = u.device(d);
      REQUIRE(dv != nullptr);
      CHECK_MESSAGE((dv->group == u.synth) == inside, e.key << std::string(inside ? " not placed in the group, but in " : " placed in group ") << dv->group.value);
      // A module closes to its panel once placed (the first time the view sees it).
      if (doc::isGroupDevice(*dv) && dv->hasPanel()) CHECK_FALSE_MESSAGE(u.view().groupOpen(d), e.key);
      checkMainPorts(u, d, e.key);
      REQUIRE(u.ctx.undo());
      REQUIRE(u.ctx.doc() == before);
    }
  }
  for (const NodeEntry& e : cat->entries)  // BR22.H: a bit mask of 65535 read "6.554e+04"
    for (const auto& p : e.params) CHECK_MESSAGE(p.value.find("e+") == std::string::npos, e.name << " " << p.name << " " << p.value);
  MESSAGE(placed << " placed, " << refused << " refused, of " << cat->entries.size() << " entries");
  CHECK(placed + refused == 2 * cat->entries.size());  // (an instrument may be refused inside another instrument)
  CHECK(placed > refused);
}

namespace {

// The opened instrument group's capsule framed in the canvas (zoom ≤ 1, a margin round it).
void frameCapsule(Ui& u) {
  u.view().sync();
  const Node& cap = u.pp().nodes[u.node(u.synth)];
  const ui::IRect r = u.view().canvas().rect();
  CircuitCanvas::View v;
  v.zoom = std::min({1.0, static_cast<double>(r.w) / (cap.w + 160.0f), static_cast<double>(r.h) / (cap.h + 160.0f)});
  v.x = cap.x - 80.0f;
  v.y = cap.y - 80.0f;
  u.view().canvas().setView(v);
  u.d.tree().layoutNow();
  u.d.step();
}

// Tab at a clear point inside the instrument group's capsule, `query`, Enter: the module placed there (real dispatch).
doc::DeviceId tabInside(Ui& u, std::string_view query, std::string_view key) {
  frameCapsule(u);
  u.d.move(u.dev(insideCapsule(u)));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.type(query);
  REQUIRE(u.menu() != nullptr);
  REQUIRE(u.menu()->highlightedEntry() != nullptr);
  CHECK(u.menu()->highlightedEntry()->key == key);
  u.d.press("Return");
  u.d.step();
  u.view().sync();
  // The newest block directly inside the instrument group (a module's own blocks are inside it).
  doc::DeviceId d;
  for (const doc::DevicePtr& x : doc::findTrackPtr(*u.ctx.doc(), u.keys)->devices)
    if (x->group == u.synth && x->id.value > d.value) d = x->id;
  REQUIRE(u.device(d) != nullptr);
  return d;
}

// Each block's place inside the instrument group (its members at any depth), world.
std::vector<std::pair<uint32_t, graph::Point2>> placesInGroup(const Ui& u) {
  std::vector<std::pair<uint32_t, graph::Point2>> out;
  const doc::Track& t = *doc::findTrackPtr(*u.ctx.doc(), u.keys);
  for (const doc::DevicePtr& d : t.devices)
    if (d->group == u.synth) {
      const Node& n = u.pp().nodes[u.node(d->id)];
      out.push_back({d->id.value, {n.x, n.y}});
    }
  return out;
}

void checkPlaces(const Ui& u, const std::vector<std::pair<uint32_t, graph::Point2>>& was, const std::string& when) {
  for (const auto& [id, p] : was) {
    const uint32_t n = u.node(doc::DeviceId{id});
    CHECK_MESSAGE(std::fabs(u.pp().nodes[n].x - p.x) < 0.01f, when << ": block " << id << " x " << u.pp().nodes[n].x << " was " << p.x);
    CHECK_MESSAGE(std::fabs(u.pp().nodes[n].y - p.y) < 0.01f, when << ": block " << id << " y " << u.pp().nodes[n].y << " was " << p.y);
  }
}

}  // namespace

TEST_CASE("BR.B: a cable dropped on empty space inside an opened instrument group opens the node menu there (as on the "
          "canvas); the pick lands in the group, wired from the cable, one undo step — real dispatch") {
  Ui u;
  const doc::DeviceId env = tabInside(u, "enve", "module:envelope");
  const std::string envOut = u.view().mainPorts(env).out;
  frameCapsule(u);
  const uint32_t ei = u.node(env);
  const Vec2 from = u.dev(u.view().canvas().portWorld(ei, 0, false));
  REQUIRE(u.view().canvas().rect().contains(from));
  const Vec2 to = u.dev(insideCapsule(u));
  const size_t h0 = u.history();
  // Pressed on the Envelope's output, out to the right, released on the capsule's empty inside.
  u.d.move(from);
  u.d.down(from);
  for (int k = 1; k <= 4; ++k) u.d.move({from.x + 12.0f * static_cast<float>(k), from.y});
  REQUIRE(u.view().canvas().drag() == ProjectCanvas::Drag::Wire);
  for (int k = 1; k <= 8; ++k) {
    const float t = static_cast<float>(k) / 8.0f;
    u.d.move({from.x + 48.0f + (to.x - from.x - 48.0f) * t, from.y + (to.y - from.y) * t});
  }
  u.d.up(to);
  u.d.step();
  NodeMenu* m = u.menu();
  REQUIRE_MESSAGE(m != nullptr, "status: " << u.ctx.status());
  CHECK(u.history() == h0);  // nothing yet
  u.pick("vca", "VCA");
  u.d.step();
  u.view().sync();
  CHECK(u.menu() == nullptr);
  CHECK(u.history() == h0 + 1);
  doc::DeviceId vca;  // into the group the cable was dropped in: the newest block directly inside it
  for (const doc::DevicePtr& x : doc::findTrackPtr(*u.ctx.doc(), u.keys)->devices)
    if (x->group == u.synth && x->id.value > vca.value) vca = x->id;
  REQUIRE(vca != env);
  REQUIRE(u.device(vca) != nullptr);
  CHECK(u.device(vca)->name == "VCA");
  CHECK(u.wired(env, envOut, vca, u.view().mainPorts(vca).in));
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  // Esc on a second drop: the menu closes, nothing placed.
  const Vec2 from2 = u.dev(u.view().canvas().portWorld(u.node(env), 0, false));
  const Vec2 to2 = u.dev(insideCapsule(u));
  dragCable(u, from2, {1.0f, 0.0f}, to2);
  REQUIRE(u.menu() != nullptr);
  u.d.press("Escape");
  u.d.step();
  CHECK(u.menu() == nullptr);
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.undo());
  CHECK(u.device(vca) == nullptr);
}

TEST_CASE("BR.B / CB.2: `z5` typed into the menu of a cable dropped inside an opened group: the Math module is in that "
          "group with its equation, wired from the cable, one undo step — real dispatch") {
  Ui u;
  const doc::DeviceId env = tabInside(u, "enve", "module:envelope");
  const std::string envOut = u.view().mainPorts(env).out;
  frameCapsule(u);
  const Vec2 from = u.dev(u.view().canvas().portWorld(u.node(env), 0, false));
  REQUIRE(u.view().canvas().rect().contains(from));
  const doc::Snapshot start = u.ctx.doc();
  const size_t h0 = u.history();
  dragCable(u, from, {1.0f, 0.0f}, u.dev(insideCapsule(u)));
  REQUIRE_MESSAGE(u.menu() != nullptr, "status: " << u.ctx.status());
  u.d.type("z5");
  REQUIRE(u.menu()->typedOffer() != nullptr);
  CHECK(u.menu()->highlighted() == 0);
  CHECK(u.history() == h0);
  u.d.press("Return");
  u.d.step();
  u.view().sync();
  CHECK(u.menu() == nullptr);
  REQUIRE_MESSAGE(u.history() == h0 + 1, "status: " << u.ctx.status());
  // The newest block directly inside the group.
  doc::DeviceId math;
  for (const doc::DevicePtr& x : u.track(u.keys).devices)
    if (x->group == u.synth && x->id.value > math.value) math = x->id;
  REQUIRE(math != env);
  REQUIRE(u.device(math) != nullptr);
  CHECK(u.device(math)->kind == doc::DeviceKind::AudioEffect);
  CHECK(doc::mathCircuitEquation(*u.ctx.doc(), math).value_or("none") == "A[-5]");
  CHECK(u.wired(env, envOut, math, u.view().mainPorts(math).in));
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  REQUIRE(u.ctx.undo());
  CHECK(u.ctx.doc() == start);
}

TEST_CASE("BR.B: connecting blocks inside an opened instrument group moves none of them (the group is not laid out "
          "anew); closed and opened again, and after an undo, they are where they were — real dispatch") {
  Ui u;
  const doc::DeviceId env = tabInside(u, "enve", "module:envelope");
  const doc::DeviceId vca = tabInside(u, "vca", "module:vca");
  frameCapsule(u);
  const std::string envOut = u.view().mainPorts(env).out, vcaIn = u.view().mainPorts(vca).in;
  const auto was = placesInGroup(u);
  REQUIRE(was.size() >= 3);  // the instrument's own blocks and the two placed
  // The Envelope's output onto the VCA's input: a wire among the group's blocks (the layouter's input changes).
  const uint32_t ei = u.node(env), vi = u.node(vca);
  const Vec2 from = u.dev(u.view().canvas().portWorld(ei, 0, false));
  const Vec2 to = u.dev(u.view().canvas().portWorld(vi, static_cast<uint32_t>(u.pp().nodes[vi].mainIn), true));
  const size_t h0 = u.history();
  dragCable(u, from, {1.0f, 0.0f}, to);
  REQUIRE(u.history() == h0 + 1);
  REQUIRE(u.wired(env, envOut, vca, vcaIn));
  checkPlaces(u, was, "connected");
  // Closed and opened again (its layout made afresh, with the nudges the view kept): the same places.
  u.view().setGroupOpen(u.synth, false);
  u.d.step();
  u.view().setGroupOpen(u.synth, true);
  u.d.step();
  u.view().sync();
  checkPlaces(u, was, "reopened");
  REQUIRE(u.ctx.undo());
  u.d.step();
  u.view().sync();
  CHECK_FALSE(u.wired(env, envOut, vca, vcaIn));
  checkPlaces(u, was, "undone");
}

// ---- BR.H: group layout ----------------------------------------------------------------------------------------------

namespace {

// The opened instrument group's direct members (device ids).
std::vector<doc::DeviceId> membersOf(const Ui& u) {
  std::vector<doc::DeviceId> out;
  for (const doc::DevicePtr& d : doc::findTrackPtr(*u.ctx.doc(), u.keys)->devices)
    if (d->group == u.synth) out.push_back(d->id);
  return out;
}

// Each block's place in the instrument group: from its capsule's origin (the slot its band gives it; the overlap rule
// may push the whole group a little when its frame grows into a neighbour — every block in it with it).
std::vector<std::pair<uint32_t, graph::Point2>> placesInFrame(const Ui& u) {
  std::vector<std::pair<uint32_t, graph::Point2>> out;
  const Node& cap = u.pp().nodes[u.node(u.synth)];
  for (const doc::DevicePtr& d : doc::findTrackPtr(*u.ctx.doc(), u.keys)->devices)
    if (d->group == u.synth) {
      const Node& n = u.pp().nodes[u.node(d->id)];
      out.push_back({d->id.value, {n.x - cap.frameX0, n.y - cap.frameY0}});
    }
  return out;
}

void checkPlacesInFrame(const Ui& u, const std::vector<std::pair<uint32_t, graph::Point2>>& was, const std::string& when) {
  const auto now = placesInFrame(u);
  for (const auto& [id, p] : was)
    for (const auto& [id2, q] : now)
      if (id2 == id) {
        CHECK_MESSAGE(std::fabs(q.x - p.x) < 0.5f, when << ": block " << id << " x " << q.x << " was " << p.x);
        CHECK_MESSAGE(std::fabs(q.y - p.y) < 0.5f, when << ": block " << id << " y " << q.y << " was " << p.y);
      }
}

// The frame fits the group's blocks (their box and its margins) wherever their places put them.
void checkFrameFits(const Ui& u, const std::string& when) {
  const Node& cap = u.pp().nodes[u.node(u.synth)];
  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
  for (const uint32_t k : cap.members) {
    const Node& m = u.pp().nodes[k];
    x0 = std::min(x0, m.x), y0 = std::min(y0, m.y), x1 = std::max(x1, m.x + m.w), y1 = std::max(y1, m.y + m.h);
  }
  INFO(when << ": frame " << cap.x << "," << cap.y << " " << cap.w << "x" << cap.h << "; blocks " << x0 << "," << y0 << " - " << x1 << "," << y1);
  CHECK(std::fabs(cap.x - (x0 - cap.fitL)) < 0.5f);
  CHECK(std::fabs(cap.y - (y0 - cap.fitT)) < 0.5f);
  CHECK(std::fabs(cap.x + cap.w - (x1 + cap.fitR)) < 0.5f);
  CHECK(std::fabs(cap.y + cap.h - (y1 + cap.fitB)) < 0.5f);
  CHECK(cap.fitL < 200.0f);  // (margins: its terminals' room and pads, never a slot left empty)
  CHECK(cap.fitR < 200.0f);
  CHECK(cap.fitB < 200.0f);
}

}  // namespace

// BR.H (user 2026-11-20: "instruments seem to still resize like crazy sometimes when adding modules in, or connecting
// cables; it'll suddenly expand massively to 30x the size of the instrument group and throw the modules all over the
// place"). The Device view shows the same instrument group (a second, scoped patch view of it), as the user had it.
// Causes: (1) BR.B's drift (a re-layout's moves written back into the shared nudges) was applied by EVERY view laying
// the group out — the Device view's group panel added the same correction again, so each cable inside threw the blocks
// by the layouter's move; (2) a re-layout for any other reason (a block added or removed, a size changed) kept the old
// nudges as offsets from new slots; (3) the frame was the union of the layouter's slot and the nudged blocks, so it held
// the empty slot too and only grew. Now a block in a group has a PLACE there (view state) that no layouter run moves,
// and the frame fits the blocks: random adds and cables (real dispatch) never move a block that was there.
TEST_CASE("BR.H: blocks added to an opened instrument group and cables connected in it (its group panel shown in the "
          "Device view too) move none of the blocks there; the frame fits them — real dispatch sweep") {
  Ui u;
  u.ctx.setSelectedTrack(u.keys);
  u.ctx.setDetailVisible(true);
  u.ctx.setDetailMode(DetailMode::Device);
  u.d.tree().layoutNow();
  u.d.step();
  u.d.tree().setFocus(&u.view().canvas());
  uint32_t rng = 0x2545F491u;
  auto rnd = [&](uint32_t n) {
    rng ^= rng << 13, rng ^= rng >> 17, rng ^= rng << 5;
    return rng % n;
  };
  const std::pair<const char*, const char*> spawns[] = {{"enve", "module:envelope"}, {"vca", "module:vca"}, {"enve", "module:envelope"}, {"vca", "module:vca"}};
  int cables = 0;
  for (const auto& [query, key] : spawns) {
    frameCapsule(u);
    const auto before = placesInFrame(u);
    const graph::Point2 slot0{u.pp().nodes[u.node(u.synth)].frameX0, u.pp().nodes[u.node(u.synth)].frameY0};
    const doc::DeviceId added = tabInside(u, query, key);
    checkPlacesInFrame(u, before, std::string("added ") + key);
    {
      const Node& cap = u.pp().nodes[u.node(u.synth)];
      // (the group itself pushed a little at most; BR22.B: one grown to the left stops at the track's left edge, its
      // blocks go right)
      const float wall = bandWall(u.pp().bands[cap.band]);
      CHECK((std::fabs(cap.frameX0 - slot0.x) < 8.0f || (cap.frameX0 > slot0.x && std::fabs(cap.x - wall) < 1.0f)));
      CHECK(std::fabs(cap.frameY0 - slot0.y) < 8.0f);
    }
    checkFrameFits(u, std::string("added ") + key);
    // Cables among its blocks (an output onto another block's main input), and one out to a block outside it.
    for (int c = 0; c < 3; ++c) {
      frameCapsule(u);
      const std::vector<doc::DeviceId> ms = membersOf(u);
      REQUIRE(ms.size() >= 2);
      const doc::DeviceId a = c == 0 ? added : ms[rnd(static_cast<uint32_t>(ms.size()))];
      doc::DeviceId b = ms[rnd(static_cast<uint32_t>(ms.size()))];
      if (b == a) b = ms[static_cast<size_t>(std::find(ms.begin(), ms.end(), a) - ms.begin() + 1) % ms.size()];
      const bool outside = c == 2;
      const uint32_t an = u.node(a), bn = u.node(outside ? u.util : b);
      const Node& bnode = u.pp().nodes[bn];
      if (u.pp().nodes[an].outputs.empty() || bnode.inputs.empty()) continue;
      const uint32_t port = outside ? static_cast<uint32_t>(std::max(0, bnode.input("g"))) : static_cast<uint32_t>(std::max(0, bnode.mainIn));
      const Vec2 from = u.dev(u.view().canvas().portWorld(an, 0, false));
      const Vec2 to = u.dev(u.view().canvas().portWorld(bn, port, true));
      if (!u.view().canvas().rect().contains(from) || !u.view().canvas().rect().contains(to)) continue;
      if (const ProjectCanvas::PinHit ph = u.view().canvas().pinAt(from); !ph.valid() || ph.input) continue;  // (covered)
      const auto was = placesInFrame(u);
      const graph::Point2 slot1{u.pp().nodes[u.node(u.synth)].frameX0, u.pp().nodes[u.node(u.synth)].frameY0};
      const size_t h0 = u.history();
      // (dragCable, but a press that does not start a cable — a port that slides — is let go and skipped)
      u.d.move(from);
      u.d.down(from);
      for (int k = 1; k <= 4; ++k) u.d.move({from.x + 12.0f * static_cast<float>(k), from.y});
      if (u.view().canvas().drag() != ProjectCanvas::Drag::Wire) {
        u.d.press("Escape");
        u.d.up({from.x + 48.0f, from.y});
        u.d.step();
        continue;
      }
      for (int k = 1; k <= 8; ++k) {
        const float t = static_cast<float>(k) / 8.0f;
        u.d.move({from.x + 48.0f + (to.x - from.x - 48.0f) * t, from.y + (to.y - from.y) * t});
      }
      u.d.up(to);
      u.d.step();
      if (u.menu() != nullptr) u.d.press("Escape");  // (a drop the cable missed: nothing placed)
      u.d.step();
      u.view().sync();
      cables += u.history() > h0 ? 1 : 0;
      const std::string when = std::string("cable ") + std::to_string(c) + " after " + key;
      checkPlacesInFrame(u, was, when);
      checkFrameFits(u, when);
      const Node& cap = u.pp().nodes[u.node(u.synth)];
      CHECK((std::fabs(cap.frameX0 - slot1.x) < 8.0f || (cap.frameX0 > slot1.x && std::fabs(cap.x - bandWall(u.pp().bands[cap.band])) < 1.0f)));
      CHECK(std::fabs(cap.frameY0 - slot1.y) < 8.0f);
      CHECK(cap.w < 4000.0f);
      CHECK(cap.h < 4000.0f);
    }
  }
  MESSAGE(cables << " cables connected");
  CHECK(cables >= 6);
  // Closed and opened again: the same places in it.
  const auto was = placesInFrame(u);
  u.view().setGroupOpen(u.synth, false);
  u.d.step();
  u.view().setGroupOpen(u.synth, true);
  u.d.step();
  u.view().sync();
  checkPlacesInFrame(u, was, "reopened");
}

// BR.H (bug_reports/2026-11-20_06-28-24: "resizing groups changes the position of the modules in it dramatically while
// adjusting the size; relative position of the modules to the actual group containing it should be constant so they
// all grow and shrink together as one unit"): its blocks' nudges did not scale with the group (only the layouter's
// slots did), and the frame held its slot as well. Now every block's place is in the group's own units: through the
// whole S-drag each block's offset from the frame's top-left and its size are the factor times their own, and the
// frame's top-left stays — real dispatch, S held, every step checked.
TEST_CASE("BR.H: S-drag on an opened instrument group scales its frame and every block in it as one unit (a block moved "
          "away from the layouter's place too), at every step of the drag; Esc restores — real dispatch") {
  Ui u;
  const doc::DeviceId env = tabInside(u, "enve", "module:envelope");
  frameCapsule(u);
  // The Envelope dragged well away (down-right) inside the group: a place the layouter never gave.
  {
    const Node& e = u.pp().nodes[u.node(env)];
    const Vec2 a = u.dev({e.x + 6.0f, e.y + 6.0f});
    u.d.move(a);
    u.d.down(a);
    for (int k = 1; k <= 6; ++k) u.d.move({a.x + 30.0f * static_cast<float>(k), a.y + 22.0f * static_cast<float>(k)});
    u.d.up({a.x + 180.0f, a.y + 132.0f});
    u.d.step();
    u.view().sync();
  }
  frameCapsule(u);
  const std::vector<doc::DeviceId> ms = membersOf(u);
  REQUIRE(ms.size() >= 3);
  struct Rel {
    float x, y, w, h;
  };
  auto rels = [&] {
    const Node& cap = u.pp().nodes[u.node(u.synth)];
    std::vector<Rel> out;
    for (const doc::DeviceId d : ms) {
      const Node& m = u.pp().nodes[u.node(d)];
      out.push_back({m.x - cap.x, m.y - cap.y, m.w, m.h});
    }
    return out;
  };
  const std::vector<Rel> r0 = rels();
  const Node cap0 = u.pp().nodes[u.node(u.synth)];
  ProjectCanvas& cv = u.view().canvas();
  // A point on the frame (inside it, on none of its blocks, pins or cables).
  Vec2 p{};
  bool found = false;
  for (float y = cap0.y + 4.0f; y < cap0.y + cap0.h && !found; y += 3.0f)
    for (float x = cap0.x + 4.0f; x < cap0.x + cap0.w && !found; x += 3.0f)
      if (const Vec2 q = u.dev({x, y}); cv.nodeAt(q) == u.node(u.synth) && !cv.pinAt(q).valid() && cv.edgeAt(q) == kNone) p = q, found = true;
  REQUIRE(found);
  const size_t h0 = u.history();
  u.d.keyDown('s');
  u.d.move(p);
  u.d.down(p);
  REQUIRE(cv.drag() == ProjectCanvas::Drag::Resize);
  const float z = cv.deviceScale();
  // Up-left (smaller), then down-right (larger than at the press): every block by the factor of that step.
  const Vec2 path[] = {{-0.1f, -0.1f}, {-0.2f, -0.2f}, {-0.3f, -0.3f}, {-0.15f, -0.15f}, {0.1f, 0.1f}, {0.3f, 0.3f}};
  for (const Vec2& t : path) {
    u.d.move({p.x + t.x * cap0.w * z, p.y + t.y * cap0.h * z});
    const float k = u.view().blockScale(u.synth);
    const Node& cap = u.pp().nodes[u.node(u.synth)];
    INFO("step " << t.x << ": factor " << k);
    CHECK(std::fabs(cap.x - cap0.x) <= 0.5f);  // the frame's top-left stays (whole units)
    CHECK(std::fabs(cap.y - cap0.y) <= 0.5f);
    const std::vector<Rel> r = rels();
    for (size_t i = 0; i < r.size(); ++i) {
      INFO("block " << ms[i].value);
      CHECK(r[i].w == doctest::Approx(r0[i].w * k).epsilon(0.01));
      CHECK(r[i].h == doctest::Approx(r0[i].h * k).epsilon(0.01));
      // Its offset from the frame's top-left: the margins' pad and title strip stay, the rest scales.
      CHECK(std::fabs((r[i].x - cap.fitL) - (r0[i].x - cap0.fitL) * k) < 1.0f);
      CHECK(std::fabs((r[i].y - cap.fitT) - (r0[i].y - cap0.fitT) * k) < 1.0f);
    }
  }
  CHECK(u.view().blockScale(u.synth) > 1.0f);
  // Esc: the factor and every place as at the press.
  u.d.press("Escape");
  u.d.up(p);
  u.d.keyUp('s');
  u.d.step();
  CHECK(u.view().blockScale(u.synth) == 1.0f);
  const std::vector<Rel> r1 = rels();
  for (size_t i = 0; i < r1.size(); ++i) {
    CHECK(std::fabs(r1[i].x - r0[i].x) < 0.5f);
    CHECK(std::fabs(r1[i].y - r0[i].y) < 0.5f);
  }
  CHECK(std::fabs(u.pp().nodes[u.node(u.synth)].x - cap0.x) <= 0.5f);
  CHECK(u.history() == h0);  // (view state: no undo step, as TX.group-resize decided)
}

// BR.H (user 2026-11-20: "highlighting a few modules and trying to put them into the instrument group should shrink them
// down and try to fit them in, so one can turn effects or small groups of effects into a polyphonic thing"): a selection
// of blocks dragged into an opened instrument group joins it — one undo step — its arrangement and the wire between them
// kept, shrunk by one factor to fit the group's inner area; a cable from outside into one of them crosses the frame;
// undo puts them back — real dispatch.
TEST_CASE("BR.H: a selection dragged into an opened instrument group joins it shrunk to fit, its arrangement and wires "
          "kept, one undo step — real dispatch") {
  Ui u;
  // The two blocks after the group on the Keys path, large (3x) and far apart: they cannot fit as they are.
  REQUIRE(u.view().setBlockScale(u.util, 3.0f));
  REQUIRE(u.view().setBlockScale(u.sat, 3.0f));
  u.view().nudge(u.sat.value, 900.0f, 0.0f);
  u.view().sync();
  const doc::Snapshot before = u.ctx.doc();
  const Node u0 = u.pp().nodes[u.node(u.util)], s0 = u.pp().nodes[u.node(u.sat)];
  const Node cap0 = u.pp().nodes[u.node(u.synth)];
  // Framed: the group and both blocks.
  {
    const ui::IRect r = u.view().canvas().rect();
    const float x0 = cap0.x - 40.0f, x1 = s0.x + s0.w + 40.0f;
    const float y0 = std::min({cap0.y, u0.y, s0.y}) - 40.0f, y1 = std::max({cap0.y + cap0.h, u0.y + u0.h, s0.y + s0.h}) + 40.0f;
    CircuitCanvas::View v;
    v.zoom = std::min(static_cast<double>(r.w) / (x1 - x0), static_cast<double>(r.h) / (y1 - y0));
    v.x = x0;
    v.y = y0;
    u.view().canvas().setView(v);
    u.d.tree().layoutNow();
    u.d.step();
  }
  // Both selected (a click, a Ctrl+click on their bodies), then the gain block dragged into the group's frame.
  auto body = [&](doc::DeviceId d) {
    const Node& n = u.pp().nodes[u.node(d)];
    for (float fy = 0.5f; fy > 0.05f; fy -= 0.1f)
      for (float fx = 0.5f; fx > 0.05f; fx -= 0.1f)
        if (const Vec2 q = u.dev({n.x + n.w * fx, n.y + n.h * fy}); u.view().canvas().nodeAt(q) == u.node(d) && !u.view().canvas().pinAt(q).valid())
          return q;
    FAIL("no body point");
    return Vec2{};
  };
  const Vec2 a = body(u.util), b = body(u.sat);
  u.d.click(a);
  u.d.click(b, ui::mod::kCtrl);
  u.d.step();
  REQUIRE(u.view().selectedDevices().size() == 2);
  const Vec2 to = u.dev(insideCapsule(u));
  const size_t h0 = u.history();
  u.d.move(a);
  u.d.down(a);
  for (int k = 1; k <= 8; ++k) {
    const float t = static_cast<float>(k) / 8.0f;
    u.d.move({a.x + (to.x - a.x) * t, a.y + (to.y - a.y) * t});
  }
  u.d.up(to);
  u.d.step();
  u.view().sync();
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.device(u.util)->group == u.synth);
  REQUIRE(u.device(u.sat)->group == u.synth);
  // Shrunk by one factor (below 1: they did not fit), their arrangement kept.
  const Node &u1 = u.pp().nodes[u.node(u.util)], &s1 = u.pp().nodes[u.node(u.sat)];
  const float f = u1.w / u0.w;
  MESSAGE("fitted at " << f);
  CHECK(f < 0.999f);
  CHECK(f >= ProjectPatchView::kFitMinScale - 0.01f);
  CHECK(s1.w / s0.w == doctest::Approx(f).epsilon(0.01));
  CHECK(std::fabs((s1.x - u1.x) - (s0.x - u0.x) * f) < 2.0f);
  CHECK(std::fabs((s1.y - u1.y) - (s0.y - u0.y) * f) < 2.0f);
  // Inside the frame (it fits them).
  const Node& cap = u.pp().nodes[u.node(u.synth)];
  for (const Node* n : {&u1, &s1}) {
    CHECK(n->x >= cap.x);
    CHECK(n->y >= cap.y + metrics::kCapsuleTitle);
    CHECK(n->x + n->w <= cap.x + cap.w);
    CHECK(n->y + n->h <= cap.y + cap.h);
  }
  // The wire between them kept; the LFO's (outside) into the gain block's g now crosses the frame.
  CHECK(u.wired(u.lfo, "y", u.util, "g"));
  bool between = false;
  for (const doc::Wire& w : u.wires()) between = between || (w.from == u.util && w.to == u.sat);
  CHECK(between);
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  // One undo step back.
  REQUIRE(u.ctx.undo());
  CHECK(u.ctx.doc() == before);
}

// BR.Z (bug 2026-12-07_16-53-42 "deleting cables in this view causes the topology to go crazy and modules fly around
// everywhere"): a cable deleted through real dispatch (clicked, Delete) — a main-path link that takes every block after
// it off the path, the notes' cable, the cable into the mixer, a modulation cable — moves no block, group member, mixer
// or other band's block; nor does its undo or redo. (Before: only a band that lost or regained a BLOCK was held; a band
// whose blocks went off / onto the path laid out afresh — in the ticket's project 5 to 9 blocks jumped up to 830 units.)
TEST_CASE("node menu: deleting a cable moves no block — off the path or back on it, the blocks and mixers stay (undo, redo)") {
  DissolveShape s;
  Ui& u = s.u;
  auto mixers = [&] {
    std::vector<std::pair<uint32_t, graph::Point2>> out;
    for (const Band& b : u.pp().bands)
      if (b.mixer != kNone) out.push_back({b.track.value, {u.pp().nodes[b.mixer].x, u.pp().nodes[b.mixer].y}});
    return out;
  };
  const auto mixers0 = mixers();
  auto same = [&](const std::string& when) {
    u.view().sync();
    s.same(when.c_str());
    const auto now = mixers();
    REQUIRE(now.size() == mixers0.size());
    for (size_t i = 0; i < now.size(); ++i) {
      CHECK_MESSAGE(std::fabs(now[i].second.x - mixers0[i].second.x) < 0.5f, when << ": mixer of track " << now[i].first << " x " << mixers0[i].second.x << " -> " << now[i].second.x);
      CHECK_MESSAGE(std::fabs(now[i].second.y - mixers0[i].second.y) < 0.5f, when << ": mixer of track " << now[i].first << " y " << mixers0[i].second.y << " -> " << now[i].second.y);
    }
  };
  // Every cable of the Keys band between top-level ends (the notes' cable, the path's links, the one into the mixer,
  // the LFO's modulation cable).
  std::vector<doc::WireId> cables;
  for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc())) {
    auto top = [&](doc::DeviceId d) {
      const doc::DeviceLoc l = doc::findDevice(*u.ctx.doc(), d);
      return !d.valid() || (l.device != nullptr && !l.device->group.valid() && l.track->id == u.keys);
    };
    const bool mine = (w.fromNoteSource() && w.noteSource == u.keys) || (w.toMixer() && w.mixer == u.keys) ||
                      (w.from.valid() && doc::findDevice(*u.ctx.doc(), w.from).track->id == u.keys);
    if (mine && top(w.from) && top(w.to)) cables.push_back(w.id);
  }
  REQUIRE(cables.size() >= 6);
  size_t offPath = 0, clicked = 0;
  for (const doc::WireId w : cables) {
    const doc::Wire x = *doc::findWire(*u.ctx.doc(), w);
    const std::string what = "cable " + std::to_string(w.value) + " (" + std::to_string(x.from.value) + " -> " + std::to_string(x.to.value) + ")";
    const size_t h0 = u.history();
    const size_t path0 = u.path(u.keys).size();
    u.view().sync();
    u.d.step();
    // Clicked and Delete where the canvas's own hit test finds the cable; a cable with no free point in the view (under
    // a block, off screen) through the view's deleteCable (what its cut and its menu run).
    const uint32_t edge = u.cableOf(w);
    std::optional<Vec2> at;
    {
      const Edge& e = u.pp().edges[edge];
      const ui::IRect cr = u.view().canvas().rect();
      // (not by its ends: a press near a cable's plug takes the plug to re-wire it, a click there selects nothing —
      // WT.6's taller Wavetable panel shortened one such cable)
      const Vec2 e0 = u.dev(e.points.front()), e1 = u.dev(e.points.back());
      auto isFree = [&](Vec2 m) {
        return std::hypot(m.x - e0.x, m.y - e0.y) > 30.0f && std::hypot(m.x - e1.x, m.y - e1.y) > 30.0f &&
               m.x > static_cast<float>(cr.x + 4) && m.y > static_cast<float>(cr.y + 4) && m.x < static_cast<float>(cr.x + cr.w - 4) &&
               m.y < static_cast<float>(cr.y + cr.h - 4) && u.view().canvas().edgeAt(m) == edge && u.clear(m);
      };
      for (size_t i = 0; i + 1 < e.points.size() && !at; ++i)
        for (int k = 1; k < 8 && !at; ++k) {
          const float t = static_cast<float>(k) / 8.0f;
          const Vec2 m = u.dev({e.points[i].x + (e.points[i + 1].x - e.points[i].x) * t, e.points[i].y + (e.points[i + 1].y - e.points[i].y) * t});
          if (isFree(m)) at = m;
        }
      if (!at && e.points.size() >= 2) {  // (a curved cable: a grid over its box)
        float x0 = e.points.front().x, x1 = x0, y0 = e.points.front().y, y1 = y0;
        for (const graph::Point2& q : e.points) x0 = std::min(x0, q.x), x1 = std::max(x1, q.x), y0 = std::min(y0, q.y), y1 = std::max(y1, q.y);
        for (float gy = y0 - 40.0f; gy <= y1 + 40.0f && !at; gy += 3.0f)
          for (float gx = x0; gx <= x1 && !at; gx += 3.0f) {
            const Vec2 m = u.dev({gx, gy});
            if (isFree(m)) at = m;
          }
      }
    }
    if (at) {
      ++clicked;
      u.d.move(*at);
      u.d.click(*at);
      u.d.tree().setFocus(&u.view().canvas());
      u.d.press("Delete");
    } else {
      REQUIRE(u.view().deleteCable(edge));
    }
    u.d.step();
    REQUIRE_MESSAGE(doc::findWire(*u.ctx.doc(), w) == nullptr, what);
    CHECK(u.history() == h0 + 1);
    if (u.path(u.keys).size() < path0) ++offPath;
    same(what + " deleted");
    REQUIRE(u.ctx.undo());
    REQUIRE(doc::findWire(*u.ctx.doc(), w) != nullptr);
    same(what + " undone");
    REQUIRE(u.ctx.redo());
    same(what + " redone");
    REQUIRE(u.ctx.undo());
    same(what + " back");
  }
  CHECK(offPath >= 3);  // (deletes that took blocks off the path were among them)
  CHECK(clicked >= 3);  // (and real clicks + Delete)
}

TEST_CASE("node menu (BR17.K): Tab places a Send / Return node on the first return track; its block menu's Bus moves it "
          "to another return — one undo step") {
  Ui u;
  doc::DocumentStore& st = u.ctx.store();
  auto ret = [&](const char* name) {
    const doc::ops::EditResult e = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Return, {}, name);
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    return e->tracks.at(0);
  };
  const doc::TrackId echo = ret("Echo");
  const doc::TrackId hall = ret("Hall");
  u.fit();
  for (const bool send : {true, false}) {
    CAPTURE(send);
    u.d.move(u.dev(u.emptyWorld()));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.d.step();
    u.pick(send ? "Send" : "Return", send ? "Send" : "Return");
    const doc::DeviceId d = u.newest();
    const doc::Device* dv = u.device(d);
    REQUIRE(dv != nullptr);
    CHECK(dv->patch == (send ? doc::kBusSendDevice : doc::kBusReturnDevice));
    CHECK(doc::busOf(*dv) == echo);
    CHECK(dv->name == std::string(send ? "Send Echo" : "Return Echo"));
    u.fit();
    // Right-click the node: Bus lists both returns, Echo checked; Hall moves it (setting + name, one step).
    u.d.click(u.centre(d), mod::kNone, PointerButton::Right);
    u.d.step();
    ui::Menu* m = nullptr;
    for (size_t i = u.shell->overlay().childCount(); i-- > 0 && m == nullptr;)
      m = dynamic_cast<ui::Menu*>(&u.shell->overlay().child(i));
    REQUIRE(m != nullptr);
    int32_t bus = -1;
    for (int32_t i = 0; i < static_cast<int32_t>(m->items().size()); ++i)
      if (m->items()[static_cast<size_t>(i)].label == "Bus") bus = i;
    REQUIRE(bus >= 0);
    m->setHighlighted(bus);
    ui::Menu* s = m->openSubmenu();
    REQUIRE(s != nullptr);
    REQUIRE(s->items().size() == 2);
    CHECK(s->items()[0].label == "Echo");
    CHECK(s->items()[0].checked);
    CHECK_FALSE(s->items()[1].checked);
    const size_t h0 = u.history();
    s->choose(1);
    u.d.step();
    CHECK(u.history() == h0 + 1);
    CHECK(doc::busOf(*u.device(d)) == hall);
    CHECK(u.device(d)->name == std::string(send ? "Send Hall" : "Return Hall"));
    REQUIRE(u.ctx.undo());
    CHECK(doc::busOf(*u.device(d)) == echo);
  }
}

// SW.U3: the Tab menu's hover help — the pointer on a row shows that entry's name and description in the info view; the
// arrow keys (real dispatch) move the highlight and the info view follows while the pointer stays on the menu.
TEST_CASE("node menu (BR22.H): Tab places a Drum Machine whole — the Drum Sequencer before the kit — in one undo step" *
          doctest::test_suite("shelved")) {
  Ui u;
  doc::DocumentStore& st = u.ctx.store();
  u.fit();
  u.d.move(u.dev(u.emptyWorld()));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  const size_t h0 = st.history().cursor();
  u.pick("Drum Machine", "Drum Machine");
  CHECK(st.history().cursor() == h0 + 1);
  const doc::DeviceId kit = u.newest();
  size_t seq = 0, kits = 0;
  for (const doc::TrackPtr& t : st.current()->tracks) {
    const doc::MainPath path = doc::mainPath(*st.current(), *t);
    for (size_t i = 0; i < path.blocks.size(); ++i) {
      if (const doc::NoteDeviceType* n = doc::noteDeviceTypeOf(*path.blocks[i]); n != nullptr && n->id == "drum_sequencer") {
        ++seq;
        REQUIRE(i + 1 < path.blocks.size());
        CHECK(doc::drumKitOf(*st.current(), path.blocks[i + 1]->id).has_value());
      }
      kits += doc::drumKitOf(*st.current(), path.blocks[i]->id).has_value() ? 1 : 0;
    }
  }
  CAPTURE(kit.value);
  CHECK(seq == 1);
  CHECK(kits == 1);
}

TEST_CASE("node menu (SW.U3): the highlighted entry's description is the info view's text") {
  Ui u;
  u.d.move(u.dev(u.emptyWorld()));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  NodeMenu* m = u.menu();
  REQUIRE(m != nullptr);
  m->finishOpening();
  auto* info = dynamic_cast<shell::InfoView*>(u.d.find("main/body/bottom/info"));
  REQUIRE(info != nullptr);
  int32_t row = -1;
  for (int32_t i = 0; i < static_cast<int32_t>(m->rows().size()) && row < 0; ++i)
    if (m->rows()[static_cast<size_t>(i)].kind == NodeMenu::Row::Kind::Entry && !m->rowRect(i).empty()) row = i;
  REQUIRE(row >= 0);
  const ui::IRect rr = m->rowRect(row);
  u.d.move({rr.x + rr.w * 0.5f, rr.y + rr.h * 0.5f});
  u.d.step();
  const NodeEntry* e = m->highlightedEntry();
  REQUIRE(e != nullptr);
  CHECK(info->title() == e->name);
  CHECK(info->body() == e->description);
  u.d.press("Down");
  u.d.step();
  const NodeEntry* e2 = m->highlightedEntry();
  REQUIRE(e2 != nullptr);
  CHECK(e2 != e);
  CHECK(info->title() == e2->name);
  CHECK(info->body() == e2->description);
}
