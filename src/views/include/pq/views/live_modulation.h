#pragma once

// bug-mod-ghost: the MODULATION GHOSTS' data — where live modulation has each modulated param NOW, for every host
// (the Device view, panel windows, the project patch and circuit canvases) and every control that shows a param.
//
//   source     ViewContext::modulationSource (the app: the driven controls' display rings, ModulationSource::
//              readModulationNow — the newest value of each, per voice the newest voice's; nothing is accumulated or
//              consumed, so the rings' sweeps are untouched. AQ.8: a ring is written only while it is asked for).
//   targets    every control a wire drives (drivesControl; a macro's mapping is the macro's knob, not modulation), with
//              the domain its tap is in (lower.h "Modulation wires": knob position, the curve's units, the DSP units),
//              rebuilt when the cables' ends change (ViewContext::wireEnds).
//   refresh    at most once per UI frame whoever asks (every visible face's frame tick asks; the first in a frame
//              reads, the rest share it), and only while the source is live — plus one read after it stops, so the
//              ghosts go. AQ.8: it reads the targets a host on screen SHOWS (ModulationScope: a panel's group, an
//              engine's device; for kShownSeconds after the host last asked) and no others: the engine computes what is
//              asked for, for every voice, so a panel must not cost the modulated knobs of the whole song. AQ.6: each
//              target knows when its value last changed, and a host asks for the newest change among its own, so another
//              panel's LFO repaints nothing here. Nothing polls while idle.
//   ghost      ghostPosition(): a control's knob position `pos` moved by its param's tap now, through the control's
//              curve — the position a ghost draws. nullopt: not modulated, or the modulation has it at the knob.
//
// UI thread only. Not RT code (the audio side writes a ring that is asked for, one load of it per block else).

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/dsp/curve.h"
#include "pq/views/device_chain/wiring.h"
#include "pq/views/modulation_scope.h"

namespace pq::views {

class ViewContext;

namespace devices {
struct ParamInfo;
}

class LiveModulation {
public:
  explicit LiveModulation(ViewContext& ctx) : ctx_(ctx) {}

  // Reads the source when a frame has passed since the last read and it is live (or was lit at the last read). A host
  // that does not say what it shows gets every target. Returns serial().
  uint64_t refresh() {
    (void)refresh(everything_, 0, [](doc::DeviceId) { return true; });
    return serial_;
  }
  // Whether ghosts may show or move: the source is live, or the last read had any param off its knob (the read after
  // the stop clears them).
  bool live() const;
  uint64_t serial() const noexcept { return serial_; }
  // AQ.6: refresh() for a host that shows only some of the targets, those whose device `mine(id)` accepts: a serial that
  // moves when one of them did (or every one: other cables, the source gone). `scope` is the host's own cache; `mine` is
  // asked again when the targets or `key` (what else its answer depends on) change.
  template <class Mine>
  uint64_t refresh(ModulationScope& scope, uint64_t key, const Mine& mine) {
    syncTargets();
    if (scope.targets != targetsGen_ || scope.key != key) {
      scope.targets = targetsGen_;
      scope.key = key;
      scope.own.clear();
      for (uint32_t i = 0; i < targets_.size(); ++i)
        if (mine(targets_[i].device)) scope.own.push_back(i);
    }
    read(scope.own);
    uint64_t at = allMoved_;
    for (const uint32_t i : scope.own) at = std::max(at, moved_[i]);
    return at;
  }

  // The tap of (device, param) now (its domain's delta from the knob) — nullopt: not modulated, unknown, or exactly 0.
  struct Now {
    float delta = 0.0f;
    uint8_t law = 0;  // 0 Depth wires (knob position), 1 Raw wires (GU.1: position, or a linear curve's units), 2 MX.5:
                      // Depth wires on a number curve (lower.h depthInUnits: its units)
  };
  std::optional<Now> now(doc::DeviceId device, std::string_view param) const;
  // Whether a wire drives (device, param) (a ghost may appear on it).
  bool modulated(doc::DeviceId device, std::string_view param) const;
  // CP.13a: whether what is on screen of (device, param) would stand still if its cables did: its value changed within
  // kStillSeconds, or it has not been on screen for that long yet. (Most cables of a patch bring a value that never moves.)
  // Asked at the ticks of a host, and only for what lies in its visible part: not asked for kShownSeconds, it was out of sight.
  bool moves(doc::DeviceId device, std::string_view param);

  // The ghost of a control at knob position `pos` on curve `curve` (its param's ParamInfo for the DSP domain; null:
  // the curve alone). nullopt: no ghost (not modulated, or within 1e-5 of `pos`).
  std::optional<double> ghostPosition(doc::DeviceId device, std::string_view param, double pos, const dsp::Curve& curve,
                                      const devices::ParamInfo* info = nullptr) const;

  // Tests: reads of the source so far, the targets there are, those the last read asked for.
  uint64_t reads() const noexcept { return reads_; }
  size_t shownCount() const noexcept { return shown_.size(); }
  size_t targetCount() const {
    syncTargets();
    return targets_.size();
  }
  // The minimum time between two reads (seconds): one UI frame at 120 Hz, so every face of one frame shares a read.
  static constexpr double kFrameSeconds = 1.0 / 120.0;
  // AQ.8: how long a target is read after a host that shows it last asked (a host asks at every tick of its own).
  static constexpr double kShownSeconds = 0.5;
  static constexpr double kStillSeconds = 10.0;  // (as TapActivity::kHoldSeconds: a slow square)

private:
  struct Target {
    doc::DeviceId device;
    std::string param;
    uint8_t law = 0;
  };
  void syncTargets() const;
  // Reads the source for `own` (indexes into targets_, shown by the host that asks) and what other hosts show.
  void read(std::span<const uint32_t> own);
  const Target* find(doc::DeviceId device, std::string_view param, size_t* index = nullptr) const;

  ViewContext& ctx_;
  mutable uint64_t endsOf_ = 0;       // ViewContext::wireEnds the targets were made for (0: never)
  mutable const void* libOf_ = nullptr;  // … with this device library
  mutable uint64_t targetsGen_ = 0;   // moves with every remake (from 1)
  mutable std::vector<Target> targets_;
  // CP.1: (device, target index) sorted by device: find() is asked for every shown control of every face each repaint.
  mutable std::vector<std::pair<doc::DeviceId, uint32_t>> byDevice_;
  std::vector<ModSweep> values_;          // per target of valuesFor_: the last read's (unknown: nobody shows it)
  uint64_t valuesFor_ = 0;                // targetsGen_
  // AQ.8: per target, when a host that shows it last asked; the targets read, in order, and the read's query and answer.
  std::vector<double> shownAt_;
  std::vector<double> changedAt_;         // CP.13a: when its value last changed
  std::vector<double> askedAt_, inViewAt_;  // … when moves() was last asked for it, and since when it is without a gap
  std::vector<uint32_t> shown_;
  std::vector<ModTarget> query_;
  std::vector<ModSweep> fresh_;
  bool shownStale_ = false;               // a target came on screen since shown_ was made
  ModulationScope everything_;            // refresh() without a scope
  std::vector<uint64_t> moved_;           // AQ.6: per target, serial_ when its value last changed (0: not yet)
  uint64_t allMoved_ = 0;                 // … when every one's last did at once (other targets, the source gone)
  double lastRead_ = -1.0;
  bool lit_ = false;
  uint64_t serial_ = 0, reads_ = 0;
};

}  // namespace pq::views
