// The node menu's catalog (TX.node-menu): pq/views/circuit/node_catalog.h.

#include "pq/views/circuit/node_catalog.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <span>
#include <unordered_set>

#include "pq/document/devices.h"
#include "pq/document/model.h"
#include "pq/document/module_presets.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/document/note_devices.h"
#include "pq/graph/atoms.h"
#include "pq/graph/edit.h"
#include "pq/graph/parse.h"
#include "pq/graph/patch_file.h"
#include "pq/document/plugin_devices.h"
#include "pq/library/index.h"
#include "pq/library/plugins.h"
#include "pq/library/search.h"
#include "pq/meta/registry.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/view_context.h"

namespace pq::views::circuit {

namespace {

std::string fold(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = library::foldChar(c);
  return out;
}

std::string number(double v) {
  char buf[32];
  if (v == std::floor(v) && std::fabs(v) < 1e15) std::snprintf(buf, sizeof buf, "%.0f", v);  // BR22.H: not 6.554e+04
  else std::snprintf(buf, sizeof buf, "%.4g", v);
  return buf;
}

// A normalised param value (doc::DeviceParamInfo / meta ParamSpec units) as the panels read it.
std::string valueText(double v, graph::Unit unit, bool boolean = false, uint32_t steps = 0) {
  if (boolean) return v >= 0.5 ? "on" : "off";
  if (steps > 0) return number(std::round(v));
  switch (unit) {
    case graph::Unit::Hz:
    case graph::Unit::kHz: return std::fabs(v) >= 1000.0 ? number(v / 1000.0) + " kHz" : number(v) + " Hz";
    case graph::Unit::ms:
    case graph::Unit::s: return std::fabs(v) < 1.0 ? number(v * 1000.0) + " ms" : number(v) + " s";
    case graph::Unit::dB: return v <= 0.0 ? std::string("-inf dB") : number(20.0 * std::log10(v)) + " dB";
    case graph::Unit::percent: return number(v * 100.0) + " %";
    case graph::Unit::cents: return number(v) + " c";
    case graph::Unit::st: return number(v / 100.0) + " st";
    case graph::Unit::smp: return number(v) + " smp";
    case graph::Unit::None: break;
  }
  return number(v);
}

// One or two sentences per meta type and stock device (the preview pane). Keyed by id / patch; an unknown one gets
// a generic line from its ports.
std::string_view metaDescription(std::string_view id) noexcept {
  if (id == "wavetable") return "Reads a table of single-cycle frames by phase: position morphs between keyframes, warp bends the cycle. A band-limited oscillator or, fed audio, a waveshaper.";
  if (id == "envelope") return "An attack / decay / sustain / release envelope per voice with bendable segments; as a VCA on its input it ends the voice when released and quiet.";
  if (id == "spectrum") return "A spectrum analyser of what passes through it (the signal is unchanged).";
  if (id == "oscilloscope") return "An oscilloscope locked to the pitch of what passes through it (the signal is unchanged).";
  if (id == "spectrogram") return "A scrolling spectrogram of what passes through it (the signal is unchanged).";
  if (id == "level_meter") return "Peak and RMS level bars of what passes through it, with peak hold and clip lamps (the signal is unchanged).";
  if (id == "lufs_meter") return "Momentary, short-term and integrated LUFS, LRA, true peak and correlation of what passes through it (the signal is unchanged).";
  if (id == "stereo_field") return "A goniometer and correlation meter of what passes through it, optionally in three bands (the signal is unchanged).";
  if (id == "stereo_image") return "Where each frequency of what passes through it sits between left and right, and how wide (the signal is unchanged).";
  if (id == "band_levels") return "The lows, mids and highs of what passes through it as RMS levels over time (the signal is unchanged).";
  if (id == "waveform") return "The scrolling peak and RMS envelope of what passes through it, or a loop locked to the beat (the signal is unchanged).";
  if (id == "phase_scope") return "The spectrum of what passes through it summed to mono, with what that loses marked over it (the signal is unchanged).";
  if (id == "tuner") return "Names the pitch of what passes through it as the nearest note of the track's tuning, with cents, Hz and a short history (the signal is unchanged).";
  if (id == "waterfall") return "A 3D waterfall of the spectrum of what passes through it: frequency, level and time as a lit terrain (the signal is unchanged).";
  if (id == "stereo_spectrogram") return "A 3D stereo spectrogram of what passes through it: every partial by time, frequency and pan (the signal is unchanged).";
  if (id == "loudness_history") return "Momentary, short-term and integrated loudness of what passes through it over time, against a target (the signal is unchanged).";
  return {};
}
std::string_view deviceDescription(std::string_view patch) noexcept {
  if (patch == "BasicSynth") return "The default synth: one oscillator per voice through a filter and an amp envelope.";
  if (patch == "operator") return "Four-operator FM synthesis with exact frequency ratios (Live's Operator).";
  if (patch == "utility") return "Gain, width, mid/side, balance, mono and bass mono, phase and channel tools.";
  if (patch == "saturator") return "A waveshaping distortion with drive, curve shapes and a dry/wet mix.";
  if (patch == "lfo_device") return "A low-frequency oscillator whose `lfo` jack modulates any parameter; the audio passes through.";
  if (patch == doc::kAudioEffectRack) return "A group of parallel chains (child groups) of audio effects, summed, with macros on its panel.";
  if (patch == doc::kInstrumentRack) return "An instrument group of parallel chains (child groups) of instruments and effects, with macros on its panel.";
  return {};
}

// Words a search for an operator's symbol or name finds it by.
std::string_view atomAliases(std::string_view name) noexcept {
  static const std::pair<std::string_view, std::string_view> kAliases[] = {
      {"add", "+ plus sum"}, {"sub", "- minus subtract difference"}, {"mul", "* times multiply product"},
      {"div", "/ divide ratio"}, {"mod", "% modulo wrap"}, {"neg", "- negate invert"}, {"lt", "< less"},
      {"le", "<= less equal"}, {"gt", "> greater"}, {"ge", ">= greater equal"}, {"eq", "== equal"},
      {"ne", "!= not equal"}, {"and", "&& logic"}, {"or", "|| logic"}, {"xor", "^^ logic"}, {"not", "! logic invert"},
      {"tanh", "saturate soft clip"}, {"clip", "clamp limit hard clip"}, {"z1", "delay one sample unit"},
      {"phasor", "ramp saw oscillator"}, {"sine_hz", "oscillator sine"}, {"noise", "white random"},
      {"noise_step", "random sample hold drift brown pink coloured noise"},
      {"select", "? ternary switch"}, {"lerp", "mix crossfade interpolate"}, {"samplehold", "s&h sample hold"},
      {"follow", "envelope follower attack release peak level detector compressor"},  // DY.1
      {"window", "sliding moving max min mean average rms peak hold lookahead limiter"},
      {"truepeak", "true peak inter-sample intersample oversampled bs1770 ebu level meter detector"},  // DY.5
      {"atan2", "angle arctangent arctan phase polar direction"},  // MX.2
  };
  for (const auto& [n, a] : kAliases)
    if (n == name) return a;
  return {};
}

bool visualiser(std::string_view metaId) noexcept {
  return metaId == "spectrum" || metaId == "oscilloscope" || metaId == "spectrogram" || metaId == "level_meter" ||
         metaId == "lufs_meter" || metaId == "loudness_history" ||  // VZ.4
         metaId == "stereo_field" || metaId == "stereo_image" || metaId == "phase_scope" ||  // VZ.5
         metaId == "band_levels" || metaId == "waveform" ||                                    // VZ.6
         metaId == "waterfall" || metaId == "stereo_spectrogram" ||  // VZ.7
         metaId == "tuner";                                          // FX.3
}

// Atoms that make a free device on their own at the project level: none that needs a voice, the transport's
// sample position, sample data, an engine I/O or is internal; no structure atoms (channels and voice reducers belong
// inside a circuit).
// GU.2: the atoms that are atom blocks (doc::atomBlockAllowed: tables read data a block cannot hold — wavetables,
// shapers: the meta modules are their form —, voice sources need a voice context, I/O and structure atoms the lowering's).
bool projectAtom(const graph::AtomSignature& s) noexcept { return doc::atomBlockAllowed(s); }

constexpr std::string_view kSampleKey = "sample:";  // + the file's path: a sample's NodeEntry::key

void finish(NodeEntry& e) {
  e.foldedName = fold(e.name);
  e.foldedAliases = fold(e.aliases);
  e.foldedDesc = fold(e.description);
  e.mask = library::charMask(e.foldedName) | library::charMask(e.foldedAliases) | library::charMask(e.foldedDesc);
}

void addAtoms(NodeCatalog& c) {
  std::vector<NodeEntry> atoms;
  for (const graph::AtomSignature& s : graph::AtomRegistry::builtin().all()) {
    if (s.has(graph::atom_flags::kInternal)) continue;
    if (c.scope == NodeCatalog::Scope::Project && !projectAtom(s)) continue;
    NodeEntry e;
    e.item = NodeItem::Atom;
    e.category = NodeCategory::Atoms;
    e.name = std::string(s.name);
    e.id = e.name;
    e.key = "atom:" + e.id;
    e.aliases = std::string(atomAliases(s.name)) + " " + std::string(graph::toText(s.category));
    e.description = std::string(s.summary);
    e.chip = "ATOM";
    const uint32_t fixedIn = s.fixedInputs();
    for (uint32_t i = 0; i < s.inputs.size(); ++i) {
      const graph::PortSpec& p = s.inputs[i];
      if (i >= fixedIn) {  // a variadic port: its minimum count, numbered as the language numbers them
        for (uint16_t k = 0; k < s.minRepeat; ++k) e.inputs.push_back(std::string(p.name) + std::to_string(k));
        continue;
      }
      if (p.optional) e.params.push_back({std::string(p.name), number(p.defaultValue)});  // an input with a default
      else e.inputs.push_back(std::string(p.name));
    }
    for (uint32_t i = 0; i < s.outputs.size(); ++i) {
      if (i >= s.fixedOutputs()) {
        for (uint16_t k = 0; k < s.minRepeat; ++k) e.outputs.push_back(std::string(s.outputs[i].name) + std::to_string(k));
        continue;
      }
      e.outputs.push_back(std::string(s.outputs[i].name));
    }
    e.hasIn = !e.inputs.empty();
    e.hasOut = !e.outputs.empty();
    finish(e);
    atoms.push_back(std::move(e));
  }
  // GU.2: the value block — one control as a signal (its curve gives the range) — beside the atoms, at the project level.
  if (c.scope == NodeCatalog::Scope::Project) {
    NodeEntry e;
    e.item = NodeItem::Device;
    e.category = NodeCategory::Atoms;
    e.id = std::string(doc::kValueDevice);
    e.key = "device:" + e.id;
    e.name = "Value";
    e.aliases = "value control knob constant param";
    e.description = "One control as a signal: its knob's value (through its curve) is the output.";
    e.chip = "VALUE";
    e.params.push_back({"Value", "0"});
    e.outputs = {std::string(doc::kValueOutput)};
    e.hasOut = true;
    finish(e);
    atoms.push_back(std::move(e));
  }
  // BR17.K (model.h "Bus nodes"): Send / Return — taps on a return track's bus, from anywhere.
  if (c.scope == NodeCatalog::Scope::Project)
    for (const bool send : {true, false}) {
      NodeEntry e;
      e.item = NodeItem::Device;
      e.category = NodeCategory::Atoms;
      e.id = std::string(send ? doc::kBusSendDevice : doc::kBusReturnDevice);
      e.key = "device:" + e.id;
      e.name = send ? "Send" : "Return";
      e.aliases = send ? "send bus aux return track effect" : "return bus aux receive send track";
      e.description = send ? "Adds its input into a return track's bus (as that track's send knobs do) and passes it on. "
                             "Its menu chooses the return."
                           : "Plays a return track's bus: everything sent to that return, before its effects. Its menu "
                             "chooses the return.";
      e.chip = "BUS";
      e.inputs = {"x"};
      e.outputs = {"y"};
      e.hasIn = e.hasOut = true;
      finish(e);
      atoms.push_back(std::move(e));
    }
  for (NodeEntry& e : atoms) c.entries.push_back(std::move(e));
}

void addMetas(NodeCatalog& c, std::vector<NodeEntry>& visualisers) {
  for (const meta::Type* t : meta::types()) {
    if (!hasFace(*t)) continue;
    // GU.7: in a project the engines with a module are spawned as it (the group around the engine, its panel the face)
    if (c.scope == NodeCatalog::Scope::Project && doc::moduleOfEngine(t->id) != nullptr) continue;
    NodeEntry e;
    e.item = NodeItem::Meta;
    e.id = std::string(t->id);
    e.key = "meta:" + e.id;
    e.name = std::string(t->name);
    e.category = visualiser(t->id) ? NodeCategory::Visualisers : NodeCategory::MetaModules;
    e.chip = visualiser(t->id) ? "VISUALISER" : "MODULE";
    e.aliases = "meta_" + e.id + " meta module";
    e.description = std::string(metaDescription(t->id));
    for (const meta::InputSpec& in : t->inputs) e.inputs.push_back(std::string(in.label.empty() ? in.name : in.label));
    for (const meta::OutputSpec& o : t->outputs) e.outputs.push_back(std::string(o.name));
    for (const meta::ParamSpec& p : t->params)
      e.params.push_back({std::string(p.label.empty() ? p.name : p.label), valueText(p.def, p.unit)});
    e.hasIn = t->chainInput >= 0;
    e.hasOut = !t->outputs.empty();
    e.takesNotes = e.hasIn;  // AR.1: a meta module with a chain input reads the notes there
    if (e.description.empty())
      e.description = "A module with " + std::to_string(t->inputs.size()) + " inputs and " + std::to_string(t->params.size()) + " params.";
    finish(e);
    (e.category == NodeCategory::Visualisers ? visualisers : c.entries).push_back(std::move(e));
  }
}

// GU.4: the built-in modules (group presets of atom and value blocks with a panel: doc::moduleInfos), beside the meta
// modules (the project only: a module is a group, which lives in a track's circuit).
void addModules(NodeCatalog& c, std::vector<NodeEntry>& visualisers, std::span<const doc::ModuleInfo> modules) {
  for (const doc::ModuleInfo& m : modules) {
    NodeEntry e;
    e.item = NodeItem::Module;
    e.id = std::string(m.key);
    e.key = std::string(doc::kModuleItemPrefix) + e.id;
    e.name = std::string(m.name);
    const bool vis = visualiser(doc::moduleEngineType(m.kind));
    e.category = vis ? NodeCategory::Visualisers : m.instrument ? NodeCategory::Instruments : NodeCategory::MetaModules;
    e.chip = vis ? "VISUALISER" : m.instrument ? "INSTRUMENT" : "MODULE";
    e.instrument = m.instrument;  // GU.8: the Wavetable Synth
    e.aliases = e.id + " module group preset meta";
    e.description = std::string(m.description);
    e.inputs = {"in"};
    e.outputs = {"out"};
    e.hasIn = e.hasOut = true;
    e.takesNotes = true;  // AR.1: a group (it reads the notes through its terminals)
    const doc::BlockSet set = doc::moduleBlocks(m.kind);
    for (const doc::DevicePtr& d : set.devices)
      if (doc::isValueDevice(*d) && d->group == set.devices.front()->id && d->curve(doc::kValueParam) != nullptr &&
          d->name != doc::kPaReference) {
        const dsp::Curve& cv = *d->curve(doc::kValueParam);
        if (cv.min == cv.max) continue;  // a constant of the circuit (lower.h: min == max), nothing to turn
        const doc::DeviceValue* v = d->param(doc::kValueParam);
        e.params.push_back({d->name, number(dsp::evalCurve(cv, v != nullptr ? v->value : 0.0))});
      }
    finish(e);
    (vis ? visualisers : c.entries).push_back(std::move(e));
  }
}

void addRacks(std::vector<NodeEntry>& instruments, std::vector<NodeEntry>& effects) {
  for (const bool inst : {false, true}) {
    NodeEntry e;
    e.item = NodeItem::Rack;
    e.id = std::string(inst ? doc::kInstrumentRack : doc::kAudioEffectRack);
    e.key = "rack:" + e.id;
    e.name = inst ? "Instrument Rack" : "Audio Effect Rack";
    e.instrument = inst;
    e.category = inst ? NodeCategory::Instruments : NodeCategory::AudioEffects;
    e.chip = "RACK";
    e.aliases = "rack chains macros";
    e.description = std::string(deviceDescription(e.id));
    e.inputs = inst ? std::vector<std::string>{} : std::vector<std::string>{"in"};
    e.outputs = {"out"};
    e.hasIn = !inst;
    e.hasOut = true;
    e.takesNotes = true;  // AR.1: a group
    for (uint32_t m = 1; m <= 8; ++m) e.params.push_back({"Macro " + std::to_string(m), "0"});
    finish(e);
    (inst ? instruments : effects).push_back(std::move(e));
  }
}

// AR.1: the note device types (doc::noteDeviceTypes: registration order), each a device "note:<type>" with the main
// signals its type declares. The project only (a note device sits on a MIDI track's notes).
void addNoteDevices(NodeCatalog& c, std::span<const doc::NoteDeviceType> types) {
  for (const doc::NoteDeviceType& t : types) {
    NodeEntry e;
    e.item = NodeItem::Device;
    e.id = doc::noteDevicePatch(t.id);
    e.key = "device:" + e.id;
    e.name = t.name;
    e.category = NodeCategory::MidiEffects;
    e.chip = "MIDI EFFECT";
    e.aliases = t.id + " midi note effect";
    e.description = t.description;
    e.notesIn = t.in == doc::ChainSignal::Notes;
    e.notesOut = t.out == doc::ChainSignal::Notes;
    e.takesNotes = e.notesIn;
    e.hasIn = t.in != doc::ChainSignal::None;
    e.hasOut = t.out != doc::ChainSignal::None;
    if (e.hasIn) e.inputs = {"notes"};  // its fixed patch's ports (doc::mainPortsOf)
    if (e.hasOut) e.outputs = {"out"};
    for (const doc::NoteParamSpec& s : t.params) {
      if (!s.runtime) continue;
      const size_t choice = static_cast<size_t>(std::max(0.0, s.def - s.min));
      e.params.push_back({s.label.empty() ? s.name : s.label,
                          s.isBool ? std::string(s.def >= 0.5 ? "on" : "off")
                          : choice < s.choices.size() ? s.choices[choice]
                          : s.unit == "%" ? number(s.def * 100.0) + " %" : number(s.def)});
    }
    finish(e);
    c.entries.push_back(std::move(e));
  }
}

void addLibrary(NodeCatalog& c, const library::Index& index) {
  std::vector<NodeEntry> files;
  for (uint32_t i = 0; i < index.entryCount(); ++i) {
    const library::ItemKind k = index.kind(i);
    if (k != library::ItemKind::Preset) continue;
    const uint32_t place = index.placeOf(i);
    if (place >= index.places.size() || index.places[place].kind != library::PlaceKind::UserLibrary) continue;
    const library::Category cat = index.category(i);
    NodeEntry e;
    e.item = NodeItem::LibraryFile;
    e.category = NodeCategory::UserLibrary;
    e.id = index.path(i);
    e.key = "file:" + e.id;
    e.name = std::string(index.stem(i));
    e.instrument = cat == library::Category::Instruments;
    const bool rack = cat == library::Category::Racks;
    e.chip = rack ? "RACK PRESET" : "PRESET";
    e.aliases = std::string(library::itemKindName(k)) + (e.instrument ? " instrument" : rack ? " rack" : " effect");
    e.description = std::string("A preset saved to the User Library") +
                    (e.instrument ? " (an instrument)." : cat == library::Category::MetaModules ? " (a module)." : ".");
    e.hasIn = !e.instrument;
    e.hasOut = true;
    e.takesNotes = true;  // AR.1: a preset is a group or an engine (one that is not is refused when wired)
    if (!e.instrument) e.inputs = {"in"};
    e.outputs = {"out"};
    finish(e);
    files.push_back(std::move(e));
  }
  std::stable_sort(files.begin(), files.end(), [](const NodeEntry& a, const NodeEntry& b) { return a.foldedName < b.foldedName; });
  for (NodeEntry& e : files) c.entries.push_back(std::move(e));
}

// PS.1: the presets that ship with the program, found by their own and their module's name (searchNodes: not in an empty list).
void addFactoryPresets(NodeCatalog& c) {
  for (const doc::FactoryPreset& f : doc::factoryPresets()) {
    const doc::ModuleInfo* m = doc::findModule(f.module);
    if (m == nullptr) continue;
    NodeEntry e;
    e.item = NodeItem::LibraryFile;
    e.category = NodeCategory::Presets;
    e.id = factoryPresetPath(f);
    e.key = e.id;
    e.name = f.name;
    e.detail = std::string(m->name);
    e.chip = "PRESET";
    e.aliases = e.detail + " preset";
    e.description = e.detail + ": " + f.description;
    e.instrument = m->instrument;
    e.hasIn = e.hasOut = e.takesNotes = true;  // (as the module's own entry)
    e.inputs = {"in"};
    e.outputs = {"out"};
    finish(e);
    c.entries.push_back(std::move(e));
  }
}

// PB.2: the scanned plugins, one entry per plugin (library::buildPluginList: the browser's rows, its default format),
// instruments then effects, by vendor then name; the vendor is the row's secondary text and searchable.
void addPlugins(NodeCatalog& c, ViewContext::PluginRefs refs) {
  const library::PluginList list = library::buildPluginList(std::move(refs));
  for (const bool inst : {true, false})
    for (const library::PluginItem& it : list.items) {
      if (it.instrument != inst || it.preferred < 0) continue;
      const doc::PluginRef& r = list.preferredRef(it);
      NodeEntry e;
      e.item = NodeItem::Plugin;
      e.category = inst ? NodeCategory::PluginInstruments : NodeCategory::PluginEffects;
      const std::string patch = doc::pluginDevicePatch(r.format, r.uid);
      e.id = catalogItemPath(patch);
      e.key = patch;
      e.name = it.name;
      e.detail = it.vendor.empty() ? std::string(library::kUnknownVendor) : it.vendor;
      const char* fmt = r.format == "clap" ? "CLAP" : "VST3";
      e.chip = inst ? "PLUGIN INSTRUMENT" : "PLUGIN EFFECT";
      e.aliases = it.vendor + " plugin " + (it.vst3 >= 0 ? "vst3 vst " : "") + (it.clap >= 0 ? "clap" : "");
      e.description = std::string("A ") + fmt + (inst ? " instrument" : " effect") + " by " + e.detail +
                      (it.both() ? " (also scanned as " + std::string(it.clap == it.preferred ? "VST3" : "CLAP") + ")" : std::string()) +
                      ". Added at the end of the track's chain, as a drop from the browser adds it.";
      e.instrument = inst;
      // The device's ports (doc::pluginCalleePatch): an effect's stereo input x (and sc with a sidechain), its output y.
      if (!inst) e.inputs.emplace_back("x");
      if (!inst && r.sidechainIn > 0) e.inputs.emplace_back("sc");
      e.outputs.emplace_back("y");
      e.hasIn = !inst;
      e.hasOut = true;
      e.takesNotes = inst || r.noteIn > 0;
      for (const doc::PluginParamRef& pp : r.params)
        if ((pp.flags & 2u) == 0) e.params.push_back({pp.name, number(pp.defaultValue)});  // (not Hidden)
      finish(e);
      c.entries.push_back(std::move(e));
    }
}

std::shared_ptr<NodeCatalog> build(NodeCatalog::Scope scope, const doc::DeviceLibrary* lib, const library::Index* index,
                                         ViewContext::PluginRefs plugins, bool drumMachine) {
  (void)lib;  // GU.11: nothing of the library is listed (the blocks are the atoms, the modules and the engines)
  auto c = std::make_shared<NodeCatalog>();
  c->scope = scope;
  std::vector<NodeEntry> visualisers, instruments, effects;
  addAtoms(*c);
  addMetas(*c, visualisers);
  if (scope == NodeCatalog::Scope::Project) addModules(*c, visualisers, doc::moduleInfos());
  if (scope == NodeCatalog::Scope::Project && drumMachine) addModules(*c, visualisers, doc::shelvedModuleInfos());
  if (scope == NodeCatalog::Scope::Project) {
    addRacks(instruments, effects);
    auto byName = [](const NodeEntry& a, const NodeEntry& b) { return a.foldedName < b.foldedName; };
    std::stable_sort(instruments.begin(), instruments.end(), byName);
    std::stable_sort(effects.begin(), effects.end(), byName);
    for (NodeEntry& e : instruments) c->entries.push_back(std::move(e));
    for (NodeEntry& e : effects) c->entries.push_back(std::move(e));
    addNoteDevices(*c, doc::noteDeviceTypes());  // AR.1: the MIDI effects
    if (drumMachine) addNoteDevices(*c, doc::shelvedNoteDeviceTypes());
  }
  for (NodeEntry& e : visualisers) c->entries.push_back(std::move(e));
  if (scope == NodeCatalog::Scope::Project) addPlugins(*c, std::move(plugins));
  if (scope == NodeCatalog::Scope::Project && index != nullptr) addLibrary(*c, *index);
  if (scope == NodeCatalog::Scope::Project) addFactoryPresets(*c);
  return c;
}

std::mutex gRecentMutex;
std::vector<std::string> gRecent;

}  // namespace

std::string_view tabName(NodeTab t) noexcept {
  switch (t) {
    case NodeTab::MetaModules: return "Modules";
    case NodeTab::All: return "All";
    case NodeTab::Instruments: return "Instruments";
    case NodeTab::AudioEffects: return "Audio effects";
    case NodeTab::MidiEffects: return "MIDI effects";
    case NodeTab::Visualisers: return "Visualisers";
    case NodeTab::Plugins: return "Plugins";
    case NodeTab::UserLibrary: return "User library";
    case NodeTab::Samples: return "Samples";
    case NodeTab::Recent: return "Recent";
    case NodeTab::Count: break;
  }
  return {};
}

std::string_view categoryName(NodeCategory c) noexcept {
  if (c == NodeCategory::PluginInstruments) return "Plugin instruments";
  if (c == NodeCategory::PluginEffects) return "Plugin effects";
  if (c == NodeCategory::Atoms) return "Atoms";
  if (c == NodeCategory::Presets) return "Presets";
  return tabName(tabOf(c));
}

NodeTab tabOf(NodeCategory c) noexcept {
  switch (c) {
    case NodeCategory::Atoms: return NodeTab::All;  // TM.1: search-only, no tab of their own
    case NodeCategory::MetaModules: return NodeTab::MetaModules;
    case NodeCategory::Instruments: return NodeTab::Instruments;
    case NodeCategory::AudioEffects: return NodeTab::AudioEffects;
    case NodeCategory::MidiEffects: return NodeTab::MidiEffects;
    case NodeCategory::Visualisers: return NodeTab::Visualisers;
    case NodeCategory::PluginInstruments:
    case NodeCategory::PluginEffects: return NodeTab::Plugins;
    case NodeCategory::UserLibrary: return NodeTab::UserLibrary;
    case NodeCategory::Presets: return NodeTab::MetaModules;  // PS.1: with a search only
    case NodeCategory::Samples: return NodeTab::Samples;
    case NodeCategory::Count: break;
  }
  return NodeTab::All;
}

// AQ.13: the handle is the index itself.
static const library::Index& indexOf(const NodeSamples& s) noexcept { return reinterpret_cast<const library::Index&>(s); }

std::string_view sampleName(const NodeSamples& samples, uint32_t entry) noexcept { return indexOf(samples).stem(entry); }

// BR.AF: a sample of the index: its name, the folder holding it and its place ("Kicks · User Library").
NodeEntry sampleEntry(const NodeSamples& samples, uint32_t entry) {
  const library::Index& index = indexOf(samples);
  NodeEntry e;
  e.item = NodeItem::Sample;
  e.category = NodeCategory::Samples;
  e.id = index.path(entry);
  e.key = std::string(kSampleKey) + e.id;
  e.name = std::string(index.stem(entry));
  const uint32_t place = index.placeOf(entry);
  const std::string placeName = place < index.places.size() ? index.places[place].name : std::string();
  std::string_view dir(e.id);
  if (const size_t cut = dir.find_last_of("/\\"); cut != std::string_view::npos) dir = dir.substr(0, cut);
  if (const size_t cut = dir.find_last_of("/\\"); cut != std::string_view::npos) dir = dir.substr(cut + 1);
  e.detail = std::string(dir) + (placeName.empty() ? std::string() : std::string(" \xC2\xB7 ") + placeName);
  e.aliases = std::string(dir) + " " + placeName + " sample";
  e.chip = "SAMPLE";
  e.description = "A sample: placing it adds a Sampler that plays it.";
  e.instrument = true;  // a Sampler takes the notes
  e.takesNotes = true;
  e.hasOut = true;
  e.outputs = {"out"};
  finish(e);
  return e;
}

const NodeEntry* NodeCatalog::find(std::string_view key) const noexcept {
  for (const NodeEntry& e : entries)
    if (e.key == key) return &e;
  return nullptr;
}

namespace {
std::shared_ptr<const NodeCatalog> cachedCatalog(NodeCatalog::Scope scope, const doc::DeviceLibrary* lib,
                                                const std::shared_ptr<const library::Index>& index, const ViewContext* ctx) {
  // One cached catalog per scope: rebuilt when the library, the index snapshot or (PB.2) the plugin catalog it was built
  // from changes, or what is shelved (pq/views/shelved.h; no context: as the app has it).
  struct Cached {
    const doc::DeviceLibrary* lib = nullptr;
    std::weak_ptr<const library::Index> index;
    const library::Index* indexRaw = nullptr;
    uint64_t pluginsGen = 0;
    bool drumMachine = false;
    std::shared_ptr<const NodeCatalog> catalog;
  };
  static Cached cache[2];
  Cached& c = cache[scope == NodeCatalog::Scope::Project ? 0 : 1];
  const bool project = scope == NodeCatalog::Scope::Project;
  const uint64_t gen = project && ctx != nullptr ? ctx->pluginCatalogGeneration() : 0;
  const bool sameIndex = !project || (c.indexRaw == index.get() && (index == nullptr || !c.index.expired()));
  const bool samePlugins = !project || c.pluginsGen == gen;  // (unique across contexts: ViewContext)
  const bool drumMachine = project && !(ctx != nullptr ? ctx->shelved() : ShelvedViews{}).drumMachine;
  if (c.catalog && c.lib == lib && sameIndex && samePlugins && c.drumMachine == drumMachine) return c.catalog;
  auto made = build(scope, project ? lib : nullptr, index.get(),
                    project && ctx != nullptr ? ctx->pluginCatalog() : nullptr, drumMachine);
  if (project) made->samples = std::shared_ptr<const NodeSamples>(index, reinterpret_cast<const NodeSamples*>(index.get()));
  c.catalog = std::move(made);
  c.lib = lib;
  c.index = index;
  c.indexRaw = index.get();
  c.pluginsGen = gen;
  c.drumMachine = drumMachine;
  return c.catalog;
}

}  // namespace

std::shared_ptr<const NodeCatalog> nodeCatalog(NodeCatalog::Scope scope, const doc::DeviceLibrary* lib) {
  return cachedCatalog(scope, lib, nullptr, nullptr);
}

std::shared_ptr<const NodeCatalog> nodeCatalog(NodeCatalog::Scope scope, ViewContext& ctx) {
  std::shared_ptr<const library::Index> index;
  if (scope == NodeCatalog::Scope::Project) index = ctx.library().index();
  return cachedCatalog(scope, ctx.deviceLibrary(), index, &ctx);
}

bool compatible(const NodeEntry& e, NodeFilter f) noexcept {
  switch (f) {
    case NodeFilter::None: return true;
    case NodeFilter::WithInput: return e.hasIn && !e.notesIn;
    case NodeFilter::WithOutput: return e.hasOut && !e.notesOut;
    case NodeFilter::WithBoth: return e.hasIn && e.hasOut && !e.notesIn && !e.notesOut;
    case NodeFilter::FromNotes: return e.hasIn;
    case NodeFilter::TakesNotes: return e.takesNotes;
    case NodeFilter::NotesThrough: return e.notesIn && e.notesOut;
  }
  return true;
}

namespace {

// BR.AF / AQ.13: the library's samples against a query's terms (none: every sample, score 0). A folder's and its place's
// names are scored once per folder, a file's name only where its characters allow a match.
class SampleSearch {
public:
  SampleSearch(const library::Index& index, std::span<const std::string> terms, std::span<const uint64_t> masks)
      : ix_(index), terms_(terms), masks_(masks), dirs_(terms.size() * index.dirCount(), kUnknown) {}
  int32_t score(uint32_t e) {
    int32_t total = 0;
    for (size_t k = 0; k < terms_.size(); ++k) {
      int32_t best = (masks_[k] & ~ix_.entries.mask[e]) == 0 ? library::fuzzyScore(terms_[k], ix_.stem(e), scratch_) : library::kNoMatch;
      best = std::max(best, dirScore(k, ix_.entries.dir[e]));
      if (best == library::kNoMatch) return library::kNoMatch;
      total += best;
    }
    return total;
  }

private:
  static constexpr int32_t kUnknown = library::kNoMatch + 1;
  int32_t dirScore(size_t k, uint32_t dir) {
    int32_t& s = dirs_[k * ix_.dirCount() + dir];
    if (s != kUnknown) return s;
    const uint32_t place = ix_.dirs.place[dir];
    const library::PlaceSpec* const in = place < ix_.places.size() ? &ix_.places[place] : nullptr;
    std::string_view folder = ix_.dirName(dir);
    if (folder.empty() && in != nullptr) {  // a place's own folder: named as its path ends (sampleEntry)
      folder = in->root;
      while (!folder.empty() && (folder.back() == '/' || folder.back() == '\\')) folder.remove_suffix(1);
      if (const size_t cut = folder.find_last_of("/\\"); cut != std::string_view::npos) folder.remove_prefix(cut + 1);
    }
    const std::string words = std::string(folder) + " " + (in != nullptr ? in->name : std::string()) + " sample";
    const int32_t a = library::fuzzyScore(terms_[k], words, scratch_);
    return s = a == library::kNoMatch ? library::kNoMatch : a - 24;
  }
  const library::Index& ix_;
  std::span<const std::string> terms_;
  std::span<const uint64_t> masks_;
  std::vector<int32_t> dirs_;  // per term and folder
  std::vector<int32_t> scratch_;
};

std::vector<NodeHit> sampleHits(const library::Index& index, std::span<const std::string> terms, std::span<const uint64_t> masks,
                                bool fits, uint32_t* total) {
  std::vector<NodeHit> out;
  SampleSearch find(index, terms, masks);
  for (uint32_t i = 0; i < index.entryCount(); ++i)
    if (index.kind(i) == library::ItemKind::Sample)
      if (const int32_t s = find.score(i); s != library::kNoMatch) out.push_back({i, s, fits, true});
  if (total != nullptr) *total = static_cast<uint32_t>(out.size());
  const bool byName = terms.empty();
  auto before = [&](const NodeHit& a, const NodeHit& b) {
    const std::string_view x = index.stem(a.entry), y = index.stem(b.entry);
    if (!byName) return a.score != b.score ? a.score > b.score : x.size() != y.size() ? x.size() < y.size() : a.entry < b.entry;
    const int d = library::compareFolded(x, y);
    return d != 0 ? d < 0 : a.entry < b.entry;
  };
  const size_t n = std::min<size_t>(out.size(), kMaxSampleHits);
  std::partial_sort(out.begin(), out.begin() + static_cast<ptrdiff_t>(n), out.end(), before);
  out.resize(n);
  return out;
}

}  // namespace

std::vector<NodeHit> searchNodes(const NodeCatalog& c, std::string_view query, NodeTab tab, NodeFilter filter,
                                 std::span<const std::string> recent, const NodeSamples* sampleIndex, uint32_t* sampleTotal) {
  const library::Index* const samples = sampleIndex != nullptr ? &indexOf(*sampleIndex) : nullptr;
  std::vector<NodeHit> out;
  // Terms, folded.
  std::vector<std::string> terms;
  {
    std::string cur;
    for (const char ch : query) {
      if (ch == ' ') {
        if (!cur.empty()) terms.push_back(std::move(cur));
        cur.clear();
      } else {
        cur.push_back(library::foldChar(ch));
      }
    }
    if (!cur.empty()) terms.push_back(std::move(cur));
  }
  std::vector<uint64_t> termMasks;
  for (const std::string& t : terms) termMasks.push_back(library::charMask(t));
  if (sampleTotal != nullptr) *sampleTotal = 0;
  NodeEntry sampler;  // (what every sample is to a cable: sampleEntry's ports)
  sampler.hasOut = sampler.takesNotes = true;
  const bool sampleFits = compatible(sampler, filter);
  if (tab == NodeTab::Samples) return samples != nullptr ? sampleHits(*samples, terms, termMasks, sampleFits, sampleTotal) : out;
  std::vector<int32_t> scratch;
  auto score = [&](const NodeEntry& e) -> int32_t {
    int32_t total = 0;
    for (size_t k = 0; k < terms.size(); ++k) {
      if ((termMasks[k] & ~e.mask) != 0) return library::kNoMatch;
      int32_t best = library::fuzzyScore(terms[k], e.foldedName, scratch);
      if (const int32_t a = library::fuzzyScore(terms[k], e.foldedAliases, scratch); a != library::kNoMatch)
        best = std::max(best, a - 24);
      // Descriptions: the term as written (a substring of three letters or more; a subsequence would match almost any
      // sentence), well below a name's match; at a word start a little better.
      if (terms[k].size() >= 3)
        if (const size_t at = e.foldedDesc.find(terms[k]); at != std::string::npos) {
          const bool word = at == 0 || e.foldedDesc[at - 1] == ' ' || e.foldedDesc[at - 1] == '(';
          best = std::max(best, library::kScoreMatch * static_cast<int32_t>(terms[k].size()) + (word ? 8 : 0) - 64);
        }
      if (best == library::kNoMatch) return library::kNoMatch;
      total += best;
    }
    return total;
  };
  auto consider = [&](uint32_t i) {
    const NodeEntry& e = c.entries[i];
    const int32_t s = terms.empty() ? 0 : score(e);
    if (s == library::kNoMatch) return;
    out.push_back({i, s, compatible(e, filter)});
  };
  if (tab == NodeTab::Recent) {
    std::optional<SampleSearch> find;
    for (const std::string& key : recent) {
      if (key.starts_with(kSampleKey)) {
        const uint32_t e = samples != nullptr ? samples->findPath(std::string_view(key).substr(kSampleKey.size())) : library::Index::kNone;
        if (e == library::Index::kNone) continue;
        if (!find) find.emplace(*samples, terms, termMasks);
        if (const int32_t s = find->score(e); s != library::kNoMatch) out.push_back({e, s, sampleFits, true});
        continue;
      }
      for (uint32_t i = 0; i < c.entries.size(); ++i)
        if (c.entries[i].key == key && (!terms.empty() || c.entries[i].category != NodeCategory::Atoms)) consider(i);  // TM.1
    }
    std::stable_sort(out.begin(), out.end(), [&](const NodeHit& a, const NodeHit& b) {
      if (a.compatible != b.compatible) return a.compatible;
      return !terms.empty() && a.score > b.score;
    });
    return out;
  }
  const bool atoms = !terms.empty() && tab == NodeTab::All;  // TM.1: atoms have no tab: a query finds them in All
  for (uint32_t i = 0; i < c.entries.size(); ++i) {
    const NodeCategory cat = c.entries[i].category;
    if (cat == NodeCategory::Presets && terms.empty()) continue;  // PS.1
    if (cat == NodeCategory::Atoms ? atoms : (tab == NodeTab::All || tabOf(cat) == tab))
      consider(i);
  }
  // Grouped by category; with a query the group holding the best match comes first (then the next best group …).
  int32_t best[2][static_cast<size_t>(NodeCategory::Count)];
  for (auto& row : best)
    for (int32_t& b : row) b = library::kNoMatch;
  for (const NodeHit& h : out) {
    int32_t& b = best[h.compatible ? 1 : 0][static_cast<size_t>(c.entries[h.entry].category)];
    b = std::max(b, h.score);
  }
  // TM.1: an entry whose name is the query exactly (folded, the terms joined by one space) comes first, atoms too.
  // BR22.L: before an atom of that name, the modules it names: EQ before eq, Delay Tap before delay (its first word).
  std::string whole;
  for (const std::string& t : terms) whole += (whole.empty() ? "" : " ") + t;
  auto named = [&](const NodeHit& h) {
    const NodeEntry& e = c.entries[h.entry];
    return !whole.empty() && e.foldedName == whole;
  };
  auto module = [&](const NodeHit& h) {  // (the app's own: not a plugin, a preset or a sample)
    const NodeCategory cat = c.entries[h.entry].category;
    return cat == NodeCategory::MetaModules || cat == NodeCategory::Instruments || cat == NodeCategory::AudioEffects ||
           cat == NodeCategory::MidiEffects || cat == NodeCategory::Visualisers;
  };
  const bool namedAtom = std::any_of(out.begin(), out.end(), [&](const NodeHit& h) {
    return c.entries[h.entry].category == NodeCategory::Atoms && named(h);
  });
  auto exact = [&](const NodeHit& h) -> int {
    if (named(h)) return module(h) ? 3 : 1;
    return namedAtom && module(h) && c.entries[h.entry].foldedName.starts_with(whole + " ") ? 2 : 0;
  };
  std::stable_sort(out.begin(), out.end(), [&](const NodeHit& a, const NodeHit& b) {
    if (a.compatible != b.compatible) return a.compatible;
    if (const int ea = exact(a), eb = exact(b); ea != eb) return ea > eb;
    const NodeCategory ca = c.entries[a.entry].category, cb = c.entries[b.entry].category;
    if (ca != cb) {
      // TM.1: atoms after every other matching category (the enum's last; an empty query has none).
      if ((ca == NodeCategory::Atoms) != (cb == NodeCategory::Atoms)) return cb == NodeCategory::Atoms;
      if (!terms.empty()) {
        const int32_t ba = best[a.compatible ? 1 : 0][static_cast<size_t>(ca)], bb = best[b.compatible ? 1 : 0][static_cast<size_t>(cb)];
        if (ba != bb) return ba > bb;
      }
      return ca < cb;
    }
    if (terms.empty()) return false;  // catalog order
    if (a.score != b.score) return a.score > b.score;
    return c.entries[a.entry].name.size() < c.entries[b.entry].name.size();
  });
  return out;
}

void noteRecentNode(std::string_view key) {
  std::lock_guard<std::mutex> lock(gRecentMutex);
  std::erase(gRecent, key);
  gRecent.insert(gRecent.begin(), std::string(key));
  if (gRecent.size() > kRecentNodes) gRecent.resize(kRecentNodes);
}

std::vector<std::string> recentNodes() {
  std::lock_guard<std::mutex> lock(gRecentMutex);
  return gRecent;
}

void clearRecentNodes() {
  std::lock_guard<std::mutex> lock(gRecentMutex);
  gRecent.clear();
}

// ---- typed specs ------------------------------------------------------------------------------------------------

SpecParts splitSpec(std::string_view spec) {
  auto trim = [](std::string_view s) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    return s;
  };
  spec = trim(spec);
  static constexpr std::string_view kOps[] = {"<=", ">=", "==", "!=", "&&", "||", "^^", "+", "-", "*", "/", "%", "<", ">"};
  for (const std::string_view op : kOps)
    if (spec.starts_with(op) && spec.size() > op.size()) {
      const std::string_view rest = trim(spec.substr(op.size()));
      if (rest.empty()) break;
      // `-3dB` is a literal, `- 3` an operator with an operand.
      if (op == "-" && spec[1] != ' ') break;
      return {std::string(op), std::string(rest)};
    }
  return {std::string(spec), {}};
}

