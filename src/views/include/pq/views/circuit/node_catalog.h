#pragma once

// The node menu's catalog (TX.node-menu, SPEC §15 2026-11-02 "cables and the node menu"): everything that can be placed
// as a node, with what the menu shows and what a cable can connect.
//
//   atoms         (TM.1: no tab; found by search only) every leaf atom of the patch language (pq/graph/atoms.h; its
//                 one-line summary). At the project level
//                 only those that may be a block of their own (doc::atomBlockAllowed): such an atom is an atom block;
//                 beside them the value block
//   meta modules  (the menu's "Modules" tab, first) every registered meta-module type with a face (pq/meta/registry.h); the analysers (Spectrum,
//                 Oscilloscope, Spectrogram; VZ.4 Level Meter, LUFS Meter, Loudness History; VZ.5 Stereo Field,
//                 Stereo Image, Phase Scope; VZ.6 Band Levels, Waveform; VZ.7 Waterfall, Stereo Spectrogram) under
//                 Visualisers
//   modules       the built-in modules (doc::moduleInfos: group presets), the two racks
//   MIDI effects  AR.1: every registered note device type (doc::noteDeviceTypes: the Arpeggiator), the project only
//   user library  the User Library's saved presets and racks (the browser's index: Library::index())
//   samples       BR.AF: every sample of the browser's index (the User Library, packs, folders, the project), the
//                 project only; on the Samples tab alone (All and its searches leave them out: a library of thousands
//                 would bury the devices); picked, a Sampler loaded with it is placed as a sample dropped there
//   plugins       PB.2: the scanned VST3 / CLAP plugins (ViewContext::pluginCatalog, one entry per plugin as the browser
//                 lists them: library::buildPluginList, its default format), the project only: two categories (Plugin
//                 instruments, Plugin effects) under one Plugins tab, each entry's vendor as its row's secondary text
//
// Each entry carries the facts the menu needs and nothing it does not: its signal ports (inputs apart from params,
// outputs), its params with their defaults, whether it has a MAIN input (its first signal input: what a chain or a
// cable into it feeds) and a main output (its first output). Those two facts decide what is "compatible": a cable
// dragged out of an output offers nodes with an input first, a backwards cable out of a param nodes with an output.
// No per-type rule: the facts come from the signatures (atoms, meta types, device patches).
// AR.1: an entry whose type DECLARES its main signals (doc::NoteDeviceType::in / out) carries them (notesIn, notesOut),
// and every entry whether its main input takes notes (takesNotes: the document's notes rule, doc::notesWireClash) — a
// notes port joins only a notes port, so the cable menus offer what the cable can connect: NodeFilter below.
//
// Search: fuzzy over names and aliases (library::fuzzyScore, the browser's: a term must be a subsequence; word starts
// and runs score), and descriptions by substring (a subsequence would match almost any sentence); every term of the
// query must match; names outrank aliases outrank descriptions.
//
// Cost: the catalog is built once per device library and user-library index snapshot (≈ 300 entries: well under a
// millisecond) and shared; a search is one pass over it with a 64-bit character prefilter; the Samples tab's is one over
// the index (a few ms at 100,000 files). UI thread.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/main_path.h"
#include "pq/graph/patch.h"

namespace pq::doc {
class DeviceLibrary;
}
namespace pq::views {
class ViewContext;
}

