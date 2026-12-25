// PS.1: the presets that ship with the program, and the preset a module has (pq/document/module_presets.h).
#include "pq/document/module_presets.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <memory>
#include <span>
#include <utility>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/plugin_devices.h"
#include "pq/dsp/conv_irs.h"
#include "pq/dsp/curve.h"

namespace pq::doc {

// ---- The table --------------------------------------------------------------------------------------------------------
// Set by reading the modules, not by ear: docs/REVIEW.md "PS.1" lists them for the user to judge.
const std::vector<FactoryPreset>& factoryPresets() {
  static const std::vector<FactoryPreset> kPresets = [] {
    std::vector<FactoryPreset> all = {
      {"compressor", "Vocal Level", "Evens out a voice: 3 : 1 with a soft knee.", {},
       {{"Threshold", -24}, {"Ratio", 3}, {"Knee", 8}, {"Attack", 0.005}, {"Release", 0.12}, {"Makeup", 3}}},
      {"compressor", "Drum Punch", "Lets the hits through and holds what follows them.", {},
       {{"Threshold", -18}, {"Ratio", 4}, {"Knee", 3}, {"Attack", 0.03}, {"Release", 0.08}, {"Makeup", 3}}},
      {"compressor", "Bus Hold", "Slow, 2 : 1 on the average level: holds a mix or a group together.", {},
       {{"Threshold", -14}, {"Ratio", 2}, {"Knee", 10}, {"Attack", 0.03}, {"Release", 0.2}, {"Auto", 1}, {"Detector", 1}, {"Makeup", 1.5}}},
      {"compressor", "Parallel Squash", "Hard compression mixed in under the dry signal.", {},
       {{"Threshold", -36}, {"Ratio", 10}, {"Attack", 0.001}, {"Release", 0.06}, {"Makeup", 6}, {"@mix", 0.3}}},

      {"eq", "Low Cut", "Takes out what lies under 80 Hz.", {},
       {{"Band 1/Type", 1}, {"Band 1/Frequency", 80}, {"Band 1/Q", 0.71}, {"Band 1/Stages", 2}}},
      {"eq", "Less Mud", "A wide dip around 280 Hz.", {}, {{"Band 2/Frequency", 280}, {"Band 2/Q", 1.1}, {"Band 2/Gain", -3.5}}},
      {"eq", "Air", "A gentle lift above 11 kHz, the rumble under 30 Hz cut.", {},
       {{"Band 1/Type", 1}, {"Band 1/Frequency", 30}, {"Band 1/Q", 0.71}, {"Band 4/Frequency", 11000}, {"Band 4/Gain", 3}}},
      {"eq", "Telephone", "Only the middle: 350 Hz to 3.4 kHz.", {},
       {{"Band 1/Type", 1}, {"Band 1/Frequency", 350}, {"Band 1/Q", 0.71}, {"Band 1/Stages", 2},
        {"Band 3/Frequency", 1800}, {"Band 3/Q", 0.9}, {"Band 3/Gain", 4},
        {"Band 4/Type", 0}, {"Band 4/Frequency", 3400}, {"Band 4/Q", 0.71}, {"Band 4/Stages", 2}}},

      {"saturator", "Soft Warmth", "A little soft drive, the level kept.", {}, {{"Type", 1}, {"Drive", 4}, {"Output", -3}}},
      {"saturator", "Bass Edge", "Overtones for a bass, half mixed in.", {}, {{"Type", 2}, {"Drive", 8}, {"Output", -6}, {"@mix", 0.5}}},
      {"saturator", "Crunch", "Audible distortion with the peaks held.", {}, {{"Type", 3}, {"Drive", 10}, {"Output", -8}, {"Soft Clip", 1}}},

      {"auto_filter", "Slow Sweep", "A low pass that opens and closes every ten seconds.", {},
       {{"Filter/Frequency", 700}, {"Filter/Q", 1.2}, {"LFO Amount", 0.4}, {"LFO/Rate", 0.1}}},
      {"auto_filter", "Eighth Pulse", "The cutoff moves in time, once every eighth note.", {},
       {{"Filter/Frequency", 900}, {"Filter/Q", 1.5}, {"LFO Amount", 0.45}, {"LFO/Sync", 1}, {"LFO/Sync Rate", 8}}},
      {"auto_filter", "Touch", "Louder notes open the filter.", {}, {{"Filter/Frequency", 350}, {"Filter/Q", 2}, {"Env Amount", 0.5}}},

      {"chorus", "Gentle Width", "Quiet and wide, the bass left alone.", {}, {{"Amount", 0.3}, {"High-pass", 150}, {"@mix", 0.35}}},
      {"chorus", "Thick Ensemble", "Three voices, a little warm.", {}, {{"Mode", 1}, {"Amount", 0.5}, {"Warmth", 0.2}, {"@mix", 0.5}}},
      {"chorus", "Slow Vibrato", "Only the moving voice: the pitch drifts up and down.", {}, {{"Mode", 2}, {"Amount", 0.25}, {"@mix", 1}}},

      {"delay_tap", "Slapback", "One short repeat, 110 ms.", {}, {{"Mode", 0}, {"Time", 0.11}, {"@mix", 0.3}}},
      {"delay_tap", "Dotted Eighth", "One repeat a dotted eighth note later.", {}, {{"Mode", 1}, {"Sync", 12}, {"@mix", 0.35}}},
      {"delay_tap", "Quarter", "One repeat a quarter note later.", {}, {{"Mode", 1}, {"Sync", 13}, {"@mix", 0.35}}},

      // The rooms of the reverbs' own preset chips, by the same ops: listed with the others, not a second copy of their values.
      {"reverb", "Room", "The Room of the reverb's preset chip.", {{"preset", 1}}, {}},
      {"reverb", "Hall", "The Hall of the reverb's preset chip.", {{"preset", 2}}, {}},
      {"reverb", "Plate", "The Plate of the reverb's preset chip.", {{"preset", 3}}, {}},
      {"convolution", "Room", "The built-in room.", {{"ir", 1}}, {}},
      {"convolution", "Hall", "The built-in hall.", {{"ir", 2}}, {}},
      {"convolution", "Plate", "The built-in plate.", {{"ir", 3}}, {}},
      {"convolution", "Chamber", "The built-in chamber.", {{"ir", 4}}, {}},
      {"convolution", "Spring", "The built-in spring.", {{"ir", 5}}, {}},
    };
    for (const MultibandPreset& m : multibandCompressorPresets()) {  // MC.1: its own table (modules.cpp)
      FactoryPreset f{"multiband_compressor", std::string(m.name), std::string(m.description), {{"bands", static_cast<double>(m.bands)}}, {}};
      for (const MultibandPresetValue& v : m.values) f.controls.push_back({std::string(v.control), v.value});
      all.push_back(std::move(f));
    }
    return all;
  }();
  return kPresets;
}

namespace {

// ---- What is no control -------------------------------------------------------------------------------------------------
struct Structure {
  std::string_view module, name;
  double min, max;  // whole numbers
  ops::EditResult (*make)(const Project& p, IdSource& ids, DeviceId group, double value);
};
std::span<const Structure> structures() {
  static const Structure kStructures[] = {
      {"multiband_split", "bands", 2, kMultibandMaxBands,
       [](const Project& p, IdSource& ids, DeviceId g, double v) { return ops::setMultibandBands(p, ids, g, static_cast<uint32_t>(v)); }},
      {"multiband_compressor", "bands", 2, kMultibandMaxBands,
       [](const Project& p, IdSource& ids, DeviceId g, double v) { return ops::setMultibandBands(p, ids, g, static_cast<uint32_t>(v)); }},
      {"reverb", "preset", 1, 3,
       [](const Project& p, IdSource& ids, DeviceId g, double v) {
         ops::ReverbChange c;
         c.preset = static_cast<ReverbPreset>(static_cast<uint8_t>(v));
         return ops::setReverb(p, ids, g, c);
       }},
      {"convolution", "ir", 1, dsp::kConvBuiltinCount,
       [](const Project& p, IdSource&, DeviceId g, double v) { return ops::setConvolutionPreset(p, g, dsp::convBuiltinOf(v)); }},
  };
  return kStructures;
}

Error wrong(const FactoryPreset& f, const std::string& control, const std::string& why) {
  return Error{ErrorCode::InvalidArgument, "preset \"" + f.name + "\" of " + f.module + ": " + control + " " + why, {}};
}

const Device* inList(const std::vector<DevicePtr>& list, DeviceId id) {
  for (const DevicePtr& d : list)
    if (d->id == id) return d.get();
  return nullptr;
}

// The block of `blocks` a control's path names (the header's rules): its index, or what is wrong with it.
Result<size_t> controlAt(const FactoryPreset& f, const std::string& control, const std::vector<DevicePtr>& blocks) {
  std::vector<std::string_view> path;
  for (std::string_view rest = control;;) {
    const size_t s = rest.find('/');
    path.push_back(rest.substr(0, s));
    if (s == std::string_view::npos) break;
    rest.remove_prefix(s + 1);
  }
  std::string_view last = path.back();
  path.pop_back();
  const bool mix = last == "@mix", active = last == "@active";
  if (active) {
    if (path.empty()) return wrong(f, control, "names no group");
    last = path.back();
    path.pop_back();
  }
  const DeviceId root = blocks.front()->id;
  size_t found = blocks.size(), depth = 0, times = 0;
  for (size_t i = 1; i < blocks.size(); ++i) {
    const Device& d = *blocks[i];
    if (active ? !isGroupDevice(d) || d.name != last : mix ? !isGroupMixBlock(d) : !isValueDevice(d) || d.name != last) continue;
    size_t left = path.size(), levels = 0;
    for (const Device* g = d.group == root ? nullptr : inList(blocks, d.group); g != nullptr && levels <= kMaxGroupDepth;
         g = g->group == root ? nullptr : inList(blocks, g->group)) {
      ++levels;
      if (left > 0 && g->name == path[left - 1]) --left;
    }
    if (left > 0 || (mix && levels != path.size())) continue;  // (@mix: of the group named, never of one inside it)
    if (times > 0 && levels > depth) continue;
    times = times > 0 && levels == depth ? times + 1 : 1;
    depth = levels;
    found = i;
  }
  if (times == 0) return wrong(f, control, "is not a control of the module");
  if (times > 1) return wrong(f, control, "names " + std::to_string(times) + " controls");
  return found;
}

void setKnob(Device& d, double position) {
  for (DeviceValue& v : d.params)
    if (v.name == kValueParam) {
      v.value = position;
      return;
    }
  d.params.push_back(DeviceValue{std::string(kValueParam), position});
  std::sort(d.params.begin(), d.params.end(), [](const DeviceValue& a, const DeviceValue& b) { return a.name < b.name; });
}

}  // namespace

const FactoryPreset* findFactoryPreset(std::string_view module, std::string_view name) noexcept {
  for (const FactoryPreset& f : factoryPresets())
    if (f.module == module && f.name == name) return &f;
  return nullptr;
}

Result<BlockSet> factoryPresetBlocks(const FactoryPreset& f) {
  const ModuleInfo* m = findModule(f.module);
  if (m == nullptr || m->key != f.module) return wrong(f, "\"" + f.module + "\"", "is not a module's key");
  BlockSet set = moduleBlocks(m->kind);
  if (!f.structure.empty()) {  // on a project of its own, by the module's own ops
    IdSource ids;
    const Snapshot blank = makeDefaultProject(ids);
    ids.reserveThrough(maxEntityId(*blank));
    ops::detail::Steps k(*blank);
    const ops::EditResult pasted = ops::pasteBlocks(*blank, ids, blank->master->id, set);
    if (!pasted) return pasted.error();
    if (pasted->devices.empty()) return wrong(f, f.module, "could not be built");
    const DeviceId group = pasted->devices.front();
    PQ_DOC_TRY(k.add(pasted));
    for (const PresetValue& v : f.structure) {
      const Structure* s = nullptr;
      for (const Structure& x : structures())
        if (x.module == f.module && x.name == v.control) s = &x;
      if (s == nullptr) return wrong(f, v.control, "is no structure of the module");
      if (!(v.value >= s->min && v.value <= s->max) || v.value != std::floor(v.value)) return wrong(f, v.control, "is out of range");
      PQ_DOC_TRY(k.add(s->make(k.doc(), ids, group, v.value)));
    }
    Result<BlockSet> made = ops::copyBlocks(k.doc(), std::span<const DeviceId>(&group, 1));
    if (!made) return std::move(made).error();
    set = std::move(*made);
  }
  if (set.empty()) return wrong(f, f.module, "could not be built");
  for (const PresetValue& v : f.controls) {
    const Result<size_t> at = controlAt(f, v.control, set.devices);
    if (!at) return at.error();
    auto d = std::make_shared<Device>(*set.devices[*at]);
    if (isGroupDevice(*d)) {  // "@active"
      if (v.value != 0.0 && v.value != 1.0) return wrong(f, v.control, "is 0 or 1");
      d->active = v.value == 1.0;
    } else {
      const dsp::Curve* own = d->curve(kValueParam);
      const dsp::Curve c = own != nullptr ? *own : dsp::Curve{};  // (none of its own: 0 … 1 straight)
      const double position = std::clamp(dsp::curvePosition(c, dsp::curveOutput(c, v.value), 0.0), 0.0, 1.0);
      // What the knob then gives, against what was asked for: a value out of the range or between two steps is not taken quietly.
      const double got = dsp::evalCurveUnits(c, position), span = std::abs(c.max - c.min);
      if (!(std::abs(got - v.value) <= 1e-6 * std::max(1.0, span))) return wrong(f, v.control, "cannot be " + std::to_string(v.value));
      setKnob(*d, position);
    }
    set.devices[*at] = std::move(d);
  }
  return set;
}

// ---- The preset a module has ----------------------------------------------------------------------------------------------

// "<16 hex digits>|f|<name>" (f: a factory one, u: the user's).
std::string presetMarkText(const PresetMark& m) {
  if (m.name.empty()) return {};
  static constexpr char kHex[] = "0123456789abcdef";
  std::string s(16, '0');
  for (int i = 0; i < 16; ++i) s[static_cast<size_t>(15 - i)] = kHex[(m.content >> (4 * i)) & 15u];
  s += m.factory ? "|f|" : "|u|";
  return s + m.name;
}

std::optional<PresetMark> presetMarkOf(const Device& d) {
  const std::string& s = d.preset;
  if (s.size() < 20 || s[16] != '|' || s[18] != '|') return std::nullopt;
  PresetMark m;
  const auto r = std::from_chars(s.data(), s.data() + 16, m.content, 16);
  if (r.ec != std::errc{} || r.ptr != s.data() + 16) return std::nullopt;
  m.factory = s[17] == 'f';
  m.name = s.substr(19);
  return m;
}

namespace {

constexpr uint64_t mix(uint64_t h, uint64_t v) noexcept {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  h *= 0xFF51AFD7ED558CCDull;
  return h ^ (h >> 32);
}
uint64_t mix(uint64_t h, std::string_view s) noexcept {
  uint64_t f = 0xCBF29CE484222325ull;
  for (const char c : s) f = (f ^ static_cast<unsigned char>(c)) * 0x100000001B3ull;
  return mix(h, f ^ s.size());
}
// (Through a save and a load a double is the same; −0 and 0 are one value.)
uint64_t mix(uint64_t h, double v) noexcept { return mix(h, std::bit_cast<uint64_t>(v == 0.0 ? 0.0 : v)); }

uint64_t values(uint64_t h, const std::vector<DeviceValue>& list) noexcept {
  for (const DeviceValue& v : list) {
    if (mathFaceSetting(v.name) || strokeMarkSetting(v.name)) continue;
    h = mix(mix(h, v.name), v.value);
  }
  return mix(h, uint64_t{1});
}

// One block by itself.
uint64_t blockHash(const Device& d, bool root) noexcept {
  uint64_t h = mix(0x5052455345543031ull, d.patch);
  h = mix(h, d.module);
  if (!root) h = mix(mix(h, d.name), uint64_t{d.active});
  h = values(values(h, d.params), d.settings);
  for (const ControlCurve& c : d.curves) {
    h = mix(mix(mix(mix(h, c.param), c.curve.min), c.curve.max), c.curve.step);
    h = mix(h, (static_cast<uint64_t>(c.curve.output) << 32) | (static_cast<uint64_t>(c.curve.mode) << 16) | c.curve.segments);
    for (size_t i = 0; i <= c.curve.segments && i < c.curve.points.size(); ++i) h = mix(mix(h, c.curve.points[i].t), c.curve.points[i].y);
    for (size_t i = 0; i < c.curve.segments && i < c.curve.shapes.size(); ++i)
      h = mix(mix(h, static_cast<uint64_t>(c.curve.shapes[i].shape)), c.curve.shapes[i].bend);
  }
  if (d.meta)
    for (const MetaEntry& e : *d.meta) {
      h = mix(mix(h, e.path), e.instance.type);
      h = values(values(values(h, e.instance.params), e.instance.settings), e.instance.laneValues);
    }
  return h;
}

// Not part of a module's sound or of its presets: which of the EQ's chains is shown, a band an EQ brush painted.
bool leftOut(const Device& d) noexcept {
  return eqRole(d) == EqRole::EditChain || d.setting(kBandStrokesSetting) != nullptr;
}

// Adds what is inside each of `roots` (raw id → hash, set to the root's own) in one pass. A block's part is its hash with the
// names of the groups between it and the root; the parts are added, so their order in the list does not matter.
void addInside(const std::vector<DevicePtr>& list, std::unordered_map<uint32_t, uint64_t>& roots) {
  std::unordered_map<uint32_t, const Device*> byId;
  byId.reserve(list.size());
  for (const DevicePtr& d : list) byId.emplace(d->id.value, d.get());
  std::vector<std::pair<uint32_t, uint64_t>> parts;
  for (const DevicePtr& d : list) {
    if (!d->group.valid()) continue;
    parts.clear();
    bool out = leftOut(*d);
    uint64_t around = 0, own = 0;
    size_t depth = 0;
    const Device* at = d.get();
    while (!out && at->group.valid() && depth++ <= kMaxGroupDepth) {
      const uint32_t g = at->group.value;
      if (roots.count(g) != 0) {
        if (own == 0) own = blockHash(*d, false);
        parts.emplace_back(g, mix(own, around));
      }
      const auto it = byId.find(g);
      if (it == byId.end()) break;
      at = it->second;
      out = leftOut(*at);
      around = mix(around, at->name);
    }
    if (out) continue;
    for (const auto& [g, h] : parts) roots[g] += h;
  }
}

}  // namespace

uint64_t presetContent(const std::vector<DevicePtr>& list, DeviceId root) {
  const Device* r = inList(list, root);
  if (r == nullptr || isPluginDevice(*r)) return 0;
  std::unordered_map<uint32_t, uint64_t> h{{root.value, blockHash(*r, true)}};
  if (isGroupDevice(*r)) addInside(list, h);
  const uint64_t v = h.begin()->second;
  return v == 0 ? 1 : v;
}

std::unordered_map<uint32_t, PresetState> presetStates(const std::vector<DevicePtr>& list) {
  std::unordered_map<uint32_t, PresetState> out;
  std::unordered_map<uint32_t, uint64_t> now, then;
  bool groups = false;
  for (const DevicePtr& d : list) {
    if (d->preset.empty()) continue;
    std::optional<PresetMark> m = presetMarkOf(*d);
    if (!m) continue;
    if (m->content != 0 && !isPluginDevice(*d)) {
      now.emplace(d->id.value, blockHash(*d, true));
      then.emplace(d->id.value, m->content);
      groups = groups || isGroupDevice(*d);
    }
    out.emplace(d->id.value, PresetState{std::move(m->name), m->factory, false});
  }
  if (groups) addInside(list, now);
  for (const auto& [id, h] : now) out[id].modified = (h == 0 ? 1 : h) != then[id];
  return out;
}

}  // namespace pq::doc
