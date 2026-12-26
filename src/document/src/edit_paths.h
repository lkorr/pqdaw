#pragma once

// TX.all-free: internals of the main path's edit builders (edit_paths.cpp), shared with the device, group, rack and
// track builders. Private to pq_doc.

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/document/commands.h"
#include "pq/document/edit_core.h"

namespace pq::doc {
struct RackInfo;     // pq/document/racks.h
struct PaintTarget;  // pq/document/paint_eq.h
}
namespace pq::doc::ops {
struct PaintBandEdit;  // pq/document/paint_eq.h
}

namespace pq::doc::ops::detail {

// Builders applied in turn to a scratch snapshot (each reads what the previous made): the steps of one Batch.
class Steps {
public:
  explicit Steps(const Project& p);
  // The document after the steps so far, as if they were one command. Audit document-12: what follows a command runs here,
  // when a builder looks, once for all the steps since the last look (a builder that adds thirty steps in a row and one
  // that never looks again pay for one, or none). The reference and what it points to hold until the next step.
  const Project& doc() const {
    if (pending_) settle();
    return *snap_;
  }
  // The same without that: for reads of the blocks, their groups and settings and the cables' ends. What only a follow-up
  // corrects may be stale in it: Wire::chain (asPlaced tells), panels, device lanes, mappings, a sidechain switch.
  const Project& blocks() const noexcept { return *snap_; }
  Status add(const Command& c);
  Status add(const EditResult& e);  // its batch's commands, in order
  // FD.8: several steps at once — applied in turn like add() of each, but as the steps of one command (apply.cpp
  // "runs": blocks appended, cables between blocks and blocks removed go in one pass each; what follows a command runs
  // once, after the last). A module's inside is thousands of steps: this, not a loop of add().
  Status addAll(std::span<const Command> steps);
  Status addBlocks(TrackId track, const BlockSet& set);  // its devices appended to `track`, then its wires and its lanes
  Status removeAll(std::span<const DeviceId> devices);   // RemoveDevice of each
  std::vector<Command> commands;

private:
  Status take(std::span<const Command> steps);
  void settle() const;
  mutable Snapshot snap_;
  mutable Snapshot settled_;     // the document at the last look: the follow-ups compare with it
  mutable ChangeSet changes_;    // since then
  mutable bool pending_ = false;
  mutable std::optional<Error> refused_;  // a follow-up that could not be applied: the next step says so
};

// A wire end: a device, or (device invalid) a track's source (a wire's start) / mixer (its end).
struct End {
  DeviceId device;
  TrackId track;
};
// A main link (kMainPort at both ends) from `from` to `to`, a fresh id.
Wire mainLink(IdSource& ids, const End& from, const End& to);
End endFrom(const Wire& w);
End endTo(const Wire& w);
bool hasEnds(const Project& p, const Wire& w);  // a wire with the same two ends exists
// Splices block `device` (of `track`, off its path) into the track's main path at `slot` (0: right after the source;
// kAppend or past the end: last). No path at all: source → it → mixer.
Status splice(Steps& k, IdSource& ids, TrackId track, DeviceId device, uint32_t slot);
// ---- BR25.E "Sound stays" (edit_devices.h): the one place that decides whether an added block goes into a signal path. ----
// What arrives where a block is to go.
struct Arrival {
  std::vector<Wire> from;  // a cable of each source, for where it starts (its end is not read); none: nothing arrives
  // Whether a block there runs per voice. In a rack chain (`chain`) that takes a walk over the whole project (voiceContexts) and few
  // blocks depend on it, so it is worked out when it is first asked for; `in`, the project of the arrival, is still there then.
  mutable std::optional<bool> voices = false;
  DeviceId chain;
  const Project* in = nullptr;
  bool perVoice() const;
};
// At slot `slot` of `t`'s main path, as splice would feed a block there.
Arrival arrivesOnPath(const Project& p, const Track& t, uint32_t slot);
// At position `index` of rack chain `chain`'s series, as intoChain would (edit_racks.cpp).
Arrival arrivesInChain(const Project& p, DeviceId chain, uint32_t index);
// Whether sound reaching block `d`'s main input at `at` comes out of it again, by its ports and what they are declared to be.
bool passesSound(const Project& p, const DeviceLibrary* lib, DeviceId d, const Arrival& at);
// Whether block `d` is to stand beside the path there: sound arrives, and would not come out of it.
bool staysBeside(const Project& p, const DeviceLibrary* lib, const Arrival& at, DeviceId d);
// Block `d`, wired into no series, is left beside the path: at its track's top level (a rack chain shows what is in its series only)
// and, when it reads its main input as a signal and nothing feeds that, with a cable from what arrives. `e`, the edit being made, names it.
Status putBeside(Steps& k, IdSource& ids, const DeviceLibrary* lib, const Arrival& at, DeviceId d, Edit& e);
// `e`, which made block `d` of a path or a rack chain another one in its place: when the sound came out of the old one and does
// not come out of the new one, the series closes round it and it stands beside it.
EditResult healed(const Project& p, IdSource& ids, DeviceId d, EditResult e);
// Rack chain `chain`'s series once more, without its member `d` (whose cables in it go). edit_racks.cpp.
Status outOfChain(Steps& k, IdSource& ids, DeviceId chain, DeviceId d);
// Takes `device`'s main-port wires away, joining every wire into its main input to every wire out of its main output
// (a path through it stays connected); the device and its other wires stay.
Status detach(Steps& k, IdSource& ids, const DeviceLibrary* lib, DeviceId device);
// CD.1: the same of several blocks in series, `first` … `last`: what feeds the first joined to what the last feeds.
Status detach(Steps& k, IdSource& ids, const DeviceLibrary* lib, DeviceId first, DeviceId last);
// AQ.7: the order that lists every group of `devices` before what is inside it (AddDevice is checked against the list so
// far), stable: indices into `devices`; `depth` (optional) gets each index's depth inside the set.
std::vector<size_t> groupsFirst(const std::vector<DevicePtr>& devices, std::vector<uint32_t>* depth = nullptr);
// AQ.7 (edit_racks.cpp): whether `d` (of `t`) is an instrument where it is: a device of that kind, a group fed the notes
// (instrument_groups.h), or the block an Instrument Rack's chain feeds them to.
bool playsTheNotes(const Project& p, const Track& t, const Device& d);
// What belongs to a rack besides its chains: its macros and its selector.
std::vector<DeviceId> rackControls(const RackInfo& r);
// Wires `chain` in parallel with `like` (the same feeds and sums): two chains of one rack.
Status parallel(Steps& k, IdSource& ids, DeviceId like, DeviceId chain);
// `stage` — one block, or a rack's chains —, members of rack chain `chain` in no series yet, into the chain's series at
// `index` (counted on its devices; kAppend: last). `instrument`: it takes the chain's notes, in place of the instrument
// there (refused in an Audio Effect Rack).
Status intoChain(Steps& k, IdSource& ids, DeviceId chain, const std::vector<DeviceId>& stage, uint32_t index, bool instrument);

// A value block set to `value` in its curve's units (the knob position that gives it; nothing when it is there). edit_eq.cpp.
Status setUnits(Steps& k, DeviceId block, double value);
// VS.13: EQ band `band` (no band of its chain soloed) once more, right after it: its blocks, the cables into them and their automation,
// all but that of its Frequency, Q, Gain and Threshold, which a brush stroke brings itself. The copy. edit_eq.cpp.
Result<DeviceId> copyBand(Steps& k, IdSource& ids, DeviceId band);
// VS.46: the bands of EQ `from` (Stereo, as made) into chain A of `into`, after its own, `from` taken off its way and removed, its Output added:
// the bands keep their ids and all that is on them. Whether that sounds the same is the caller's to know (paint_eq.h eqMerge). edit_eq.cpp.
Status moveBands(Steps& k, IdSource& ids, DeviceId into, DeviceId from);
// VS.46: ops::paintBands without gatherPaintEqs, for what is a part of another edit (a stroke that is moved, what an eraser leaves): the
// EQ that edit works on stays the one `target` names. `target` can be drawn on (paintRefusal). paint_eq.cpp.
EditResult paintBandsThere(const Project& p, IdSource& ids, const PaintTarget& target, std::span<const PaintBandEdit> edits, std::string label);
// `e`, which makes EQ `eq` one of its presets, with the bands an EQ brush painted in it again: a preset has none (edit_modules.h
// presetBlocks), and the strokes belong to the song. Any other module, or an EQ nobody painted on: `e` as it is. edit_eq.cpp.
// Strokes that differ between the sides of an EQ in L/R or M/S stay on theirs. A preset that does the same on both sides, as every one in
// Stereo does, is laid into both, and the EQ keeps its mode: it sounds as the preset does (but for its dynamic bands, each of which hears
// its own side then). Between L/R and M/S with a preset whose sides differ too there is no such EQ: the strokes of the first side that has
// some act on both, the others are left out. `also` (when given) says so.
EditResult withStrokes(const Project& p, IdSource& ids, DeviceId eq, EditResult e, std::string* also);
// `l` once more, with fresh ids, on the same control of block (or cable) `owner`. edit_blocks.cpp.
LanePtr laneAgain(const AutomationLane& l, IdSource& ids, uint32_t owner);

}  // namespace pq::doc::ops::detail
