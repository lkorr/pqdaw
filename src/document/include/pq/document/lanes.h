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
// SWITCHED-OFF BLOCKS (CP.8) count as what the lowering plays of them (lower.h "Free devices", "The main path"), not as what
// their inside would give:
//   on its track's main path   the path runs past it: the link into it is as wide as the link out of it; its other cables
//                              carry nothing (a mono silence)
//   anywhere else              its main input passes to its main output at any width, lanes too (a stereo cable that joins
//                              lanes there is fanned out as at any block); its other cables carry nothing, and neither does
//                              one whose main input takes no signal of that shape (main_path.h mainInputPasses)
//   inside a switched-off group   nothing
// (A Matrix switched off passes the stereo signal it got: the Merge behind it gets a stereo cable, fanned out to its lanes,
// not the lanes the Matrix would have made.)
//
// Cost: nothing when the project has no pack block and no channel block reading past the second channel (no cable can
// be wider than stereo and no group needs more: one pass over the devices); else linear in devices + wires per round,
// a handful of rounds. Not RT code.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/document/ids.h"
#include "pq/document/model.h"  // (SL.5: DeviceValue, MetaInstance in spans)
#include "pq/meta/data.h"

namespace pq::meta {
struct Type;
}

namespace pq::doc {

struct Project;
struct Device;
struct DeviceValue;
struct MetaInstance;
enum class SpreadShape : uint8_t;  // modules.h (FD.3)

// ---- SL.1 (docs/plans/SL.md "Design"): STEREO LANES ------------------------------------------------------------------
// A lane cable is a plain cable of W channels in one of two KINDS:
//   mono lanes    lane k is channel k;                                             N = W lanes
//   stereo lanes  lane k is the channel pair (2k, 2k + 1) — its left and right;    N = W / 2 lanes
// The kind is the CABLE's, like N: the lane modules that make and end the cable (Lanes, Merge, Unpack, Pack, Matrix,
// Spread — modules.h) carry the group setting kLaneStereoSetting (1: stereo lanes; none: mono), set over the whole
// cable in one step by ops::setLaneStereo, and their kLaneCountSetting is N in LANES either way. The width alone cannot
// tell 8 mono lanes from 4 stereo lanes, so the estimate below follows the kind along the cable (LaneWidths::shapeOf /
// onShape) and reports the cables where the two kinds meet (LaneWidths::conflicts: refused, lower.h "Lane cables").
// EVERYTHING that is "per lane" — a lane mask's bits, a control's lane offsets and spread, the Spread module's values,
// the Matrix's mix and delay times, Pack / Unpack jacks, the views' tabs and dots — indexes LANES and reaches a lane's
// channels through LaneShape (laneChannels): never `/ 2` on its own.
inline constexpr std::string_view kLaneStereoSetting = "lanes_stereo";
// The channels of one lane: `count` (1 or 2) from `first`; iterable (for (uint16_t c : laneChannels(shape, k)) …).
struct LaneChannels {
  uint16_t first = 0, count = 0;
  struct Iterator {
    uint16_t at = 0;
    constexpr uint16_t operator*() const noexcept { return at; }
    constexpr Iterator& operator++() noexcept { return ++at, *this; }
    friend constexpr bool operator==(const Iterator&, const Iterator&) = default;
  };
  constexpr Iterator begin() const noexcept { return {first}; }
  constexpr Iterator end() const noexcept { return {static_cast<uint16_t>(first + count)}; }
  friend constexpr bool operator==(const LaneChannels&, const LaneChannels&) = default;
};
// The shape of a lane cable: its lane count N and its kind. lanes 0: not a lane cable.
struct LaneShape {
  uint16_t lanes = 0;
  bool stereo = false;
  constexpr bool valid() const noexcept { return lanes != 0; }
  constexpr uint16_t perLane() const noexcept { return stereo ? uint16_t{2} : uint16_t{1}; }
  // W: the cable's width in channels.
  constexpr uint16_t channels() const noexcept { return static_cast<uint16_t>(lanes * perLane()); }
  // Lane `lane`'s channels (mono: {lane}; stereo: {2·lane, 2·lane + 1} = its L, R).
  constexpr LaneChannels of(uint32_t lane) const noexcept { return {static_cast<uint16_t>(lane * perLane()), perLane()}; }
  // The lane channel `channel` belongs to.
  constexpr uint32_t laneOf(uint32_t channel) const noexcept { return channel / perLane(); }
  // The shape of a cable `channels` wide of kind `stereo` (an odd width cannot be stereo lanes: mono lanes).
  static constexpr LaneShape ofWidth(uint32_t channels, bool stereo) noexcept {
    const bool st = stereo && channels % 2 == 0;
    return {static_cast<uint16_t>(st ? channels / 2 : channels), st};
  }
  friend constexpr bool operator==(const LaneShape&, const LaneShape&) = default;
};
// THE lane → channels helper (shape.of(lane)).
constexpr LaneChannels laneChannels(const LaneShape& shape, uint32_t lane) noexcept { return shape.of(lane); }
// Whether (N, kind) is a lane cable the lane modules make: any N of 1 … 16 mono or 1 … 8 stereo lanes (BR22.E; 16
// channels at most).
constexpr bool laneShapeValid(uint32_t lanes, bool stereo) noexcept { return lanes >= 1 && lanes <= (stereo ? 8u : 16u); }
// BR22.E: which ear a MONO lane belongs to where stereo is fanned out to lanes and lanes are merged to stereo: the lanes
// alternate left, right, left … (an even N: the even lanes left, the odd ones right); an odd N has a MIDDLE lane, which
// is both ears' (from stereo it gets (L + R) / 2, into stereo it goes to both × 1 / √2), and the others alternate past it:
// 3: L M R; 5: L R M L R; 7: L R L M R L R; 1: M.
enum class LaneEar : uint8_t { Left = 0, Right, Both };
constexpr LaneEar laneEar(uint32_t lanes, uint32_t lane) noexcept {
  const uint32_t mid = lanes % 2 != 0 ? lanes / 2 : lanes;
  return lane == mid ? LaneEar::Both : static_cast<LaneEar>((lane < mid ? lane : lane - 1) & 1u);
}
inline constexpr uint32_t kMaxStereoLaneCount = 8;
// Whether device `d` (a lane module's group) carries the stereo-lanes setting.
bool laneStereoOf(const Device& d) noexcept;

struct LaneWidths {
  // The wires estimated wider than stereo with their width IN CHANNELS, sorted by wire id.
  std::vector<std::pair<WireId, uint16_t>> wide;
  // The estimated width (channels) of wire `w` when it is a lane cable (> 2), else 0.
  uint16_t of(WireId w) const noexcept;
  // SL.1: the wires of `wide` that are STEREO-LANE cables (sorted by wire id), and a wire's shape — its lane count N
  // and kind ({0, false}: no lane cable). A cable's kind is that of the lane module that made it (Lanes, Pack, Matrix,
  // Spread: kLaneStereoSetting; a block inside a lane module: that module's) and passes on with the width: through atom
  // blocks, controls and groups. A cable from a bare `pack` block outside every lane module has no kind: it counts as
  // mono lanes here and conflicts with neither kind.
  std::vector<WireId> stereoWires;
  LaneShape shapeOf(WireId w) const noexcept;
  // SL.1: the cables on which a mono-lane cable MEETS a stereo-lane cable (sorted by wire id): a lane cable into the
  // lane input of a Merge, an Unpack or a Matrix of the other kind, into a block inside a lane module of the other
  // kind, or joining a lane cable of the other kind at one block (the cable that arrives second, walking from the
  // cables' sources in device and wire order). The lowering leaves these out — Refused / LaneKind (lower.h "Lane
  // cables") — and the kinds here are those of the project without them.
  std::vector<WireId> conflicts;
  // BR25.A2: the lane cables into a CONTROL (sorted by wire id) of a module that would have to run once per lane for them
  // (`replicated` below) and cannot: it holds a hosted plugin, there are more than 8 lanes, its lane cables have different
  // numbers of lanes, or the lanes are made inside it. Left out by the lowering like `conflicts` (Refused / LaneControl);
  // the widths here are those of the project without them.
  std::vector<WireId> refused;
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
  // and that N is ≥ 2; it is bound when what reaches its main input is wider than mono and not N wide — BR.Z2: nor a
  // stereo signal into N > 2: that is fanned out (`fanned` below). (A group that
  // also passes In on, or whose engine runs per channel — the Wavetable's and the Envelope's modules —, has none: lanes
  // pass.) FD.5: a group that DECLARES its input a stereo pair (the group setting kStereoInputSetting: the Compressor
  // and the Limiter, whose detector links left and right, and an EQ while its mode is L/R or M/S — ops::setEqMode keeps
  // it) takes 2 as well: its left / right logic would read the first two lanes of a lane cable and ignore the rest. (Not
  // derived from the cables: the detector reads In through a sidechain mux, and an EQ in Stereo mode still holds its
  // unused L/R blocks.)
  // BR25.A: a group that takes 2 is bound only when that 2 is a lane count of its own (a Merge, an Unpack or a Matrix of
  // 2 mono lanes or 1 stereo lane): anywhere else the pair is LEFT and RIGHT, and lanes are never refused there — they
  // run through it one by one (stereo lanes: `replicated`) or are merged before it (`merged`).
  std::vector<std::pair<DeviceId, uint16_t>> bound;
  uint16_t boundOf(DeviceId group) const noexcept;  // N, or 0: not bound
  // BR25.A (ticket 2026-12-23_23-39-19 "this shouldn't be refused"): MERGED cables (sorted by wire id) with their width W
  // in channels — the lane cables that end where ONE STEREO SIGNAL is taken, whatever takes it:
  //   - the main input of a group that takes a left / right pair (2 by the rule of `bound`, a `channel` block of its own
  //     or its declaration behind it) and does not run per lane: every such group on mono lanes (the Stereo Imager, the
  //     Convolution Reverb, the Compressor, the Utility, a Lanes module), and on stereo lanes one that cannot be run per
  //     lane (`replicated` below: a lane module, the Reverb, a group holding a plugin). A group that only passes its In
  //     on, to a group or an engine inside it, is not one: the lanes go in and are merged where they are read;
  //   - the main input of a group inside a module that declares such a pair, when the cable comes from outside that module and
  //     the module runs once: its Sidechain input (the Compressor, the Envelope Follower, the Auto Filter ...);
  //   - a signal input of a block whose output has a fixed width (a hosted plugin, Noise, the Sampler, a Send node);
  //   - a mixer (the end of a track's path or any other cable into it, its own track's or another's), a return's bus,
  //     an Audio In.
  // The lowering merges the cable's lanes to left / right before it, the circuit of a Merge module of N lanes put on that
  // cable (laneEar, modules.h laneMergeGain; devices.h laneMergePatch): the inverse of `fanned` below, and the same signal
  // as if the user had put the Merge there. A lane keeps the ear a Matrix or a Spread gave it. The device then runs once,
  // on the sum. A cable into a control is never merged (one value per lane). Not merged, and refused: a cable of N lanes
  // into a lane module set to another number, two lane counts meeting at one block, a block that takes one channel.
  std::vector<std::pair<WireId, uint16_t>> merged;
  uint16_t mergeOf(WireId w) const noexcept;  // W, or 0: not merged
  // BR25.A: the switched-on groups (sorted) whose main input carries lanes (W channels) and whose output does not (they
  // are merged inside it): the dry signal of their Mix is merged as well (lower.h "Group Mix").
  std::vector<std::pair<DeviceId, uint16_t>> narrowed;
  uint16_t narrowOf(DeviceId group) const noexcept;  // W, or 0
  // BR25.A2: the other way round: the switched-on groups with a Mix (sorted) whose main input is one stereo signal while their
  // output has W channels (lanes on a Saturator's Drive): the dry signal of the Mix is given to the lanes as in `fanned`.
  std::vector<std::pair<DeviceId, uint16_t>> widened;
  uint16_t widenOf(DeviceId group) const noexcept;  // W, or 0
  // BR.Z2 (user 2026-12-07 "it should just auto convert … depending on the topology"; reverses FD.9's refusal): FANNED
  // cables (sorted by wire id) with the width W in channels they are fanned out to — a STEREO cable (estimated 2
  // channels; from its own track or another) into a signal input where W > 2 channels are expected (BR22.E: any W, and a lane module of 1 lane):
  //   - the main input of a group that reads its In at W channels (the rule of `bound`: a Matrix, a Merge, an Unpack of
  //     N lanes) while nothing wider than stereo reaches it — such a group is then NOT bound, and its In terminal
  //     carries W;
  //   - any input of a block or group side that carries a lane cable of W channels (a stereo cable joining a lane cable
  //     at an atom block, at a Delay Tap on the lanes, at a module that runs per stereo lane, a loop's feedback sum).
  // The lowering gives every lane pair the cable's (left, right) — pack(L, R, L, R, …), exactly what the Lanes module
  // makes of a stereo signal (mono lanes: by laneEar; stereo lanes: the pair on every lane); a
  // MONO cable needs nothing (the compiler broadcasts it). No op is scheduled for it (`pack` / `channel` are aliases).
  // The cable itself stays a plain one (not in `wide`). Not fanned: a cable into a control (its first channel, as
  // before; BR25.A2: but into one that takes left and right, kValueStereoSetting, beside lanes: an Auto Filter's stereo LFO on the
  // Frequency with lanes), into a `pack` input or a fixed-width engine. Two lane cables of different widths meeting are refused as
  // before.
  // BR25.A2: also (and those are in `wide`) cables of N MONO lanes given to N STEREO lanes, W = 2N, lane k on both channels of
  // lane k: into a control of a module that runs on N stereo lanes (lane k's value: no conflict of kinds), and into the main input of
  // one that runs once per lane for the N lanes on its controls (`replicated`).
  std::vector<std::pair<WireId, uint16_t>> fanned;
  uint16_t fanOf(WireId w) const noexcept;  // W, or 0: not fanned
  // SL.3 (docs/plans/SL.md "Every stereo-bound module runs per stereo lane"; lower.h "Replicated groups"): REPLICATED
  // GROUPS (sorted by device id) with their lane count N — the groups bound to a LEFT / RIGHT PAIR (they declare
  // kStereoInputSetting, or a `channel` block reads their In terminal and every cable out of it ends as `bound` says, at
  // 2) whose main input gets a cable of N STEREO lanes: the lowering plays the group's inside once per lane, on that
  // lane's pair, and gives its N outputs back as N stereo lanes. So here such a group is not bound, what leaves it is
  // as wide as what reaches it and of the same kind (it is ON the lane cable: `on`, lane mask, lane tabs), and the
  // estimate of the cables INSIDE it is the lane cable's wherever In's signal is passed on (2N channels: N instances of
  // a stereo signal). A group inside a replicated group may be listed too (the lowering replicates the outermost).
  // BR25.A2 (ticket 2026-12-23_23-39-19): LANES ON A CONTROL do the same to such a module when they reach the place where it
  // takes left and right apart: a `pack` inside it that puts the two sides together again (a Utility's Gain: N lefts,
  // then N rights would come out, which is no order of lanes) or a `channel` pick (one lane of the N would be heard). It then
  // runs once per lane, run k with lane k's value (a cable of N mono or N stereo lanes), and gives N stereo lanes. Its main
  // input: a stereo signal goes to every run, N mono lanes to run k as its signal (both in `fanned`: 2N). A module
  // whose lanes meet no such place (the Compressor, the Saturator) runs once, on N channels.
  // Lanes on a group's own Mix (lower.h "Group Mix") do it too, in any group whose output is one stereo signal: dry and wet are
  // the same for every lane, only their share is not.
  std::vector<std::pair<DeviceId, uint16_t>> replicated;
  uint16_t replicatedOf(DeviceId group) const noexcept;  // N, or 0: not replicated
  // FD.5 (lane mask, below): the modules ON A LANE CABLE (sorted by device id) with its lane count N — a switched-on
  // group whose main input and Out terminal both carry the same lane cable (wider than stereo), and a switched-on atom
  // block (not pack / channel) whose output does. These are the modules a lane mask applies to and the views draw the
  // dots on. SL.1: N counts LANES (a stereo-lane cable of 16 channels: 8); `stereoOn` (sorted) are those of them on a
  // stereo-lane cable; onShape gives both. BR20.B: also a switched-on group (not a lane module) whose main input carries
  // mono or stereo while a lane cable from OUTSIDE it reaches a block inside it (a control: a Matrix's lanes onto a
  // Phase Accumulator's Frequency) and its Out terminal carries that cable's width.
  std::vector<std::pair<DeviceId, uint16_t>> on;
  std::vector<DeviceId> stereoOn;
  uint16_t onOf(DeviceId module) const noexcept;  // N lanes, or 0: not on a lane cable
  LaneShape onShape(DeviceId module) const noexcept;  // {0, false}: not on a lane cable
  // VS.11 (kChannelWholeSetting): the `channel` blocks (sorted) that read a cable of MONO lanes and give all of it: a detector that
  // reads its input as a left / right pair reads each mono lane as both of them, so it runs once per lane.
  std::vector<DeviceId> whole;
  bool empty() const noexcept { return wide.empty() && bound.empty() && fanned.empty() && merged.empty(); }
  friend bool operator==(const LaneWidths&, const LaneWidths&) = default;
};
// `replicate` false: no group runs per lane (LaneWidths::replicated empty: the lanes are merged before them) — what the lowering
// falls back to when it cannot make the instances (lower.h "Replicated groups").
LaneWidths laneWidths(const Project& p, bool replicate = true);

// FD.3 (modules.h "Spread", N on connect): the lane count a signal wired into `to`.`param` MEETS — walking forward
// from that input through value blocks, atom blocks and groups (into a group's main input: out of its In terminal;
// into its Out terminal: out of the group) to the first blocks that carry a lane cable now (the estimate above, of the
// project as it is: without the wire asked about). A Delay Tap's Time on a lane cable of 8: the control, the lerp
// behind it, then the delay line, which carries 8 lanes: 8. 0 when the document cannot tell: nothing ahead is a lane
// cable (a branch ends at a stereo signal, a mixer, a fixed-width block or after kAheadDepth blocks), or two branches
// meet different counts. Cost: laneWidths plus a walk over the blocks reached. Not RT code.
// SL.1: laneWidthAhead is that cable's width in channels; laneShapeAhead its lane count N and kind ({0, false} as above;
// two branches of the same width and different kinds are a clash too).
uint32_t laneWidthAhead(const Project& p, DeviceId to, std::string_view param);
LaneShape laneShapeAhead(const Project& p, DeviceId to, std::string_view param);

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

// FD.5: a group whose main input is a left / right pair by nature (1: yes): mono lanes are merged before it (BR25.A:
// LaneWidths::merged). SL.3: on a cable of stereo lanes it runs once per lane (LaneWidths::replicated).
// VS.11: 2 (kPairOrMonoLanes), a pair, or mono lanes each by itself: such a group takes mono lanes as they are (the picks of
// its detector carry kChannelWholeSetting); on stereo lanes as with 1.
inline constexpr std::string_view kStereoInputSetting = "stereo_in";
inline constexpr double kPairOrMonoLanes = 2.0;
// VS.11, on a `channel` block: 1: of a cable of mono lanes it passes every lane on instead of picking one (LaneWidths::whole).
inline constexpr std::string_view kChannelWholeSetting = "whole";
// SL.3: the lowering's own mark on its copy of a replicated group (its value: N) — never stored in a document. Such a
// group passes its input's kind on (its inside is the lowering's N instances between channel picks and packs).
inline constexpr std::string_view kLaneReplicaSetting = "lanes_rep";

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

// ---- Lane tabs (FD.10 / FD.11 / FD.12; docs/plans/FD.md "FD.11", "FD.12"; lower.h "Lane tabs"; edit_ops.h "FD.10") --
// A control of a module on a lane cable is one value — "All", the MASTER PAGE — plus optional per-lane OFFSETS and an
// optional LIVE SPREAD: a value block (the controls of every module are value blocks) stores, beside its `value`, in
// Device::params like any param (saved, pasted, undone, carried by presets with it):
//   value__l<i>     lane i's own offset from All, in normalised knob space (−1 … 1; laneParamName)
//   value__sp_lo    the spread's low end, an offset from All (−1 … 1; laneSpreadParamName)   } the spread is ON while
//   value__sp_hi    its high end (−1 … 1; SL.4: lo > hi = the lanes reversed)              } either is stored
//   value__sp_shape its shape, SpreadShape (Even / Random / Scatter: 0 … 2; none: Even)
//   value__sp_seed  its seed, Random only (0 … kSpreadMaxSeed; none: kLaneSpreadSeed)
// Lane i of N plays
//     lane i = clamp01(All + spread i + offset i)      (knob position; then the control's curve, as All)
//     spread i = lo + (hi − lo) · t i                  t i: the Spread module's fractions (modules.h spreadFraction)
// — no spread: spread i = 0; no offset: offset i = 0. Editing All moves every lane and the whole range by the same
// amount (also under automation and macros); the clamp is at evaluation only, so All pushed to an edge and back gives
// the lanes' shape back. Only a value block's `value` has lanes, and only lanes below kMaxLaneTabs; a lane at or above
// the cable's N is ignored by the lowering (ops::setLaneCount drops those offsets when N shrinks; a spread has no
// per-lane state: its t i follow N). Whether a block has lanes at all is decided by its MODULE: the block itself, or
// the innermost group holding it, on a lane cable (LaneWidths::on) — laneTabsWidth.
inline constexpr std::string_view kLaneParamSeparator = "__l";
inline constexpr uint32_t kMaxLaneTabs = 16;
// "value__l3" for ("value", 3).
std::string laneParamName(std::string_view param, uint32_t lane);
// Whether `name` is a lane offset's param (then `base` and `lane` are its parts; lane < kMaxLaneTabs).
bool parseLaneParam(std::string_view name, std::string_view& base, uint32_t& lane) noexcept;
// FD.12: the spread's params.
enum class LaneSpreadPart : uint8_t { Lo = 0, Hi, Shape, Seed };
inline constexpr uint32_t kLaneSpreadSeed = 1;  // a spread's seed when none is stored (the Spread module's first)
// "value__sp_lo" … for ("value", part).
std::string laneSpreadParamName(std::string_view param, LaneSpreadPart part);
// SW-B-09: "value__sp_t3" for ("value", 3): lane 3's fraction t 3 of a spread, a runtime param of the lowering only
// (lower.h "Lane tabs"; never stored in the document).
std::string laneSpreadFractionName(std::string_view param, uint32_t lane);
// Whether `name` is a spread's param (then `base` and `part` are its parts).
bool parseLaneSpreadParam(std::string_view name, std::string_view& base, LaneSpreadPart& part) noexcept;
// `name` without a lane offset's or a spread's suffix (itself when it has none).
std::string_view laneParamBase(std::string_view name) noexcept;
// The lanes of `d` that have an offset (bit i: lane i), any param.
uint32_t laneOffsetMask(const Device& d) noexcept;
// Lane `lane`'s offset of value block `d` (0: none).
double laneOffset(const Device& d, uint32_t lane);
// SL.5: the same mechanism over any list of values (sorted by name, unique) for the control named `base` — a value
// block's params with base "value" (the overloads on a Device), a meta instance's laneValues with a data knob's name
// (MetaInstance::laneValues; "Lane data" below). `base` "" in laneOffsetMask: any control.
uint32_t laneOffsetMask(std::span<const DeviceValue> values, std::string_view base = {}) noexcept;
double laneOffset(std::span<const DeviceValue> values, std::string_view base, uint32_t lane);
// FD.12: value block `d`'s spread (on: lo or hi stored; else lo = hi = 0).
struct LaneSpread {
  bool on = false;
  double lo = 0.0, hi = 0.0;
  SpreadShape shape{};  // (Even)
  uint32_t seed = kLaneSpreadSeed;
  // spread i on a cable of `lanes` lanes (0 when off, or for an N the Spread module has no fractions for).
  double at(uint32_t lane, uint32_t lanes) const noexcept;
};
LaneSpread laneSpread(const Device& d) noexcept;
LaneSpread laneSpread(std::span<const DeviceValue> values, std::string_view base) noexcept;  // SL.5 (above)
// Lane `lane`'s knob position for All at `all` on a cable of `lanes` lanes: clamp01(all + spread + its offset).
double lanePosition(const Device& d, uint32_t lane, double all, uint32_t lanes);
double lanePosition(std::span<const DeviceValue> values, std::string_view base, uint32_t lane, double all, uint32_t lanes);
// The lane count N the controls of block `d` (on track list `list`, its own track's blocks) have tabs for: the N of
// `d` itself when it is on a lane cable (widths.on), else of the innermost group holding it that is; 0: none.
// SL.1: N is in LANES (LaneWidths::on).
uint16_t laneTabsWidth(const LaneWidths& widths, const std::vector<std::shared_ptr<const Device>>& list, const Device& d);
// The same walk, with the module it found (`d` itself or that group; invalid with N 0): whose lane mask and tabs the
// control's lanes are. SL.1: `stereo`: that module's cable has stereo lanes (shape(): lane k's channels).
struct LaneTabsOwner {
  DeviceId module;
  uint16_t lanes = 0;
  bool stereo = false;
  constexpr LaneShape shape() const noexcept { return {lanes, stereo}; }
};
LaneTabsOwner laneTabsOwner(const LaneWidths& widths, const std::vector<std::shared_ptr<const Device>>& list, const Device& d);
// The value blocks whose controls belong to module `module` (lane tabs): the module itself when it is a value block,
// else every value block inside it at any depth; in list order. Empty: not found.
std::vector<const Device*> laneTabBlocks(const Project& p, DeviceId module);
// The lanes (bit i: lane i) for which some control of `module` has an offset (the tabs' "own values" mark). SL.5: or
// a native engine of it lane data (a data knob's offset, an own record: laneDataEngines).
uint32_t moduleLaneOffsets(const Project& p, DeviceId module);
// FD.12: whether some control of `module` has a spread (the Spread column's Clear). SL.5: a data knob's too.
bool moduleHasSpread(const Project& p, DeviceId module);

// ---- SL.5: Lane data (docs/plans/SL.md "SL.5"; lower.h "Replicated groups") ------------------------------------------
// A native engine's DATA record (model.h "Meta modules": its `data`) is the ALL record. On a replicated group (each
// lane its own instance of the engine) a lane can differ in two ways, stored in the instance (MetaInstance):
//   data knobs    a number field the type declares as a knob (meta::Type::dataFields: the Imager's Scale / Boost, the
//                 Convolver's prep knobs) has lane offsets and a live spread exactly as a value block's control
//                 ("Lane tabs" above), in MetaInstance::laneValues named `<field>__l<i>`, `<field>__sp_lo|hi|shape|seed`,
//                 in the field's KNOB space (meta::dataFieldCurve):
//                     lane i's field = curve(clamp01(position(All's field) + spread i + offset i))
//                 (a stepped knob's value on its nearest step).
//   own record    lane i's whole record (MetaInstance::laneData): the face's lane page edits it (the Imager's curve on
//                 lane tab k; its first edit copies All's record in). Its data knobs are NOT its own: they are always
//                 All's (then the lane's offset / spread above), so the All knob moves every lane — an own record is
//                 stored without them (ops strip them).
// Lane i of N (metaLaneData) = its own record if it has one, else All's; data knobs resolved as above. A lane with
// neither plays All's record itself (the same pointer: the link prepares it once — identical records share one
// prepared resource, project_link.h ConvKernelCache). A lane at or above N is ignored (ops::setLaneCount drops it).
// The views reach the lanes through the same tabs, ticks, band and spread tool as a value block's (panel/doc_target).
// Not RT code (the lowering and the link's prep, off the audio thread).
//
// What instance `lane` of `lanes` plays of `inst` (null: none stored) of type `t`: the record above; `lanes` 0 (the
// engine is not replicated) or a lane ≥ lanes: All's (the type's default when the instance has none).
meta::DataPtr metaLaneData(const meta::Type& t, const MetaInstance* inst, uint32_t lane, uint32_t lanes);
// The native engines of `module` with lane data (`d` itself when it is one, else those inside it at any depth whose
// "" instance — a native engine's state — has laneValues or laneData), list order.
std::vector<const Device*> laneDataEngines(const Project& p, DeviceId module);
// The lanes (bit i) with lane data of `inst`: an offset of any data knob, or an own record.
uint32_t metaLaneMask(const MetaInstance& inst) noexcept;
// Whether some data knob of `inst` has a spread.
bool metaHasSpread(const MetaInstance& inst) noexcept;
// The spread of a CONTROL: value block `d`'s (`field` ""), or data knob `field` of native engine `d` (off: none).
LaneSpread controlSpread(const Device& d, std::string_view field) noexcept;

// FD.5 (Q?-FD.3-c): where a width refusal INSIDE a module is shown. The compiler cuts the cable on which two lane counts
// meet; when that cable lies inside a group (both its ends are the group's blocks) the user sees nothing on the closed
// module. This walks back from wire `inner` along the cables that carry its lane count (the estimate above) to the
// cables that brought that count INTO the innermost group holding `inner` — from a block outside it, or into the
// group's own main input: a 4-lane Spread's cable into the Time of a Delay Tap on 8 lanes, not the Tap's inner
// time → delay cable. Empty when `inner` is not inside a group, is no lane cable, or nothing outside brought its
// width (the refusal then stays where the compiler put it). Error path only; not RT code.
std::vector<WireId> laneBlameOuter(const Project& p, const LaneWidths& widths, WireId inner);
// The reason on such a cable: "4 lanes into a module that runs 8 lanes: give both the same lane count (the N chip)";
// "" when `message` is not the compiler's "… ch(a) and ch(b) meet at …" with `cable` (its width in channels) one of the
// two. SL.1: `stereoLanes`: counted in stereo lanes ("4 stereo lanes into a module that runs 8 stereo lanes: …").
std::string laneCountRefusal(std::string_view message, uint32_t cable, bool stereoLanes = false);

// The reason shown on a cable the compiler cut for its width (lower.h "Cut wires"), in the document's words, from the
// compiler's diagnostic `message` (graph/infer.cpp: "width mismatch: ch(8) into stereo input 'x' of …", "… ch(4) into
// ch(8) …", "… ch(8) and stereo meet at …"); "" when `message` is no width error (the caller keeps the diagnostic).
//   N lanes into a mono input     "8 lanes into a mono input: take one of them first (an Unpack module)" (stereo lanes:
//                                  "(a channel block)"): a block that computes on one channel (widen's x)
//   N lanes into a stereo input   "8 lanes into a stereo input: merge the lanes first (a Merge module)" (BR25.A: the
//                                  lowering merges them itself, LaneWidths::merged: only where the estimate missed them)
//   into a module set to M lanes  "4 lanes into a module set to 8 lanes: set its lane count to 4"
//   stereo into such a module     "A stereo signal into a module set to 8 lanes: add a Lanes module before it and a Merge
//                                  after it (its menu: Wrap in Lanes / Merge), or set its lane count to 2"  (FD.9)
//   two widths at one block       "8 lanes and a stereo signal meet here: only a mono signal joins a lane cable …"
// SL.1: `cable` — the refused cable's kind and what it runs into (the widths in `message` are channels; lanes are
// counted by the kind):
//   stereoLanes   the cable (or the lane module it enters) has stereo lanes: "4 stereo lanes into …", counts halved
//   laneModule    it enters a bound lane module (LaneWidths::bound): a mono or stereo input is that module's own N
//                 ("8 lanes into a module set to 2 lanes: set its lane count to 8")
struct LaneRefusalCable {
  bool stereoLanes = false, laneModule = false;
};
std::string laneRefusal(std::string_view message, LaneRefusalCable cable = {});
// What laneRefusal is told about wire `w` of `p` (its kind by `widths`; whether its target is a bound lane module).
LaneRefusalCable laneRefusalCable(const Project& p, const LaneWidths& widths, WireId w);
// SL.1: the reason on a cable of LaneWidths::conflicts.
inline constexpr std::string_view kLaneKindRefusal =
    "Mono lanes meet stereo lanes here: give the whole lane cable one kind (Stereo | Mono on a Matrix)";
// BR25.A2: the reason on a cable of LaneWidths::refused.
inline constexpr std::string_view kLaneControlRefusal =
    "This module works on left and right, so lanes on its knobs run it once per lane: that takes at most 8 lanes, the same "
    "number on all its lane cables, lanes from outside the module, and no plugin or lanes of its own inside it";
// BR20.B: the status when a cable carrying a note's Hz (wire_depth.h carriesNoteHz) goes into a Matrix.
inline constexpr std::string_view kMatrixPitchHint =
    "A Matrix mixes lanes (an orthogonal mix with a \xC2\xB1" "1 guard): it does not split a note's pitch. For unison use Lanes "
    "into the Phase Accumulator and a Spread on its Pitch";

}  // namespace pq::doc
