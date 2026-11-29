#pragma once

// FD.2 (docs/plans/FD.md "Design"; SPEC §15 "lanes and the matrix"): LANE CABLES in the document. A lane cable is a
// cable whose signal is wider than stereo (N = 4, 8, 16 … channels: graph/infer.h's width; made by `pack` blocks — the
// Lanes and Pack modules). The compiler's type inference is the truth about widths, but it runs after the lowering,
// and two rules of the lowering depend on whether a cable is a lane cable (lower.h "Lane cables"), as does the look of
// a cable in the views. laneWidths ESTIMATES every wire's width from the document alone:
//
//   a wire          carries what its source gives: a block's output, a group's In terminal (what reaches the group's
//                   main input) or its output (what reaches its Out terminal), a track's own signal (2; a MIDI
//                   track's notes: 1), a mixer's output (2)
//   pack block      the sum of its inputs' widths (an unwired input: 1)
//   channel block   1
//   a native engine its first output's declared width (meta::OutputSpec: Noise mono, the Sampler stereo), or — the
//                   Wavetable, the Envelope and the analysers, whose output takes its width from what they read
//                   (they run per channel) — the widest thing that reaches it
//   any other atom block   the widest thing wired into it (atoms broadcast); nothing wired: 1
//   a value block   the widest LANE CABLE wired into its control from its own track (the control is then per lane), else
//                   1: a mono or stereo cable, and any cable from another track, gives the control its first channel
//                   (lower.h "Lane cables")
//   anything else   2 (a stock patch)
//
// solved as a fixpoint over the project's wires (a feedback loop converges: widths only grow, capped at
// graph::kMaxWidth). It is an upper estimate — where inference would refuse a mix of two widths it takes the larger —
// and exact for every circuit inference accepts whose blocks are the ones above.
//
// Cost: nothing when the project has no pack block and no channel block reading past the second channel (no cable can
// be wider than stereo and no group needs more: one pass over the devices); else linear in devices + wires per round,
// a handful of rounds. Not RT code.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/document/ids.h"

