#pragma once

// Edit builders (BS.4: one part of the edit operations; what they are, their rules: edit_core.h).

#include <cstdint>
#include <optional>
#include <string>

#include "pq/document/edit_core.h"
#include "pq/document/module_enums.h"
#include "pq/meta/type.h"

namespace pq::doc::ops {

// ---- FD.2: lane cables (pq/document/modules.h "lane cables"; docs/plans/FD.md) -------------------------------------
// The lane count of lane module `module` (a Lanes, Merge, Unpack or Pack group: laneModuleInfo) set to `lanes` (2, 4,
// 8, 16): its inside rebuilt for that N (laneModuleInside), kLaneCountSetting and its panel set — one undo step, a
// structural change (one recompile). Unpack's / Pack's lane blocks of the lanes that stay are kept, so the cables on
// their jacks stay; the cables of the lanes that go go with them. The cables on the module's own In and Out stay.
// The same N again rebuilds it (a hand-edited inside restored). Edit::devices: the new blocks.
// FD.3: on a Spread (below) it is setSpread with that N.
// FD.9: N is the CABLE's. Every module with an N on the same lane cable as `module` (lanes.h laneCableModules: through
// the blocks in between and around a feedback loop, up to where the lane cable ends) is set to `lanes` in the same
// undo step — `module` itself always (as above), the others when their N differs. On a Reverb only the Reverb (its lane
// cables are inside it).
// SL.1: the cable's KIND stays (`module`'s kLaneStereoSetting; every module set takes it with the N): on a cable of
// stereo lanes N is 2, 4 or 8 — 16 is refused ("a cable of stereo lanes has 2, 4 or 8 lanes (16 channels)").
EditResult setLaneCount(const Project& p, IdSource& ids, DeviceId module, uint32_t lanes);
// BR25.A2: lane cable `cable` (in `p` already) goes into a Merge, an Unpack or a Matrix whose lanes were NEVER SET (still the 8 mono
// lanes every one is made with, no other cable into it): that module, and every one like it further on its cable, takes the N and the
// kind the cable has. Refused, so that the caller leaves everything as it is, when something would go or stop working for it: a
// cable on a lane that goes, a lane offset, spread, lane data or automation of one; another module there with an N of its own (set by
// hand, or a Lanes / Pack / Spread, which MAKES its lanes); a cable or a module refused after it that was not before.
EditResult takeLaneShape(const Project& p, IdSource& ids, WireId cable);
// SL.1 (docs/plans/SL.md; pq/document/lanes.h "STEREO LANES"): the KIND of the lane cable of `module` (a Lanes, Merge,
// Unpack, Pack, Matrix or Spread group) — stereo lanes (lane k = the channel pair 2k, 2k + 1) or mono lanes — set for
// EVERY module with an N on that cable (lanes.h laneCableModules) in one undo step, as setLaneCount sets N: each
// module's inside rebuilt for (N, kind), kLaneStereoSetting set (1) or removed (mono) and, for the lane modules, the
// panel. N — the lane count — STAYS, so the cable's channels double or halve (8 mono lanes ↔ 8 stereo lanes = 16
// channels); to Stereo from 16 lanes N becomes 8 (16 channels is the widest lane cable), and the lane offsets of
// lanes 8 … 15 go as on any smaller N. `module` is always rebuilt, the others when their N or kind differs (so a cable
// whose modules disagree — LaneWidths::conflicts — is healed by one call). Kept: the Matrix's stage groups, controls
// and what is cabled between its stages; a Spread's Min and Max; the cables on the modules' own In and Out; the cables
// on Unpack's / Pack's lane jacks (made again on the new lane blocks, fresh wire ids); lane masks, lane offsets and
// spreads (they index lanes). Structural: one recompile; every channel's state starts fresh where its block is new.
// Refused: not a lane module; a Reverb (its lanes are inside it).
EditResult setLaneStereo(const Project& p, IdSource& ids, DeviceId module, bool stereo);
// FD.5 (pq/document/lanes.h "Lane mask"): the lane mask of `module` (a group or an atom block) set to the off bits
// `off` (bit i: lane i is not processed; 0: every lane — the setting is removed). One command, Structural (one
// recompile; the lanes that stay processed keep their state: lower.h "Lane mask"). Nothing when it is `off` already.
EditResult setLaneMask(const Project& p, DeviceId module, uint32_t off);
// FD.10 / FD.11 (pq/document/lanes.h "Lane tabs"; docs/plans/FD.md "FD.11"): PER-LANE OFFSETS of a module's controls.
// setLaneParam: value block `block`'s lane `lane` (< kMaxLaneTabs) shown at knob position `position` (an edit on that
// lane's page): its offset becomes position − All − spread i (FD.12; nullopt: the offset removed — the lane is All
// plus its spread again). One
// SetDeviceParam on "value__l<lane>": making or removing an offset is Structural (one recompile: the lowering adds
// the lanes' offsets), changing one is a Param write (no compile), as a knob drag on All. An edit of All
// (setDeviceParam on `value`) changes All only, and so moves every lane. Refused for a block that is no value block or
// that lowers as a literal (a menu / switch choosing a branch, a constant: lower.h "Structural value blocks" — one
// value for every lane).
EditResult setLaneParam(const Project& p, DeviceId block, uint32_t lane, std::optional<double> position);
// The offsets of lane `lane` of every control of `module` (lanes.h laneTabBlocks) removed: the lane is All again.
EditResult resetLane(const Project& p, DeviceId module, uint32_t lane);
// Every lane of `module` as lane `lane` is now: each control with an offset or a spread takes that lane's position as
// All (clamp01(All + spread + offset)), and every control loses all its offsets and its spread (every lane equals
// All). One undo step.
EditResult copyLaneToAll(const Project& p, DeviceId module, uint32_t lane);
// Every offset of every control of `module` removed (each lane is All plus its spread: the spread stays). One undo step.
EditResult resetAllLanes(const Project& p, DeviceId module);
// FD.12 (pq/document/lanes.h "Lane tabs"; docs/plans/FD.md "FD.12"): the LIVE SPREAD of a control.
// setLaneSpread: value block `block`'s spread ends set to `lo` / `hi` (offsets from All, clamped to −1 … 1; SL.4: lo
// > hi is kept, the lanes in reversed order) — 0 / 0 keeps the spread on at zero width (a drag back to the middle; clearLaneSpread removes it).
// `shape` / `seed` (nullopt: as stored) set its shape and Random's seed (0 … kSpreadMaxSeed). One step: making the
// spread (its first end stored) is Structural (one recompile); moving an end, and (SW-B-09) a shape or seed change
// (its fractions are runtime params), are Param writes (no compile), as a knob drag on All. Refused for a block that is no value block or
// lowers as a literal (as setLaneParam).
struct LaneSpreadChange {
  std::optional<double> lo, hi;
  std::optional<SpreadShape> shape;
  std::optional<uint32_t> seed;
};
EditResult setLaneSpread(const Project& p, DeviceId block, const LaneSpreadChange& change);
// The spread of `block` removed (lo, hi, shape, seed; nothing when it has none) — or, with `block` invalid, of every
// control of module `module`. One undo step, Structural.
EditResult clearLaneSpread(const Project& p, DeviceId module, DeviceId block = {});
// SL.5 (pq/document/lanes.h "Lane data"; docs/plans/SL.md "SL.5"): the LANE DATA of native engine `engine` (a
// "meta:<type>" block; its own state, path ""), one SetMetaLanes each (MetaData: never a compile; the link prepares
// the lanes whose record changed). Refused (InvalidArgument) for a block that is no native engine, a lane at or past
// the N of the cable its module is on (a removal always goes), a field that is no data knob of its type.
// setMetaLaneData: lane `lane`'s own record (null: removed — the lane follows All); stored without the type's data
// knobs (they are All's: lanes.h). Data that equals what the lane plays from All alone is stored all the same (an own
// record stays the lane's until it is reset).
EditResult setMetaLaneData(const Project& p, DeviceId engine, uint32_t lane, meta::DataPtr data);
// Data knob `field` on lane `lane`'s page at knob position `position`: its offset becomes position − All − spread i
// (nullopt: removed), as setLaneParam does for a value block.
EditResult setMetaLaneField(const Project& p, DeviceId engine, const std::string& field, uint32_t lane, std::optional<double> position);
// Data knob `field`'s live spread, as setLaneSpread (ends −1 … 1; lo > hi is kept: the lanes in reversed order).
EditResult setMetaFieldSpread(const Project& p, DeviceId engine, const std::string& field, const LaneSpreadChange& change);
// The spread of data knob `field` (every data knob's with `field` empty) of `engine` removed.
EditResult clearMetaFieldSpread(const Project& p, DeviceId engine, const std::string& field = {});
// resetLane / copyLaneToAll / resetAllLanes / clearLaneSpread (module-wide) / setLaneCount / setLaneStereo treat the
// lane data of the module's engines (lanes.h laneDataEngines) as its controls' lane values: Reset Lane drops lane i's
// offsets and own record; Copy Lane to All makes lane i's resolved record (metaLaneData) All's and drops every lane's
// data and spread; a smaller N drops the lanes that are gone.

// ---- FD.3: Spread (pq/document/modules.h "Spread") -------------------------------------------------------------------
// What of Spread group `module` (spreadInfo) changes: its lane count (1 … 16), its shape, its seed (0 …
// kSpreadMaxSeed); nullopt: as it is. One undo step, a structural change (one recompile): the constants, the packs and
// the lerp rebuilt (spreadInside) for the new values, the settings set. Min and Max, the cables into them and every
// cable from the module's output stay; its panel is unchanged. With nothing to change it rebuilds the inside as it is
// (a hand-edited inside restored). Edit::devices: the new blocks.
// ops::addWire (connect, connectWire): a cable from a Spread's output into a target whose signal meets a lane cable of
// N lanes (lanes.h laneWidthAhead) also sets the Spread to N, in the same step.
// SL.1: `stereo`: its lanes' kind (N stereo lanes: each value on a lane's two channels; N = 1 … 8); N on connect
// takes the kind of the cable met too (lanes.h laneShapeAhead).
struct SpreadChange {
  std::optional<uint32_t> lanes;
  std::optional<SpreadShape> shape;
  std::optional<uint32_t> seed;
  std::optional<bool> stereo;
};
EditResult setSpread(const Project& p, IdSource& ids, DeviceId module, const SpreadChange& change);
// ---- FD.4: the Matrix (pq/document/modules.h "the Matrix"; docs/plans/FD.md "FD.4"; QUESTIONS Q?-FD.4-a) -------------
// setLaneCount on a Matrix group (matrixInfo) sets its N; setMatrixStages its stage count (1 … 4). One undo step each,
// structural (one recompile). What they keep, so that what the user patched inside survives:
//   - the Mix and Smear blocks (values, automation, cables), the Guard group, and every stage group that stays — so the
//     cables between the stage groups and any module cabled in between them stay;
//   - N: only the INSIDE of each "Mix k" / "Delays k" group is rebuilt (an edit inside one of those is lost);
//   - more stages: "Delays S", "Mix S + 1" … are added after the last Mix, and every cable that left its main output
//     leaves the new last Mix instead;
//   - fewer stages: the stage groups past the new last Mix go with what is inside them and their cables; whatever fed
//     the first removed Delays is cabled to whatever the removed last Mix fed (a module that sat between two removed
//     stages stays in the Matrix, uncabled on those sides).
// When the chain is no longer all there (a stage group, a control or the Guard was deleted), or the same N / stage
// count is asked again, the WHOLE inside is rebuilt: everything in the Matrix but its Mix and Smear blocks is replaced
// (the Guard switch keeps its state). The cables on the Matrix's own In and Out always stay. Edit::devices: the new
// blocks.
EditResult setMatrixStages(const Project& p, IdSource& ids, DeviceId matrix, uint32_t stages);
// FD.9 (QUESTIONS Q?-FD.9-b): "Wrap in Lanes / Merge" — an explicit action for a module with an N that sits on a plain
// stereo cable (a Matrix of 8 placed straight after a Delay Tap: its cable is refused, lanes.h laneRefusal). Every
// cable that brings a stereo signal into the module's lane cable (lanes.h laneCableEdges: into the module, or into the
// loop it sits in) gets a Lanes module of the module's N on it, every cable from that lane cable into a mixer or
// another stereo-only input a Merge — one per source port, placed in the group the cable runs in. One undo step.
// Refused when there is nothing to wrap (the cable already starts at a Lanes and ends at a Merge). Edit::devices: the
// new blocks.
EditResult wrapInLanes(const Project& p, IdSource& ids, DeviceId module);
// ---- FD.6: the Reverb (pq/document/modules.h "the Reverb"; docs/plans/FD.md "FD.6"; QUESTIONS Q?-FD.6-a) -------------
// Another preset (Room / Hall / Plate) and / or lane count for Reverb group `reverb` (reverbInfo): one undo step,
// structural (one recompile). The INSIDE is rebuilt from reverbBlocks for that preset and N — whatever the user patched
// inside is replaced (undo brings it back) — except the six panel knobs' value blocks that are still there: they keep
// their ids, so automation and cables on them stay. A preset CHANGE sets Size, Decay, Damp, Mod and Predelay to the
// preset's values and leaves Mix; an N change (also ops::setLaneCount on a Reverb) or the same preset again leaves every
// knob where it is (the same preset again: the hand-edited inside restored). The cables on the Reverb's own In and Out
// stay. Edit::devices: the new blocks.
struct ReverbChange {
  std::optional<ReverbPreset> preset;
  std::optional<uint32_t> lanes;
};
EditResult setReverb(const Project& p, IdSource& ids, DeviceId reverb, const ReverbChange& change);

}  // namespace pq::doc::ops
