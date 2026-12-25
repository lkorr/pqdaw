#pragma once

// PS.1: module presets. Two parts:
//
// FACTORY PRESETS: named configurations of built-in modules that ship with the program, read-only. One table
// (src/module_presets.cpp) that everything reads: the preset list on a module's title, the browser, the Tab picker, their
// searches. A row names controls, not ids or positions, in the control's own units, so a preset stays right when a module's
// inside or a knob's curve changes; what a row does not name keeps the module's default.
//
//   control    the names of blocks joined by '/': the last one a VALUE BLOCK's (Device::name), those before it groups around
//              it, outermost first; groups in between may be left out. The least deep match counts, two at that depth are an
//              error. "@mix": the module's own Mix (model.h isGroupMixBlock). "<group>/@active": that group on (1) or off (0).
//   value      in the units of the control's curve: dB for a gain, Hz, seconds, 0 … 1 for a percent, a menu's index.
//   structure  what is no control but an op on the module (its number of bands): the kinds structures() knows, done first.
//
// A row that does not fit its module (a name it does not have, a value out of range or between two steps) is an ERROR of
// factoryPresetBlocks, never skipped; a test builds every row.
//
// THE PRESET A MODULE HAS (Device::preset): its name, whether it was a factory one, and a hash of the module's contents as
// the preset left them, so the title can say "modified" and stops saying it when the values are back (an undo, a knob turned
// back). presetStates works it out for all modules of a track in one pass.
//
// Not RT code.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/model.h"

namespace pq::doc {

struct PresetValue {
  std::string control;
  double value = 0.0;
};
struct FactoryPreset {
  std::string module;       // ModuleInfo::key
  std::string name;         // unique in its module; a file name without '.', '/', '\\' or ':'
  std::string description;  // one sentence
  std::vector<PresetValue> structure;
  std::vector<PresetValue> controls;
};
// Every factory preset, by module in table order.
const std::vector<FactoryPreset>& factoryPresets();
const FactoryPreset* findFactoryPreset(std::string_view module, std::string_view name) noexcept;
// The module with the preset's values (ids of its own, the group first, as moduleBlocks: placing it gives fresh ones). Errors: InvalidArgument, naming the
// module, the preset and the control.
Result<BlockSet> factoryPresetBlocks(const FactoryPreset& preset);

// Device::preset, taken apart ("": none). `content` 0: not known (a plugin's sound is not in the document): never "modified".
struct PresetMark {
  std::string name;
  bool factory = false;
  uint64_t content = 0;
};
std::string presetMarkText(const PresetMark& m);
std::optional<PresetMark> presetMarkOf(const Device& d);

struct PresetState {
  std::string name;
  bool factory = false;
  bool modified = false;
};
// A hash of what `root` of `list` holds: every block inside it (names, on / off, values, settings, curves; not ids, places, the
// order in the list, panels, the root's own name and on / off, or what only the view shows). Cables and the data of native
// engines (a drawn table, an impulse response) are not in it.
uint64_t presetContent(const std::vector<DevicePtr>& list, DeviceId root);
// The state of every device of `list` that has a preset, by raw id. Nothing is computed when none has.
std::unordered_map<uint32_t, PresetState> presetStates(const std::vector<DevicePtr>& list);

}  // namespace pq::doc
