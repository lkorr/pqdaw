#pragma once

// Instrument groups (IG.1-2; SPEC §15 2026-11-04 "instrument groups", 2026-11-06 "single-signal cables"; docs/plans/IG.md;
// model.h "Instrument groups"): which blocks are VOICE CONTEXTS — where a MIDI track's notes are played per note — and
// the transform that wraps an existing track's instrument into one (once a load migration; AU.2: the loader no longer
// calls it, the tests build their instrument groups with it: ops::wrapInstrumentGroups).
//
// THE RULE. A voice context is an INSTRUMENT GROUP: a group device (model.h "Groups") heading a MIDI track's main path,
// or one a notes cable (a wire from a MIDI track's source, port "", into its main input "" / `x`) enters (AP.2: through
// the note devices, note_devices.h — the head is the first block after the path's note run, and a cable out of a note
// device continues the notes cable into it: dissolveNoteDevices). Everything
// inside it (its members) runs per note of that source; its Out sums the voices. (GU.f7: only a group is one; the lone
// stock instruments that were contexts of their own are gone with the stock devices.)
// GU.2 (groups nest): only the OUTERMOST group fed notes is an instrument group; every device inside it at any depth
// is its member (byMember), a nested group included (it runs per note because its parent does and never voices again).
// A group fed notes inside a plain group is an instrument group of its own.
// BR22.C: a group whose CONTENT reads the notes is one too, however it was made: a notes cable drawn across its edge to a
// member that reads notes (a Phase Accumulator inside it), when nothing else reaches its main input (no audio cable, not
// on a path past its head). The inner block alone is not an instrument then — unless it plays whole notes itself
// (playsWholeNotes: something in it follows the gate — an Envelope, a sampler, an instrument plugin): that is an
// instrument inside a plain group, as above.
// Its NOTES SOURCE: a notes cable from ANOTHER MIDI track (the lowest wire id) wins over the block's own track (its main
// path's head, a notes cable from its own source) — an explicit cable is the user's choice; any other notes into it are
// not played (one source per context: to layer, use another group). The context is lowered in its source's track patch
// (lower.h "Voice contexts"), so a group on track B played by A's notes runs with A's voices.
//
// Library-free (document only), O(blocks + wires). Not RT code.

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "pq/document/model.h"

namespace pq::doc {

struct VoiceContext {
  const Device* block = nullptr;  // the instrument group
  const Track* home = nullptr;    // the block's own track
  TrackId source;                 // the MIDI track whose notes play it
  WireId feed;                    // the notes cable that feeds it (invalid: its track's main path)
  bool onPath = false;            // the block is on its home track's main path
};

struct VoiceContexts {
  std::vector<VoiceContext> list;
  std::unordered_map<uint32_t, uint32_t> byBlock;   // block device id → index
  std::unordered_map<uint32_t, uint32_t> byMember;  // a member of an instrument group → its group's index
  // The context `d` is the block of, or a member of (nullptr: neither).
  const VoiceContext* blockOf(DeviceId d) const noexcept;
  const VoiceContext* memberOf(DeviceId d) const noexcept;
  // The context `d` runs in (its own or its group's), or nullptr: `d` is outside every instrument group.
  const VoiceContext* of(DeviceId d) const noexcept;
  bool empty() const noexcept { return list.empty(); }
};

// Every voice context of `p` (active blocks of active... every track; a block of a deactivated track is listed too: the
// lowering leaves its track out anyway). In track order (forEachTrack), each track's blocks in list order.
VoiceContexts voiceContexts(const Project& p);

// Whether what group `g` (of the device list `list`) holds, at any depth, follows the notes' gate: it plays whole notes on
// its own (an instrument), not only their pitch (an oscillator's phase: a part of one).
bool playsWholeNotes(const std::vector<DevicePtr>& list, DeviceId g);

// Whether device `d` is an instrument group (a group fed notes: THE RULE).
bool isInstrumentGroup(const Project& p, DeviceId d);


// ---- Schema 18 → 19 (serialize.h): wrap each MIDI track's instrument into an instrument group ----------------------
// Sound-identical (tests/app/test_instrument_groups.cpp, every fixture: diff 0, interpreter == JIT). Per MIDI track:
//   * the main path's first active block, when it takes the notes: a meta voice run (a meta module whose chain input takes the notes and the meta modules after it the voices reach;
//     switched-off blocks between them pass the voices on) becomes the members of a new group G that takes its place on
//     the path (the path links keep their ids), the series as chain links (In → … → Out, the chain's flow: groupInCircuit's
//     rule); a group there already is an instrument group (TX.groups-fix1) and is left as it is;
//   * the meta modules off the path that ran per voice join G (they keep their wires): those a per-voice signal reached
//     (a notes cable, a note output, a wire from a member) and those that only fed members (a free-running source the
//     compiler made per voice); without a head context but with such modules, G is a group off the path fed by a notes
//     cable from the track's source;
//   * an off-path meta module another MIDI track's notes cable played (TX.cross-track's guest) gets a group of its own
//     on its track, fed by a notes cable from that source.
// No Envelope is added (it would change the sound); no polyphony is written (absent = the link's default, as before).
// New ids continue above the project's largest. Returns whether anything changed.
bool migrateToInstrumentGroups(Project& p, IdSource* ids = nullptr);

}  // namespace pq::doc

#include "pq/document/edit_core.h"

namespace pq::doc::ops {

// "Make instrument groups": migrateToInstrumentGroups as one undoable edit (new ids from `ids`): every MIDI track's
// instrument or meta voice run on its path into an instrument group. An empty edit when nothing is to wrap.
EditResult wrapInstrumentGroups(const Project& p, IdSource& ids);

}  // namespace pq::doc::ops

namespace pq::doc {

}  // namespace pq::doc
