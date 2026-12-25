#pragma once

// Edit builders (BS.4: one part of the edit operations; what they are, their rules: edit_core.h).

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/document/racks.h"
#include "pq/document/series_place.h"

namespace pq::doc {
class DeviceLibrary;  // devices.h
}

namespace pq::doc::ops {

// ---- The main path (TX.all-free, SPEC §15 2026-11-03 "everything is free; the chain is just cables"; main_path.h) ----
// A track's blocks are a set and its audio path is its wires. These builders rewire it; each is one Batch = one undo
// step. A SLOT is a place on the main path: 0 right after the source, n after its n-th block (kAppend: last, before the
// mixer). kOffPath: a block added without wiring it (placed freely: the node menu, the free rack).
inline constexpr uint32_t kOffPath = 0xFFFFFFFEu;
// Wires every track that has no main link at all (none from its source's main port, none into its mixer) in series:
// its source → its blocks in list order (group members apart) → its mixer — exactly what the schema 16 → 17 migration
// does, in its order (tracks depth-first, returns, master). For builders and tests that make tracks from blocks.
EditResult wireSeries(const Project& p, IdSource& ids);
// Inserts block `device` (of a track, off its path) into its track's main path at `slot`: the link into that slot (the
// source's or a block's main output → the next block or the mixer) becomes link.from → device → link.to.
EditResult insertOnPath(const Project& p, IdSource& ids, DeviceId device, uint32_t slot);
// BR25.E, SOUND STAYS (2026-12-24: a module that is added never silences the track, nor puts a constant on the master). A block that is
// ADDED to a signal path (a track's main path, a rack chain's series; by the Device view, the browser, a preset, a paste, Tab or a drop on
// a cable of the path in the circuit, a drag from the free rack) where sound arrives goes in only when that sound comes out of it again:
//   its main input is read as a signal (or as a phase: a waveshaper), not only as a jack that overrides a setting (the Noise's clock);
//   and what comes out of its main output with sound at its main input swings below 0 (wire_depth.h rangeFromSound): a level, a gate, an
//   envelope does not. The Envelope passes where there are voices: it is times its `in`; elsewhere its gate never opens.
// Otherwise it stands BESIDE the path (Edit::beside): unwired, or, when it reads a signal (an Envelope Follower), with a cable from what
// arrives there; its output is the user's to wire. The rule reads ports and declared ranges only, no block's name.
// Where notes arrive (a MIDI track without an instrument, in front of one, what single modules make of the notes until it is sound)
// nothing is asked: synths are built there by adding. Nor is a group with nothing in it, a plugin (its ports do not tell), an instrument
// (it takes the notes), a cable drawn by hand, insertOnPath, and a block that is moved from one place of a path to another.
// A block that takes another's place (replaceDevice, swapModule) and does not pass on what the old one did: the path closes round it.
//
// The free rack's drag onto the Device view's chain: insertOnPath by that rule (beside already: no commands, but Edit::beside).
EditResult dropOnPath(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, uint32_t slot);
// Whether nothing `device` gives goes anywhere: no cable out of it or of a block in it (what a view then says there is to do).
bool outputUnwired(const Project& p, DeviceId device);
// The Device view's reorder (and drag to another track's list): the device leaves its path where it is (its main
// sources joined to its main targets: "dissolved there", the path stays connected) and is spliced into `track`'s path
// (invalid: its own) at `slot` (counted with it in its old place, as the list shows it). `lib` names the main ports of
// wires drawn by name (null: kMainPort ends only). AQ.7: a rack's chain stands for the rack: it moves whole.
EditResult moveOnPath(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, TrackId track, uint32_t slot);
// Dissolve (the circuit's and the Device view's Delete: BR21.D): removes the devices, each first joining every wire into
// its main input to every wire out of its main output (so a path through it stays connected; its other wires go with
// it). A device without a main input or output simply goes. BR22.C: an instrument's notes are not joined to an effect
// after it (it would play their Hz as audio), nor to the mixer beside another chain that reaches it. A group in which
// nothing reads the In (an empty Instrument Rack) counts as an instrument here and where a block goes onto the path.
EditResult dissolveDevices(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices);
// Splice (Tab, Z and the menus on a cable): `device` goes between wire `wire`'s ends — wire.from.port → its main input,
// its main output → wire.to.param (the wire's depth, polarity and reducer kept) — in the group that holds the cable
// (wireContainer). A block wired elsewhere leaves there first, in a group too (CD.1: what fed it feeds what it fed).
EditResult spliceIntoWire(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, WireId wire);
// CD.1 (user 2026-12-22, "drag onto a block"; series_place.h): blocks put into the signal path where they are put down in
// the circuit. The ends of `devices` as one; nullopt: no such pair (an LFO, two loose blocks). A group's main input counts
// when something inside reads it, its output when something inside feeds it.
std::optional<SeriesEnds> seriesEnds(const Project& p, const DeviceLibrary* lib, std::span<const DeviceId> devices);
// `devices` leave their place (what fed them feeds what they fed; their other cables stay on them) and go to `at`, into the
// group and track that hold it. One step; an empty edit: they are there already. Refused: a cable of their own; notes into
// what does not play them, a signal into an instrument; ends whose declared types clash (wire_types.h); and, but for a
// cable that is pointed at, a block whose main input takes no signal (a phase, a frequency, a gate, a clock: a generator's)
// where a cable would be cut for it: it would replace the signal there.
EditResult placeInSeries(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices,
                         const SeriesPlace& at);
// The circuit's "Take Off Path": each device of a main path leaves it (as moveOnPath does where it was: its main sources
// joined to its main targets) and stays as a block with its other wires. Devices off the path are skipped.
EditResult takeOffPath(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices);
// A block into group `group` (invalid: out of every group; SetDeviceGroup). BR.K: its signal path goes through the
// group's ports — out of a group at its head (its main input reads the In) it plays before the group, at its tail
// (it feeds the Out) after it, elsewhere its neighbours inside are joined; into a group right before / after it, the
// exact inverse; otherwise a block of the main path leaves it first (joined there: takeOffPath). Out of nested groups
// one level at a time. Other wires keep their ends. One step.
EditResult setDeviceGroup(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId device, DeviceId group);
// BR.L: several blocks into `group` at once (the circuit's drop of a selection into a group). Blocks beside the group
// join it as ONE unit right before / after it when the main wires crossing the selection's edge allow it (after: g's
// main output is its one way in and every way out leaves one block; before: the mirror) — what fed g's Out feeds the
// selection, its exit feeds the Out, and g feeds what the exit fed; the wires among them keep their ends (a VCA ↔ Delay
// loop after an instrument goes in before its Out, and runs per voice). Otherwise each goes in as setDeviceGroup takes
// it and the wires among them that went are put back. Joining round a block never wires a block onto itself. One step.
EditResult setDevicesGroup(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices,
                           DeviceId group);
// The circuit's drop of blocks on another track: those that are not on `toTrack` go there, off their paths (takeOffPath: the
// neighbours joined), their other wires kept; a group takes its members along. AQ.13: a member of a group that stays
// leaves it first (setDevicesGroup: a block and its group are on one track, so its move was refused). One step.
EditResult moveDevicesToTrack(const Project& p, IdSource& ids, const DeviceLibrary* lib, std::span<const DeviceId> devices,
                              TrackId toTrack);

// ---- Devices (T4.1; QUESTIONS Q129) -----------------------------------------------------------------------
// Each builder is one Batch = one undo step. Device kinds come from the catalog entry (devices.h). TX.all-free: on a
// track, `index` is a SLOT of its main path (above): the device is spliced in there (kOffPath: added unwired); in a rack
// chain it is the list position.

// Adds a new device of `patch` / `kind` (normally a catalog entry) to `track` at path slot `index` (kAppend: last; an
// effect at slot 0 goes after a stock instrument heading the path). An instrument takes the notes: slot 0; when the path
// starts with a stock instrument or Instrument Rack it replaces it (Live). Instruments only go on MIDI tracks.
// GU.9: `patch` kAudioEffectRack / kInstrumentRack adds a new rack (addRack: a group of parallel chain groups).
// GU.11: `patch` kModuleItemPrefix + a module's key ("module:utility") pastes that module's group preset (modules.h
// moduleBlocks, fresh ids) and puts its group on the path at `index` (kOffPath: off it); an instrument module takes
// the notes (slot 0), replacing the instrument group heading the path. The Edit's first device is the group.
EditResult addDevice(const Project& p, IdSource& ids, TrackId track, std::string patch, DeviceKind kind,
                     uint32_t index = kAppend);
// VP.4 (plugin_devices.h): a plugin device of `ref`. An effect goes onto the path at `index` (kOffPath: unwired); an
// instrument (a MIDI track's) replaces the instrument group heading the path, after its note devices, as an instrument
// module does. One undo step.
EditResult addPluginDevice(const Project& p, IdSource& ids, TrackId track, PluginRef ref, bool instrument,
                           uint32_t index = kAppend);
// Removes the devices (any tracks). T4.18: their automation lanes (and those of the wires that go with them) go in the
// same step.
EditResult deleteDevices(const Project& p, std::span<const DeviceId> devices);
// Moves a device to `toTrack` (invalid: its own track) at list position `index` (TX.all-free: on a track that only orders
// its blocks — moveOnPath moves along the path; wires stay). T4.18: its automation lanes move with it.
// TX.all-free: a move in the lists only — the block's cables stay as they are (a block of a main path moved to another
// track leaves that path broken; the views use takeOffPath, which joins it).
EditResult moveDevice(const Project& p, DeviceId device, TrackId toTrack, uint32_t index);
EditResult setDevicesActive(const Project& p, std::span<const DeviceId> devices, bool active);
// Deactivates the devices if any is active, else activates them all (Live's device activator on a selection).
EditResult toggleDevicesActive(const Project& p, std::span<const DeviceId> devices);
// AQ.7: THE DEVICE VIEW'S COPIES. A device is copied as what it is made of: a module (a group) with everything inside it,
// its panel and its cables, a rack as all its chains with its macros and selector (rackBlocks) — never by the group's id
// alone, which is an empty shell once the original is gone. Automation stays behind, but for the strokes of an EQ brush
// (model.h BlockSet::lanes): these go along, in every copy, to the same places in the song.
// What Ctrl+C takes: the blocks `devices` of one track as a block set (copyBlocks) and their places: the ones on the
// main path, those in a rack chain's series, and those off both whose output goes nowhere (parked: they pass a signal on
// — a group whose In and Out are wired). A block off the series that feeds something (an LFO on a knob) has no place.
Result<DeviceSet> copyDevices(const Project& p, std::span<const DeviceId> devices);
// Every block of rack `r`: its chains, its macros, its selector.
std::vector<DeviceId> rackBlocks(const RackInfo& r);
// One device with nothing inside it (a native engine, a plugin, a value block) as a set with one place.
DeviceSet singleDevice(DevicePtr d);
// A set as ONE thing for a series (a preset): its top-level groups are its place (several: a rack's chains) when they are
// a module's or a rack chain's or pass a signal on (as above); an instrument when it is one by its module, else when it
// plays whole notes.
DeviceSet deviceSetOf(BlockSet blocks);
// Pastes a copy of `set` (fresh ids) into `track`: its places in series from slot `index` of the main path on (kAppend:
// last; kOffPath: beside it), or from position `index` of rack chain `chain` on; the other blocks beside them; the cables
// among them all. A place that is an instrument replaces the instrument there (a MIDI track's, an Instrument Rack
// chain's; elsewhere it is refused; two for the same series are refused). Edit::devices: the first block of each place, then the blocks with no place. One step.
EditResult pasteDevices(const Project& p, IdSource& ids, TrackId track, const DeviceSet& set, uint32_t index = kAppend,
                        DeviceId chain = {});
// Ctrl+D: copies of the devices right after the last of them on their path or in their rack chain, a block off both beside
// its original (in the same group), with the cables among them. An instrument is not duplicated (a track plays one; an
// Instrument Rack layers several): refused when nothing else is given. Edit::devices as pasteDevices.
EditResult duplicateDevices(const Project& p, IdSource& ids, std::span<const DeviceId> devices);
// A copy of `d` with a fresh id. GU.2: `remap` (optional) gets the (old, new) device id.
DevicePtr cloneDevice(const Device& d, IdSource& ids, std::vector<std::pair<DeviceId, DeviceId>>* remap = nullptr);

// ---- GU.2: block sets — copy / paste of a subgraph, group presets (docs/plans/GU.md "Phases" 2) ------------------
// BlockSet: model.h (a piece of a track's circuit with its wires).
// The blocks `devices` of ONE track's own list (not inside a rack) with everything inside the groups among them (any
// depth) and the wires among them; a picked block's group tag is kept only when that group is picked too. Error: a
// device that is not a track's block, blocks of several tracks. (What a preset is made of: presetBlocks, edit_modules.h.)
Result<BlockSet> copyBlocks(const Project& p, std::span<const DeviceId> devices);
// `set` with fresh ids from `ids` (devices, racks' inner devices and chains, wires; group tags, wire ends and mapping
// targets follow the copies). `remap` (optional) gets every (old, new) device id.
BlockSet remapBlocks(const BlockSet& set, IdSource& ids, std::vector<std::pair<DeviceId, DeviceId>>* remap = nullptr);
// Ctrl+V / spawning a group preset: a fresh copy of `set` (remapBlocks) into `track`, off its main path (free blocks
// placed where the view puts them), its top-level blocks into group `intoGroup` (invalid: none). Instruments only on
// MIDI tracks. Edit::devices: the new top-level blocks first (set order), then everything inside them; Edit::wires: the
// new wires. One step; undo removes it all.
EditResult pasteBlocks(const Project& p, IdSource& ids, TrackId track, const BlockSet& set, DeviceId intoGroup = {});
// GU.8: spawning an instrument module (doc::ModuleInfo::instrument): pasteBlocks, and on a MIDI track whose main path
// holds no block the set's first top-level block goes onto it (source → it → mixer: it takes the notes, the
// instrument group). Elsewhere it stays off the path, as pasteBlocks leaves it. One step.
EditResult pasteBlocksAtNotes(const Project& p, IdSource& ids, TrackId track, const BlockSet& set);

// ---- Modulation wires (T4.7; model.h "Modulation wires") ------------------------------------------------------------
// One Batch = one undo step each. Ports are not checked against the device patches (the views offer only real ones).
// Wires `from`.`port` (TX.patching: any output, an `out` or an export) to `to`.`param` (a param or an input); a second
// wire between the same two ports is refused. A RAW wire (WireLaw::Raw: adds in its target's units, no depth; model.h
// "Modulation wires") — the programmatic builder; the user's cables go through ops::connect (a Depth cable into a knob).
EditResult connectWire(const Project& p, IdSource& ids, DeviceId from, std::string port, DeviceId to, std::string param);
// TMM.10-fix2: wires the note source of MIDI track `track` (its note output `port`: kNoteOutputs) to `to`.`param`. Raw.
EditResult connectNoteWire(const Project& p, IdSource& ids, TrackId track, std::string port, DeviceId to, std::string param);
// TX.all-free: THE USER'S CABLE with the ends of `ends` (a device's port or a track's source — kMainPort its own signal,
// else a note output —; a device's param / input or a track's mixer; model.h "Modulation wires"). MD.1: it takes the
// new-cable law (wire_depth.h defaultLaw: a Depth cable at depth 0.5 and its source's natural polarity into a knob, Raw
// elsewhere); `ends`' own law is ignored. The views pass canonicalWire's ends, so a cable between two main ports is a
// main link. RT.1: onto an audio track's Audio In (Wire::recordInput) it is ops::setAudioFrom (audio_in.h): the cable
// replaces the old source in one step.
EditResult connect(const Project& p, IdSource& ids, Wire ends);
// MD.1: a Depth cable with depth `amount` (clamped to [−1, 1]) and polarity `bipolar` (none: its source's natural one).
EditResult connectDepthWire(const Project& p, IdSource& ids, DeviceId from, std::string port, DeviceId to,
                            std::string param, double amount = kDefaultWireAmount, std::optional<bool> bipolar = std::nullopt);
EditResult connectDepthNoteWire(const Project& p, IdSource& ids, TrackId track, std::string port, DeviceId to,
                                std::string param, double amount = kDefaultWireAmount,
                                std::optional<bool> bipolar = std::nullopt);
EditResult deleteWires(const Project& p, std::span<const WireId> wires);
// MD.1: a Depth cable's depth ([−1, 1], clamped; a Raw cable has none: refused). A drag is several of these inside one
// store gesture (Param: no compile).
EditResult setWireAmount(const Project& p, WireId wire, double amount);
// MD.1: a Depth cable's polarity (Param: its normalisation is runtime, no compile; a Raw cable: refused). One step.
EditResult setWirePolarity(const Project& p, WireId wire, bool bipolar);
// MD.1: a cable's law (the cable menu's Raw toggle; structural: a compile). To Depth: depth 0.5 and its source's
// natural polarity (or `bipolar`); to Raw: no depth. Refused onto a cable that must stay Raw (wire_depth.h knobTarget). One step.
EditResult setWireLaw(const Project& p, WireId wire, WireLaw law, std::optional<bool> bipolar = std::nullopt);
EditResult setWireReducer(const Project& p, WireId wire, WireReducer reducer);
// IG.1-2 (model.h Wire::single): a cable per note or single-signal with `reducer` (sum, max = Highest, newest = Last).
// One step.
EditResult setWireSignal(const Project& p, WireId wire, bool single, WireReducer reducer);
// IG.1-2 (model.h "Instrument groups"): an instrument group's polyphony as settings of the group device (each field
// written; one step).
EditResult setGroupPolyphony(const Project& p, DeviceId group, const GroupPolyphony& poly);
// The wires into `device`.`param` / out of `device`.`port` (any order of the project's list: by id).
std::vector<WireId> wiresInto(const Project& p, DeviceId device, std::string_view param);
std::vector<WireId> wiresFrom(const Project& p, DeviceId device, std::string_view port);

// ---- Cable sources (DY.2; SPEC §8 "sidechain"; the panel element `cablesource`, views/src/panel/cable_source.cpp) ----
// A SIDECHAIN is an ordinary cable from another track into a block's signal input (lower.h "Sidechains": compensated).
// What a picker offers per track (not the master; not the target's own track), in forEachTrack order:
//   Pre   the track's own signal before its blocks — a wire from its source with port "" (Wire::noteSource); a MIDI
//         track's own signal is its notes, so there the main output of its main path's first block (the instrument);
//   Post  the block feeding the track's mixer (the last block of a complete main path, its main output), when that
//         differs from Pre.
// BR21.G (ticket 2026-12-21_08-20-42): with `target` (the input the cable goes into, on track `except`), first the
// EARLIER POINTS OF ITS OWN CHAIN (`own`): that track's Pre (as above), then the main output of every block of its main
// path before the one holding `target` (`block`) — a cable from there is an ordinary forward wire of the track (no
// cross-track sidechain, no latency compensation needed: the block plays before). So a lone track can sidechain.
// `ends` holds the source end only (noteSource, or from + port kMainPort).
struct CableSource {
  TrackId track;
  bool post = false;
  bool own = false;   // BR21.G: an earlier point of the target's own chain
  DeviceId block;     // BR21.G: own, not Pre: the path block whose output it is
  Wire ends;
};
std::vector<CableSource> cableSources(const Project& p, TrackId except, DeviceId target = {});
// Whether two wires start at the same source end (device + port, or track source + port).
bool sameSourceEnd(const Wire& a, const Wire& b) noexcept;
// The track a wire's source end is on (null: none).
const Track* sourceTrackOf(const Project& p, const Wire& w) noexcept;
// The CABLE SOURCES' wires into `input`.`param` (`param` as written or as its main port, kMainPort: canonicalWire
// with `lib`), by id: every wire from another track, and (BR21.G) every wire from an earlier point of its own chain
// (cableSources' own entries).
std::vector<WireId> crossTrackWiresInto(const Project& p, const DeviceLibrary* lib, DeviceId input, std::string_view param);
// IS.9: the same for many inputs at once (a list each, in their order): ONE pass over the cables, and one over the blocks when any
// cable reaches one of the inputs.
struct CableInput {
  DeviceId block;
  std::string_view param;
};
std::vector<std::vector<WireId>> crossTrackWiresInto(const Project& p, const DeviceLibrary* lib, std::span<const CableInput> inputs);
// How many cables this thread has looked at for them (tests).
uint64_t cableSourceReads() noexcept;
// ONE undo step ("Cable Source"): every cable source's wire into `input`.`param` removed and, with a `source`,
// a wire from its source end into it connected (Add law, canonicalWire); with `on` (a control: a value block's
// `value`, `onParam`) it set to 1 when a source is picked, 0 when none. Picking what is already the one source is an
// empty edit. Refused: a source on `input`'s own track that is not an earlier point of its chain (BR21.G), an unknown
// device.
EditResult setCableSource(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId input, std::string param,
                          const std::optional<Wire>& source, DeviceId on = {}, std::string onParam = {});

// ---- Groups (TX.groups; model.h "Groups"; QUESTIONS Q?-TX.groups-a) ----------------------------------------------
// Ctrl+G in the circuit (the project patch view): the selected blocks of ONE track become the members of a new group.
// TX.all-free: blocks on the main path (they must be next to each other on it) are replaced on the path by the group
// (its links take the ids of the path links into the first and out of the last) and become members off the path, their series kept as CHAIN LINKS (Wire::chain; TX.groups-fix1) — the chain's flow as
// wires: the signal so far starts at In; a device whose chain is plugged in takes it (a link into its chain input) and
// gives its main output on, switched off too (a switched-off block off the path passes its main input there, lower.h
// "Free devices", as the path passes it by); an unplugged device takes nothing and gives its output on; the last signal goes
// to Out (the lowering's names: a device's first non-const `in` / a meta module's chain input, its first `out`), so the
// track sounds exactly the same. TX.groups-fix1: what reaches the group is what reached the first one — audio, voices
// (the group continues the run) or, at a MIDI track's note source, the notes (the group is the track's instrument; In
// gives each input it reaches the note's signal of that input's meaning). Selected blocks off the path move in as they
// are (a selection of those only makes a group off the path, wired to nothing). Every other wire stays exactly as it is: wires
// name devices, so modulation across the capsule's boundary keeps working. Refused, with the reason, when the result
// could sound different or could not be ungrouped: devices of several tracks or inside a rack, a rack, a stock
// instrument (its voices are summed at its output), an instrument group (GU.2: other groups nest), blocks of
// several capsules, a gap in the series; where the
// notes or voices reach, anything but a stretch of the voice run (a stock device or an unplugged device inside: the run
// is summed there; a switched-off device where the notes arrive; a stock effect at the note source); a switched-off
// device that is unplugged, an unplugged device whose output the next unplugged one drops (no link would place them);
// a wire already joining two series ports; a wire from a switched-off device's output that would start to play; or a
// feedback loop whose 1-sample delay would move (checked: every wire lowers as before). `lib` gives the port names
// (and the wire states). One step; the selection after = the group.
// GU.2 (model.h "Groups": groups nest): the selection may hold groups (they take their contents with them; not an
// instrument group, which stays outermost) and may sit inside a capsule — every block in the same group, or in none.
// Inside a capsule the new group is a member of that capsule's group and the selection its members, every wire as it
// is (nothing is on a path inside a group: the sound cannot change); ungroupInCircuit gives the members back to the
// group it sat in. At most kMaxGroupDepth deep.
// BR22.C: a selection that reads the notes becomes an INSTRUMENT, however it was wired. Its notes cables become one into
// the group's main input and one from its In to each block, its cables to the mixer (or another block's main input) run
// through its Out; its voices are then its own, so the sound may change (only that it lowers is checked). A module that
// reads only the notes' pitch (instrument_groups.h playsWholeNotes: false) may be grouped; a whole instrument may not.
EditResult groupInCircuit(const Snapshot& p, IdSource& ids, const DeviceLibrary& lib, std::span<const DeviceId> devices);
// Ctrl+Shift+G: the exact inverse. TX.groups-fix1: the series is the members the group's chain links touch, in list
// order, and its links must be exactly the ones that series makes (else refused: it was rewired); a group without chain
// links (schema 14) is read back from its wires as before — the one wire into Out, then along each device's chain input
// (exactly one wire from In or a member) back to In. TX.all-free: the series goes back onto the main path at the group's
// place, in that order (its links with the ids the group kept: groupInCircuit gave the group's own links and its inner
// chain links the ids of the path links they stand for); the other members stay where they are, off the path; the
// series' chain links go, every other wire stays. Refused (with the reason) when the wiring is not one series from In
// to Out (several wires into Out, In also feeding another input, a wire into or out of the group's own ports); a group
// off the path has its In / Out cables joined to the ones at its main ports (BR22.C). Ungrouping what groupInCircuit made gives back the same document. One step.
EditResult ungroupInCircuit(const Snapshot& p, IdSource& ids, const DeviceLibrary& lib, DeviceId group);

// ---- Racks (GU.9 v2; pq/document/racks.h: a rack is a set of parallel groups, derived from the wiring) ------------
// One Batch = one undo step each. `rack`: any chain group of the rack (or one of its macros, its selector); `chain`: a
// chain group. Each builds blocks and wires only (no lowering special case).
// A new rack: one chain ("Chain 1": a group with its chain mixer) spliced into `track`'s main path at slot `index`
// (kOffPath: unwired). An Instrument Rack takes the notes: it replaces a stock instrument or an instrument group heading
// the path (Live). Edit::devices: the chain.
EditResult addRack(const Project& p, IdSource& ids, TrackId track, bool instrument, uint32_t index = kAppend);
// A new empty chain ("Chain <n>") in parallel with the rack's chains (the same feed and sum), at `index` among them.
EditResult addChain(const Project& p, IdSource& ids, DeviceId rack, uint32_t index = kAppend, std::string name = {});
// A chain holding a new device of `patch` / `kind` (a device dropped on the rack's chain list: Live).
EditResult addChainWithDevice(const Project& p, IdSource& ids, DeviceId rack, std::string patch, DeviceKind kind);
// A new device into chain `chain`'s series at `index` among its devices (kAppend: last, before its zones / mixer). An
// instrument goes first in an Instrument Rack's chain, replacing its instrument; refused in an Audio Effect Rack.
EditResult addToChain(const Project& p, IdSource& ids, DeviceId chain, std::string patch, DeviceKind kind,
                      uint32_t index = kAppend);
// `device` (a block of the same track: on a path — joined there —, in another chain, or a whole rack when it is one of
// its chains) into chain `chain`'s series at `index`. Refused: a rack into itself, an instrument into an Audio Effect Rack.
EditResult moveIntoChain(const Project& p, IdSource& ids, DeviceId device, uint32_t index, DeviceId chain);
// `device` into a new chain of `rack` (a device dragged onto the rack's chain list).
EditResult moveDeviceToNewChain(const Project& p, IdSource& ids, DeviceId device, DeviceId rack);
// Removes the chains with everything inside. The last chain of a rack takes the rack with it (its macros, its selector;
// an Audio Effect Rack's feed joined to its sum, so the path stays connected).
EditResult deleteChains(const Project& p, IdSource& ids, std::span<const DeviceId> chains);
EditResult moveChain(const Project& p, DeviceId chain, uint32_t index);  // among the rack's chains (Track::devices order)
EditResult renameChain(const Project& p, DeviceId chain, std::string name);
EditResult duplicateChain(const Project& p, IdSource& ids, DeviceId chain);  // the copy goes right after it
// The chain mixer: Volume (dB; kMinVolumeDb = −∞: its Gate closes) and Pan, as knob positions of its value blocks (a
// drag is several of these inside one store gesture: param writes).
EditResult setChainMixer(const Project& p, DeviceId chain, float volumeDb, float pan);
EditResult setChainActive(const Project& p, DeviceId chain, bool active);  // kChainOnSetting; the Gates follow
EditResult setChainSolo(const Project& p, DeviceId chain, bool solo, bool exclusive = true);  // exclusive: others off
// A zone of the chain: off (its whole range) removes its zone group, on makes one (a select zone: the rack's selector
// with it, wired in), a change of an existing one writes its four value blocks (param writes).
EditResult setChainZone(const Project& p, IdSource& ids, DeviceId chain, ZoneKind kind, Zone zone);
EditResult setKeyZoneUnit(const Project& p, IdSource& ids, DeviceId rack, KeyZoneUnit unit);  // resets the key zones
// An Instrument Rack's chains: their effects per voice (the instrument stage's out wire per voice) or after the voices
// are summed (single-signal, the default).
EditResult setVoiceChains(const Project& p, DeviceId rack, bool perVoice);
// Maps macro `macro` (0 … 15; its block made when missing, at `macroValue` / 127 or else at the control's position, so
// nothing jumps) to `device`.`param` (inside the rack): a Travel wire, full travel (min 0, max 1). A control mapped by
// another macro of the rack is moved to this one. Edit::wires: the mapping.
EditResult mapMacro(const Project& p, IdSource& ids, DeviceId rack, uint32_t macro, DeviceId device, std::string param,
                    std::optional<double> macroValue = std::nullopt);
// The control keeps where the macro put it; a macro block nothing else reads goes.
EditResult unmapMacro(const Project& p, WireId mapping);
EditResult setMacroMapping(const Project& p, WireId mapping, double min, double max);  // knob positions in [0, 1]
EditResult setMacroValue(const Project& p, DeviceId rack, uint32_t macro, double value);  // 0 … 127 (unmapped: nothing)
EditResult setSelectorValue(const Project& p, DeviceId rack, double value);  // 0 … 127, whole steps (none yet: nothing)
EditResult renameMacro(const Project& p, DeviceId rack, uint32_t macro, std::string name);
// Macro variations (Live): store the macro values (as a new one, or over `index`), recall one (every macro: one step),
// delete one; Rand (those not excluded; `seed` makes it reproducible); exclude a macro from Rand.
EditResult storeVariation(const Project& p, DeviceId rack, uint32_t index = kAppend);
EditResult recallVariation(const Project& p, DeviceId rack, uint32_t index);
EditResult deleteVariation(const Project& p, DeviceId rack, uint32_t index);
EditResult randomizeMacros(const Project& p, DeviceId rack, uint64_t seed);
EditResult setMacroExcluded(const Project& p, DeviceId rack, uint32_t macro, bool excluded);
// The Device view's Ctrl+G (Live): neighbouring devices of a track's main path into a new rack of one chain holding them
// in their order, where they were (an instrument among them, heading the path: an Instrument Rack). They keep their ids
// (state, wires, lanes). Ctrl+Shift+G, the inverse for a rack of one chain: its devices take its place, with whatever
// else is beside them in the chain (its mixer, zones, macros and selector go). AQ.7: a rack among the devices goes in,
// and comes out, whole.
EditResult groupDevices(const Project& p, IdSource& ids, std::span<const DeviceId> devices);
EditResult ungroupDevices(const Project& p, IdSource& ids, DeviceId rack);

}  // namespace pq::doc::ops