namespace {

std::vector<graph::SubcircuitRef> specCallees(std::span<const graph::SubcircuitRef> more) {
  std::vector<graph::SubcircuitRef> out(more.begin(), more.end());
  if (const auto p = meta::prelude())
    for (const graph::SubcircuitRef& r : p->signatures) out.push_back(r);
  return out;
}

// The node of `spec` added to `p` (with its literal operand wired); errors say why the text is not one node.
Result<graph::NodeIndex> addSpecNode(graph::Patch& p, std::string_view spec, std::span<const graph::SubcircuitRef> callees) {
  const SpecParts parts = splitSpec(spec);
  if (parts.node.empty()) return Error{ErrorCode::InvalidArgument, "type a node: an atom, a literal, an operator or a declaration", {}};
  auto n = graph::edit::addNode(p, parts.node, callees);
  if (!n) return std::move(n).error();
  if (!parts.operand.empty()) {
    const graph::Node& nd = p.node(*n);
    if (nd.kind != graph::NodeKind::Atom || nd.numInputs < 2)
      return Error{ErrorCode::InvalidArgument, "an operand follows a binary operator (`* 2`)", {}};
    auto c = graph::edit::addNode(p, parts.operand, {});
    if (!c || p.node(*c).kind != graph::NodeKind::Const)
      return Error{ErrorCode::InvalidArgument, "`" + parts.operand + "` is not a literal", {}};
    if (auto w = graph::edit::connect(p, graph::PortRef{*c, 0}, graph::PortRef{*n, 1}); !w) return std::move(w).error();
  }
  return *n;
}

}  // namespace

