#pragma once

// Plugin descriptors (VP.3, docs/plans/VP.md D3): what the scanner learns about one plugin class in a VST3 / CLAP file,
// cached on disk (scanner.h) and, from VP.4, in the document so a project lowers without the plugin installed.
// Plain data, any thread.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "pq/core/result.h"

namespace pq::plugins {

enum class PluginFormat : uint8_t { Vst3, Clap };
enum class PluginCategory : uint8_t { Instrument, Effect };

std::string_view formatName(PluginFormat f) noexcept;  // "vst3" | "clap"

// Infinite tail (VST3 kInfiniteTail, CLAP UINT32_MAX): units with this plugin are never idle-skipped.
inline constexpr uint32_t kInfiniteTail = 0xFFFFFFFFu;

struct ParamInfo {
  enum Flags : uint32_t { Automatable = 1, Hidden = 2, ReadOnly = 4, Bypass = 8 };
  uint32_t id = 0;          // VST3 ParamID / clap_id: stable across versions of the plugin
  std::string name;
  double defaultValue = 0;  // normalised 0 … 1
  double minValue = 0;      // the plugin's own range (CLAP); VST3: 0 … 1
  double maxValue = 1;
  int32_t steps = 0;        // 0 = continuous; n = n + 1 discrete values
  uint32_t flags = 0;
};

struct PluginDescriptor {
  PluginFormat format = PluginFormat::Vst3;
  std::string uid;          // VST3: the class TUID as 32 hex digits; CLAP: the plugin id
  std::string name;
  std::string vendor;
  std::string version;
  std::string path;         // the file (or .vst3 bundle) the class lives in, UTF-8
  PluginCategory category = PluginCategory::Effect;
  uint32_t mainIn = 0;      // main input channels (0: none)
  uint32_t mainOut = 0;
  uint32_t sidechainIn = 0; // channels of the first non-main audio input
  uint32_t noteIn = 0;      // note / event input ports
  bool hasEditor = false;
  bool noteExpressionTuning = false;  // VST3 kTuningTypeID offered / CLAP note dialect (tuning expression)
  // VP.13a (review M2): the plugin is known to follow the tuning expression, so pitch out Tuning is its default: a
  // VST3 that offers kTuningTypeID; a CLAP the scanner heard move its pitch by one (scanner.cpp
  // hearsTuningExpression). An unverified CLAP note-dialect plugin defaults to MPE (Tuning stays selectable).
  bool noteTuningVerified = false;
  // VP.6: the user's "always in a window" flag (an editor that misbehaves projected into its node): not scanned, set
  // through setWindowEditor and kept when the file is scanned again.
  bool windowEditor = false;
  uint32_t latency = 0;     // frames at 48 kHz / 512, as the scanner activated it
  uint32_t tail = 0;        // frames; kInfiniteTail = never silent
  std::vector<ParamInfo> params;

  // Identity key in the cache and (VP.4) in the document: "<format>:<uid>".
  std::string key() const;
};

// PB.1: which descriptors are copies of one plugin (several folders / formats), so the browser can show one row per
// plugin (PB.2). Two copies are one plugin when they have the same key() (the same plugin in another folder) or the
// same vendor and name, ASCII case-insensitive, non-empty name (across VST3 / CLAP); transitively. Returns, for each
// descriptor, its group: the index of the group's first descriptor in `ds` (out[i] == i: i is the first copy).
// Not RT-safe.
std::vector<uint32_t> groupCopies(const std::vector<PluginDescriptor>& ds);

// JSON (the scanner child's output and the cache). Not RT-safe.
std::string toJson(const std::vector<PluginDescriptor>& ds);
Result<std::vector<PluginDescriptor>> descriptorsFromJson(std::string_view json);

}  // namespace pq::plugins