namespace pq::doc {

struct Project;
struct Device;

struct LaneWidths {
  // The wires estimated wider than stereo with their width, sorted by wire id.
  std::vector<std::pair<WireId, uint16_t>> wide;
  // The estimated width of wire `w` when it is a lane cable (> 2), else 0.
  uint16_t of(WireId w) const noexcept;
  // BOUND GROUPS (sorted by device id): the groups whose main input gets a cable their inside cannot take, with the
  // width N that input takes — the lowering has such a group play its input-bound variant (model.h
  // groupInWidthPatchText), so the compiler refuses the cable where the user sees it (the group's own input) instead of
  // some of its channels being read silently. A group has an input width when EVERY cable out of its In terminal ends
  //   - on a `channel` block (it reads In channel by channel: N = its highest index + 1 — the Utility's L and R: 2;
  //     Lanes: 2; a Merge / Unpack of N lanes: N), or
  //   - on an input of a native engine whose output width is declared (Noise, the Sampler: they take a mono or stereo
  //     signal: 2), or
  //   - (FD.4) on the main input of an active group inside it that has an input width by this rule (the Matrix: its In
  //     feeds its first Mix stage, a group whose In feeds N `channel` blocks),
  // and that N is ≥ 2; it is bound when what reaches its main input is wider than mono and not N wide. (A group that
  // also passes In on, or whose engine runs per channel — the Wavetable's and the Envelope's modules —, has none: lanes
  // pass.) FD.5: a group that DECLARES its input a stereo pair (the group setting kStereoInputSetting: the Compressor
  // and the Limiter, whose detector links left and right, and an EQ while its mode is L/R or M/S — ops::setEqMode keeps
  // it) takes 2 as well, and is bound while a lane cable reaches it: its left / right logic would read the first two
  // lanes and ignore the rest. (Not derived from the cables: the detector reads In through a sidechain mux, and an EQ in
  // Stereo mode still holds its unused L/R blocks.)
  std::vector<std::pair<DeviceId, uint16_t>> bound;
  uint16_t boundOf(DeviceId group) const noexcept;  // N, or 0: not bound
  // FD.5 (lane mask, below): the modules ON A LANE CABLE (sorted by device id) with its lane count N — a switched-on
  // group whose main input and Out terminal both carry N > 2 lanes, and a switched-on atom block (not pack / channel)
  // whose output does. These are the modules a lane mask applies to and the views draw the dots on.
  std::vector<std::pair<DeviceId, uint16_t>> on;
  uint16_t onOf(DeviceId module) const noexcept;  // N, or 0: not on a lane cable
  bool empty() const noexcept { return wide.empty() && bound.empty(); }
  friend bool operator==(const LaneWidths&, const LaneWidths&) = default;
};
LaneWidths laneWidths(const Project& p);

// FD.3 (modules.h "Spread", N on connect): the lane count a signal wired into `to`.`param` MEETS — walking forward
// from that input through value blocks, atom blocks and groups (into a group's main input: out of its In terminal;
// into its Out terminal: out of the group) to the first blocks that carry a lane cable now (the estimate above, of the
// project as it is: without the wire asked about). A Delay Tap's Time on a lane cable of 8: the control, the lerp
// behind it, then the delay line, which carries 8 lanes: 8. 0 when the document cannot tell: nothing ahead is a lane
// cable (a branch ends at a stereo signal, a mixer, a fixed-width block or after kAheadDepth blocks), or two branches
// meet different counts. Cost: laneWidths plus a walk over the blocks reached. Not RT code.
uint32_t laneWidthAhead(const Project& p, DeviceId to, std::string_view param);

// FD.9: N BELONGS TO THE CABLE. The modules that have an N (a lane count the user sets: Lanes, Merge, Unpack, Pack,
// Matrix, Spread — modules.h) and sit on the SAME LANE CABLE as `module`, `module` among them, sorted by id; empty when
// `module` is none of those. Which lane cable a module is on does not depend on any N (two modules set to different
// counts are exactly the case to find), so this is not the width estimate above but a walk of the same circuit by the
// same rules: a lane cable STARTS at the output of Lanes, Pack, Matrix or Spread, runs forward through everything that
// passes a width on (atom blocks, controls on their own track, groups from their main input to their In terminal and
// from their Out terminal on, engines that run per channel) and ENDS at the main input of Merge, Unpack or Matrix, at a
// `pack` / `channel` block, an engine or stock device of a fixed width, a mixer. Two cables that meet at one block are
// one cable (the feedback of a loop joining the signal it came from; a Spread's cable into the Time of a Delay Tap on
// the lanes). A mono or stereo signal joining a lane cable (an LFO into a control) is not a lane cable and joins
// nothing. The inside of those six modules is theirs: not walked. Cost: linear in devices + wires. Not RT code.
// ops::setLaneCount sets all of them in one step.
std::vector<DeviceId> laneCableModules(const Project& p, DeviceId module);
// FD.9: where the lane cable of `module` (as above) MEETS STEREO — what ops::wrapInLanes wraps. `in`: the cables that
// bring a stereo signal (the width estimate above) from outside the lane cable into it — into a block on it or into
// the main input of one of its modules — on its own track; not a mono signal and not a cable into a control (those join
// the lanes as they are). `out`: the cables from the lane cable into something that takes a stereo signal — a mixer, a
// stock device, an engine of a fixed width. Both sorted by id; empty when `module` has no N. A module set to N lanes
// on a plain stereo cable (no Lanes before it): `in` is the cable(s) that feed it or the loop it sits in, `out` the
// cable(s) on to the mixer.
struct LaneCableEdges {
  std::vector<WireId> in, out;
};
LaneCableEdges laneCableEdges(const Project& p, DeviceId module);

// FD.5: a group whose main input is a left / right pair by nature (1: yes): bound to stereo on a lane cable (above).
inline constexpr std::string_view kStereoInputSetting = "stereo_in";

// ---- Lane mask (FD.5; docs/plans/FD.md "FD.5"; lower.h "Lane mask") -------------------------------------------------
// Any module on a lane cable (LaneWidths::on) can be limited to some of its lanes: the others pass from its main input
// to its main output untouched and cost nothing. The mask is the device setting kLaneMaskSetting: a bit per lane that
// is OFF (bit i = lane i is not processed), so no setting / 0 is "every lane", and lanes a later, larger N adds are on.
// Bits at or above the cable's N are ignored (a smaller N keeps them: growing back restores the mask). Lanes from
// kMaxMaskLanes up are always processed (a setting is a double; lane cables have at most 16 lanes).
inline constexpr std::string_view kLaneMaskSetting = "lanes_off";
inline constexpr uint32_t kMaxMaskLanes = 32;
// The off bits of `d` (0: none, or no mask).
uint32_t laneMaskOff(const Device& d) noexcept;
// The off bits that count on a cable of `lanes` lanes (those below it).
constexpr uint32_t laneMaskOn(uint32_t off, uint32_t lanes) noexcept {
  return lanes >= kMaxMaskLanes ? off : off & ((uint32_t{1} << lanes) - 1u);
}

// ---- Lane tabs (FD.10 / FD.11; docs/plans/FD.md "FD.11"; lower.h "Lane tabs"; edit_ops.h "FD.10") ------------------
// A control of a module on a lane cable is one value — "All", the MASTER PAGE — plus optional per-lane OFFSETS: a value
// block (the controls of every module are value blocks) stores lane i's offset from All, in normalised knob space
// (−1 … 1), as the param kValueParam + "__l" + i ("value__l3"; laneParamName) beside its `value`, in Device::params
// like any param (saved, pasted, undone with it). Lane i plays
//     lane i = clamp01(All + spread i + offset i)      (knob position; then the control's curve, as All)
// — spread i is FD.12's (0 until then). No offset: the lane is All. Editing All moves every lane by the same amount
// (also under automation and macros); the clamp is at evaluation only, so All pushed to an edge and back gives the
// lanes' shape back. Only a value block's `value` has lanes, and only lanes below kMaxLaneTabs; a lane at or above the
// cable's N is ignored by the lowering (ops::setLaneCount drops those when N shrinks). Whether a block has lanes at all
// is decided by its MODULE: the block itself, or the innermost group holding it, on a lane cable (LaneWidths::on) —
// laneTabsWidth.
inline constexpr std::string_view kLaneParamSeparator = "__l";
inline constexpr uint32_t kMaxLaneTabs = 16;
// "value__l3" for ("value", 3).
std::string laneParamName(std::string_view param, uint32_t lane);
// Whether `name` is a lane offset's param (then `base` and `lane` are its parts; lane < kMaxLaneTabs).
bool parseLaneParam(std::string_view name, std::string_view& base, uint32_t& lane) noexcept;
// `name` without a lane suffix (itself when it has none).
std::string_view laneParamBase(std::string_view name) noexcept;
// The lanes of `d` that have an offset (bit i: lane i), any param.
uint32_t laneOffsetMask(const Device& d) noexcept;
// Lane `lane`'s offset of value block `d` (0: none).
double laneOffset(const Device& d, uint32_t lane);
// Lane `lane`'s knob position for All at `all`: clamp01(all + its offset).
double lanePosition(const Device& d, uint32_t lane, double all);
// The lane count N the controls of block `d` (on track list `list`, its own track's blocks) have tabs for: the N of
// `d` itself when it is on a lane cable (widths.on), else of the innermost group holding it that is; 0: none.
uint16_t laneTabsWidth(const LaneWidths& widths, const std::vector<std::shared_ptr<const Device>>& list, const Device& d);
// The value blocks whose controls belong to module `module` (lane tabs): the module itself when it is a value block,
// else every value block inside it at any depth; in list order. Empty: not found.
std::vector<const Device*> laneTabBlocks(const Project& p, DeviceId module);
// The lanes (bit i: lane i) for which some control of `module` has an offset (the tabs' "own values" mark).
uint32_t moduleLaneOffsets(const Project& p, DeviceId module);

// FD.5 (Q?-FD.3-c): where a width refusal INSIDE a module is shown. The compiler cuts the cable on which two lane counts
// meet; when that cable lies inside a group (both its ends are the group's blocks) the user sees nothing on the closed
// module. This walks back from wire `inner` along the cables that carry its lane count (the estimate above) to the
// cables that brought that count INTO the innermost group holding `inner` — from a block outside it, or into the
// group's own main input: a 4-lane Spread's cable into the Time of a Delay Tap on 8 lanes, not the Tap's inner
// time → delay cable. Empty when `inner` is not inside a group, is no lane cable, or nothing outside brought its
// width (the refusal then stays where the compiler put it). Error path only; not RT code.
std::vector<WireId> laneBlameOuter(const Project& p, const LaneWidths& widths, WireId inner);
// The reason on such a cable: "4 lanes into a module that runs 8 lanes: give both the same lane count (the N chip)";
// "" when `message` is not the compiler's "… ch(a) and ch(b) meet at …" with `cable` one of the two.
std::string laneCountRefusal(std::string_view message, uint32_t cable);

// The reason shown on a cable the compiler cut for its width (lower.h "Cut wires"), in the document's words, from the
// compiler's diagnostic `message` (graph/infer.cpp: "width mismatch: ch(8) into stereo input 'x' of …", "… ch(4) into
// ch(8) …", "… ch(8) and stereo meet at …"); "" when `message` is no width error (the caller keeps the diagnostic).
//   N lanes into a stereo input   "8 lanes into a stereo input: merge the lanes first (a Merge module)"
//   N lanes into a mono input     "8 lanes into a mono input: merge the lanes first (Merge), or take one lane (Unpack)"
//   into a module set to M lanes  "4 lanes into a module set to 8 lanes: set its lane count to 4"
//   stereo into such a module     "A stereo signal into a module set to 8 lanes: add a Lanes module before it and a Merge
//                                  after it (its menu: Wrap in Lanes / Merge), or set its lane count to 2"  (FD.9)
//   two widths at one block       "8 lanes and a stereo signal meet here: only a mono signal joins a lane cable …"
std::string laneRefusal(std::string_view message);

}  // namespace pq::doc