bool nodeSpecValid(std::string_view spec, NodeCatalog::Scope scope, std::span<const graph::SubcircuitRef> callees) {
  graph::Patch p("Spec");
  const std::vector<graph::SubcircuitRef> all = specCallees(callees);
  auto n = addSpecNode(p, spec, all);
  if (!n) return false;
  if (scope == NodeCatalog::Scope::Circuit) return true;
  const graph::NodeKind k = p.node(*n).kind;
  if (k == graph::NodeKind::Subcircuit) return meta::typeOfCall(p.subcircuit(*n).patch) != nullptr;
  return specBlockPatch(spec).ok();  // GU.11: a block of its own
}

Result<std::string> specBlockPatch(std::string_view spec) {
  const SpecParts parts = splitSpec(spec);
  if (!parts.operand.empty())
    return Error{ErrorCode::InvalidArgument, "an operand has no block of its own: place the atom and wire a Value block into it", {}};
  graph::Patch probe("Spec");
  auto pn = addSpecNode(probe, spec, specCallees({}));
  if (!pn) return std::move(pn).error();
  const graph::Node& pnode = probe.node(*pn);
  switch (pnode.kind) {
    case graph::NodeKind::Atom: {
      const std::string_view name = graph::atomSignature(pnode.atom).name;
      if (doc::atomBlockPatch(name) == nullptr)
        return Error{ErrorCode::InvalidArgument, "`" + std::string(name) + "` cannot be a block of its own", {}};
      return std::string(doc::kAtomDevicePrefix) + std::string(name);
    }
    case graph::NodeKind::Const:
    case graph::NodeKind::Param:
      return Error{ErrorCode::InvalidArgument, "a literal or a param is a Value block (place one from the menu)", {}};
    case graph::NodeKind::Subcircuit:
      return Error{ErrorCode::InvalidArgument, "a module is placed as itself (its face)", {}};
    default: return Error{ErrorCode::InvalidArgument, "a declaration (in, out, export) is a port of a patch, not a node", {}};
  }
}

}  // namespace pq::views::circuit
