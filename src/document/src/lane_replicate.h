#pragma once

// SL.3 (docs/plans/SL.md "Every stereo-bound module runs per stereo lane"; pq/document/lower.h "Replicated groups"):
// the project the lowering reads, with every REPLICATED GROUP (lanes.h LaneWidths::replicated: a group bound to a
// left / right pair that a cable of N stereo lanes reaches) played once per lane. Nothing here is a second mechanism:
// the result is an ordinary project — the group's inside N times between `channel` picks and `pack` blocks, exactly what
// Unpack → N copies of the module → Pack would be — and the lowering lowers it as it lowers any project.
//
//   G (the group, its id, its place, its cables)           gets the mark kLaneReplicaSetting, loses kStereoInputSetting
//     In → channel(2k), channel(2k + 1) → pack → inner group k's main input          (lane k's pair)
//     inner group k = one INSTANCE: the members of G, every cable between them
//     inner group k's output → channel 0, channel 1 → pack → … → pack of all lanes → Out
//       (channel 1 of a mono signal is the signal: a module whose output is mono gives it on both channels of its lane)
//
// INSTANCE 0 is the document's own blocks and cables (their ids: their state, their taps and whatever names them stay);
// instance k ≥ 1 is a copy whose ids are base · k + the original's (LaneReplicas::base: a power of two above every id the
// lowering makes nodes from, so a copy's id — and with it its state key — is the same in every lowering until the
// project's ids pass the next power of two). The picks, packs, inner groups and their cables are HELPERS: stateless
// aliases with ids counted up from 8 · base (never the cable that closes a feedback loop: planWires takes them first).
//
// SHARED, not copied (one for all lanes):
//   controls        a value block. It is the module's setting: one knob, one runtime param, one automation lane, one
//                   ring, as on a plain stereo cable. Per lane it is what a control on a lane cable is (lower.h
//                   "Lane tabs", "Lane cables" CONTROLS: 2N channels, lane k's value on 2k and 2k + 1) — its lane offsets
//                   and live spread, a lane cable into it, and a cable from a block of the instances (lane k's signal
//                   packed onto lane k: a cable inside the module modulates per lane). Instance k reads channel 2k of it
//                   (of a control that is one value: that value), of a stereo control (model.h kValueStereoSetting) both 2k
//                   and 2k + 1. A control with no lane value and no cable into it is
//                   read directly (so a literal one still folds: lower.h "Structural value blocks").
//   analysers       a native engine that passes its input on untouched (meta::Type::analyser: the Stereo Image, the
//                   Phase Scope, the Spectrum …): one engine, and it shows what is HEARD there. Lanes that differ are
//                   wired into it one by one (cables into one input add) and the lowering gives their sum the gain of a
//                   Merge of N stereo lanes (LaneReplicas::analysers; BR25.A3): what a mixer behind the module plays. One
//                   signal for every lane (In when the lanes are only on the controls; what is played once, below) is
//                   wired once, as it is. What read its output reads, per lane, what drives its input.
//   what no lane reaches  (BR25.A2) when the lanes are only on the group's controls, In is one signal for every lane: a member that no
//                   control with lanes and no lane cable reaches, and that neither makes a signal of its own (noise, an
//                   oscillator) nor reads one that does, gives every lane the same. It is played once, in instance 0, and every
//                   instance reads it: a Convolution Reverb with eight lanes on Low Cut has one convolution and eight cuts.
// CABLES ACROSS THE GROUP'S EDGE:
//   into a block of the instances   a cable of the SAME N stereo lanes from the group's own track is split like In (lane k
//                                   to instance k: a lane cable as a sidechain); any other cable goes to every instance
//                                   as it is (a plain sidechain, a modulation source).
//   out of a block of the instances the lanes' signals packed in lane order as pairs (N stereo lanes: a Compressor's
//                                   reduction as a modulation source is per lane).
//   into a control, out of a control or an analyser: as they are.
//
// Cost: linear in the replicated groups' blocks and cables × N. Not RT code.

#include <cstdint>
#include <utility>
#include <vector>

#include "pq/document/ids.h"
#include "pq/document/lanes.h"

namespace pq::doc {

struct Project;

inline constexpr uint32_t kMaxReplicaLanes = 8;  // (a cable of stereo lanes has at most 8: lanes.h)

struct LaneReplicas {
  uint32_t base = 0;        // 0: nothing replicated. Ids ≥ base are the lowering's own
  uint32_t helperBase = 0;  // 8 · base: ids ≥ this are helpers
  struct Anchor {
    uint32_t id = 0;      // a helper cable
    uint32_t anchor = 0;  // the document cable it is part of, or the document block (group, control) it serves
  };
  std::vector<Anchor> helperWires;  // ascending id
  std::vector<WireId> dropped;      // document cables that have no cable in the result (they carry nothing): sorted
  bool any() const noexcept { return base != 0; }
  bool synthetic(uint32_t id) const noexcept { return base != 0 && id >= base; }
  bool helper(uint32_t id) const noexcept { return base != 0 && id >= helperBase; }
  // A copy's instance (1 … 7; 0: not a copy) and the id it is a copy of (any other id: itself).
  uint32_t lane(uint32_t id) const noexcept { return synthetic(id) && !helper(id) ? id / base : 0u; }
  uint32_t original(uint32_t id) const noexcept { return synthetic(id) && !helper(id) ? id % base : id; }
  uint32_t anchorOf(uint32_t helperWire) const noexcept;  // 0: not a helper cable
  // SL.5: the lane count N of the replicated group a block of the instances belongs to (instance 0's id or a copy's;
  // 0: none) — what a native engine's lane data is resolved over (lanes.h metaLaneData).
  std::vector<std::pair<uint32_t, uint32_t>> members;  // (document block id, N), ascending id
  uint32_t lanes(uint32_t id) const noexcept;
  // BR25.A3: the analysers into which the signals of N lanes are wired: the lowering merges them (× laneMergeGain).
  std::vector<std::pair<uint32_t, uint32_t>> analysers;  // (document block id, N), ascending id
  uint32_t analysedLanes(uint32_t id) const noexcept;    // 0: it hears one signal
};

// `out` = `p` with the outermost groups of widths.replicated replicated (widths: laneWidths(p)); `rep` describes the ids
// made. False (and nothing written): nothing to replicate, or it cannot be done — a group of more than
// kMaxReplicaLanes lanes, or the ids do not fit the lowering's node ids (a project whose ids passed ≈ 8 million):
// the caller then lowers `p` with the lanes merged before those groups (laneWidths(p, false); BR25.A).
bool replicateLanes(const Project& p, const LaneWidths& widths, Project& out, LaneReplicas& rep);

}  // namespace pq::doc
