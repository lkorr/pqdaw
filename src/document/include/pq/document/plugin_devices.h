#pragma once

// PLUGIN DEVICES (VP.4; docs/plans/VP.md D3 "Block kind", "Params"; ARCHITECTURE "Plugin hosting"): the sixth kind of
// block, a hosted VST3 / CLAP plugin.
//
//   the device   Device::patch "plugin:<format>:<uid>" (kPluginDevicePrefix) with its description in Device::plugin
//                (model.h PluginRef: copied from the scanner's descriptor, so the project lowers without the plugin
//                installed). Kind Instrument (a MIDI track's: its notes reach it as events) or AudioEffect (any track,
//                any group that is not an instrument group: a plugin never runs per voice, checks.cpp). No settings,
//                no meta modules, no knob curves (its values are normalised 0 … 1).
//   params       every plugin param is addressable as the device param `p<id>` (pluginParamName; VST3 ParamID / clap_id,
//                stable across versions). Only the EXPOSED ones — with a value in Device::params, an automation lane,
//                a modulation wire or a control mapping (VP.9) — become params of the lowered patch (ParamSlots: knob
//                drags, automation and mappings are param writes; a change reaches the plugin as one point at offset 0
//                of the next block), at most kMaxExposedPluginParams (the lowest ids first), so a 2000-param synth
//                costs nothing for the ones nobody touches. A new exposed param is a structural change (a recompile of
//                its track's unit; the instance survives).
//   lowering     the device calls its own patch, pluginCalleePatch (lower.h "Plugins"): `in x` (an effect) → one
//                `plugin(slot, latency, x, sc, (id hi, id lo, p<id>)…)` atom → `out y`, its slot from LowerOptions::
//                pluginSlotOf (the link's PluginPool; none: the slot is a pass-through), its latency from LowerOptions::
//                pluginLatencyOf (the live instance's, else the descriptor's): the graph's PDC aligns it.
//
// Library-free; not RT code.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/model.h"
#include "pq/graph/patch.h"

namespace pq::doc {

inline constexpr std::string_view kPluginDevicePrefix = "plugin:";
inline constexpr uint32_t kMaxExposedPluginParams = 256;
inline constexpr uint32_t kNoPluginSlot = 0xFFFFFFFFu;
// VP.4b (Q?-VP-g): the refusal of an edit (or a file) that puts a plugin inside an instrument group, where it would run
// per voice (checks.cpp: after every structural command and on load).
inline constexpr std::string_view kPluginPerVoiceRefusal =
    "a plugin cannot run per voice: put it after the instrument group, not inside it";

bool isPluginDevicePatch(std::string_view patch) noexcept;
bool isPluginDevice(const Device& d) noexcept;
std::string pluginDevicePatch(std::string_view format, std::string_view uid);  // "plugin:<format>:<uid>"

// "p<id>" ↔ id.
std::string pluginParamName(uint32_t id);
std::optional<uint32_t> pluginParamId(std::string_view name) noexcept;

// A new plugin device (no id: the commands give it one): patch, kind (Instrument when `instrument`), description.
Device makePluginDevice(PluginRef ref, bool instrument);

// The exposed params of plugin device `d` on track `t` of `p` (the header comment), ids ascending, at most
// kMaxExposedPluginParams.
std::vector<uint32_t> exposedPluginParams(const Project& p, const Track& t, const Device& d);

// `p` with each listed plugin device's PluginRef::state set (a save writes the instances' states first and the project
// that names them: the history is not touched — undo never restores a plugin's state, Q?-VP-e). Shares every track
// without one.
Project withPluginStates(const Project& p, std::span<const std::pair<DeviceId, std::string>> states);

// The patch plugin device `d` plays (the header comment): named plugin__d<id>__<hash of what it is made from>, ports
// `x` (an effect; stereo audio), `sc` (a plugin with a sidechain), `y` (stereo audio); params `p<id>` [0 … 1] at the
// device's description's defaults.
graph::Patch pluginCalleePatch(const Device& d, std::span<const uint32_t> exposed, uint32_t slot, uint32_t latency);

}  // namespace pq::doc