namespace pq::views::circuit {

// The categories of the catalog in menu order (a tab each, but PB.2's two plugin categories share the Plugins tab;
// TM.1: atoms have no tab and come last: search-only, see searchNodes; PS.1: the modules' built-in presets are found by a
// search too, in All and Modules).
enum class NodeCategory : uint8_t {
  MetaModules, Instruments, AudioEffects, MidiEffects, Visualisers, PluginInstruments, PluginEffects, UserLibrary, Presets, Samples, Atoms,
  Count
};
// The menu's tabs (TM.1): Modules (the meta modules; first, and the one the menu opens on), All, every other category
// (the plugins: one), Recent. No Atoms tab.
enum class NodeTab : uint8_t {
  MetaModules, All, Instruments, AudioEffects, MidiEffects, Visualisers, Plugins, UserLibrary, Samples, Recent, Count
};
std::string_view tabName(NodeTab t) noexcept;
std::string_view categoryName(NodeCategory c) noexcept;
NodeTab tabOf(NodeCategory c) noexcept;  // Atoms: All (their only tab, by search)

// What an entry places.
enum class NodeItem : uint8_t {
  Atom,        // id: the atom's name ("tanh"); the circuit editor's spec, a one-atom free device in the project
  Meta,        // id: the type ("vca"): a chain meta device "meta:<id>" / a `meta_<id>` call
  Device,      // id: a device patch — doc::kValueDevice (the value block), AR.1 "note:<type>" (a note device)
  Rack,        // id: doc::kAudioEffectRack / doc::kInstrumentRack
  LibraryFile, // id: a .pqpreset path of the User Library, or a built-in preset (PS.1: factoryPresetPath)
  Module,      // GU.4, id: a built-in module's key ("vca", doc::moduleInfos): its group preset, pasted (project only)
  Plugin,      // PB.2, id: the browser's item path of the plugin in its default format (catalogItemPath of
               // "plugin:<format>:<uid>"): placed as a browser drop places it (loadDeviceItem; project only)
  Spec,        // id: a typed patch-language node spec (not in the catalog: the menu's typed row)
  Sample,      // BR.AF, id: an audio file's absolute path (the index's): a Sampler loaded with it (project only)
};

struct NodeEntry {
  std::string name;         // shown
  std::string key;          // unique and stable ("atom:tanh", "meta:vca", "device:utility", "file:<path>"): Recent
  NodeItem item = NodeItem::Atom;
  NodeCategory category = NodeCategory::Atoms;
  std::string id;           // see NodeItem
  std::string aliases;      // more words the search matches ("+ plus add")
  std::string description;  // one or two sentences
  std::string detail;       // PB.2: a row's secondary text (a plugin's vendor), "" none
  std::string chip;         // the kind chip of the preview ("ATOM", "MODULE", "INSTRUMENT" …)
  std::vector<std::string> inputs, outputs;  // signal ports (params apart)
  struct Param {
    std::string name, value;  // label, default as text ("1 kHz", "0.7")
  };
  std::vector<Param> params;
  bool hasIn = false;   // a main input (what a cable into it, or a chain, feeds)
  bool hasOut = false;  // a main output
  bool instrument = false;  // goes first in a chain (takes the notes), never free
  // AR.1: its main input / output is DECLARED Notes (a note device type's signals); takesNotes: a notes output's cable
  // may enter its main input (a Notes input, an instrument, a group or a meta module with a chain input).
  bool notesIn = false, notesOut = false;
  bool takesNotes = false;
  // Search (folded once).
  std::string foldedName, foldedAliases, foldedDesc;
  uint64_t mask = 0;  // character set of name + aliases + description (a term outside it cannot match)
};

// The library's index as the menu reads it: a handle (a pq::library::Index; its namespace stays out of this header).
struct NodeSamples;

struct NodeCatalog {
  enum class Scope : uint8_t { Project, Circuit };
  Scope scope = Scope::Project;
  std::vector<NodeEntry> entries;  // grouped by category (menu order), by name inside each; the samples are not in it
  // AQ.13: the library index the samples are in. They were entries: a hundred thousand files took half a second and 140 MB
  // to list, at the first opening after every change in a watched folder. searchNodes finds them in the index, sampleEntry
  // makes the entry of one that is shown or placed. (Weak: an open menu holds it.)
  std::weak_ptr<const NodeSamples> samples;
  const NodeEntry* find(std::string_view key) const noexcept;
};
// The entry (NodeItem::Sample) of sample `entry` of the index, and its name.
NodeEntry sampleEntry(const NodeSamples& samples, uint32_t entry);
std::string_view sampleName(const NodeSamples& samples, uint32_t entry) noexcept;

// The catalog for `scope`: atoms, meta modules (and, at the project level, the stock devices and racks of `lib`, and
// with a context the User Library's devices and presets: its browser index; PB.2: its plugin scan). Built once per
// (device library, index snapshot, plugin catalog generation) and shared: opening the menu again costs nothing. `lib`
// may be null (no devices).
std::shared_ptr<const NodeCatalog> nodeCatalog(NodeCatalog::Scope scope, const doc::DeviceLibrary* lib);
std::shared_ptr<const NodeCatalog> nodeCatalog(NodeCatalog::Scope scope, ViewContext& ctx);

// What a menu opened from a cable offers first: nothing in particular, nodes with a main input (a cable out of an
// output), nodes with a main output (a backwards cable out of a param), nodes with both (a node inserted into a cable).
// AR.1, by the declared signals: those three never offer a Notes port (an audio or modulation cable cannot enter or
// leave one); FromNotes: a cable out of a MIDI track's notes (any main input, a Notes one too); TakesNotes: a cable
// out of an output declared Notes (takesNotes); NotesThrough: a node inserted into a notes cable (Notes in and out).
enum class NodeFilter : uint8_t { None, WithInput, WithOutput, WithBoth, FromNotes, TakesNotes, NotesThrough };
bool compatible(const NodeEntry& e, NodeFilter f) noexcept;

struct NodeHit {
  uint32_t entry = 0;  // of the catalog; `sample`: of the library index
  int32_t score = 0;
  bool compatible = true;
  bool sample = false;
};
// The entries of `tab` matching `query` (every space-separated term fuzzy in the name or an alias, or a substring of the
// description): compatible ones first, grouped by category (with a query the group holding the best match first, else
// menu order), best score first inside a group, then the shorter name. An empty query lists the tab in catalog order
// (compatible first); Recent lists `recent` (keys, newest first) in that order. TM.1: atoms are search-only — absent
// while the query is empty; a query finds them in All, after every other category (NodeMenu: a query on the tab the
// menu opened on searches All). An entry whose name IS the query (folded) comes first (among the compatible), atoms
// included: "tanh" + Enter places the tanh atom. BR22.L: but a module of that name (EQ, eq), or whose first words it
// is (Delay Tap, delay), comes before the atom.
// AQ.13: the Samples tab (and the samples among `recent`) come from `samples` (NodeCatalog::samples; null: none): the best
// kMaxSampleHits (an empty query: the first by name), `sampleTotal` how many match. Every term is fuzzy in the file's name,
// or a little lower in its folder's or its place's.
inline constexpr uint32_t kMaxSampleHits = 1000;
std::vector<NodeHit> searchNodes(const NodeCatalog& c, std::string_view query, NodeTab tab, NodeFilter filter,
                                 std::span<const std::string> recent = {}, const NodeSamples* samples = nullptr,
                                 uint32_t* sampleTotal = nullptr);

// Recent picks of this session (keys, newest first, at most kRecentNodes).
inline constexpr size_t kRecentNodes = 16;
void noteRecentNode(std::string_view key);
std::vector<std::string> recentNodes();
void clearRecentNodes();  // tests

// ---- typed specs (PATCH_LANGUAGE: the circuit editor's "add" field) ---------------------------------------------
// Whether `spec` is one node: a literal (`0.5`, `440Hz`), an atom (`tanh`, `svf` …), an operator (`*`) or an operator
// with a literal operand (`* 2`), a `param` declaration, a meta call (`meta_vca`); in the circuit editor also the
// other declarations (`in x : audio`, `out y`, `export e`) and this file's patches (`callees`).
bool nodeSpecValid(std::string_view spec, NodeCatalog::Scope scope, std::span<const graph::SubcircuitRef> callees = {});
// The circuit editor's form of a spec: `* 2` → the operator (the literal is wired by specOperand).
struct SpecParts {
  std::string node;     // what PatchEditor::addNode / graph::edit::addNode takes
  std::string operand;  // a literal for the operator's second input ("" = none)
};
SpecParts splitSpec(std::string_view spec);

// GU.11: the project level places a typed spec only when it is one atom that may be a block (no operand): its atom
// block's patch "atom:<name>"; else an error saying why (a literal, a param or an operator with an operand has no block
// of its own: wire a Value block).
Result<std::string> specBlockPatch(std::string_view spec);

// The main ports of a device patch: one rule, the document's (TX.all-free: pq/document/main_path.h, which the main path,
// the lowering's names and the edit builders read too).
using doc::MainPorts;
using doc::mainPortsOf;

}  // namespace pq::views::circuit
