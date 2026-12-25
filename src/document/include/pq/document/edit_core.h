#pragma once

// Edit operations library (T3.6): the core of it; the builders are in edit_tracks.h, edit_clips.h, edit_notes.h,
// edit_automation.h, edit_devices.h, edit_panels.h, edit_meta.h, edit_modules.h and edit_lanes.h (BS.4: include the ones
// used, there is no header of them all; comments that say edit_ops.h mean this set). Pure command builders, so views stay thin.
//
// Every builder reads a snapshot plus a selection and parameters and returns an `Edit`: one `Batch` (= exactly one
// history entry when dispatched) and the selection the view should show afterwards. Builders never mutate anything
// except the IdSource they are given (ids for new entities are drawn from it, as T3.4 requires: pass
// `store.ids()`). An Edit whose batch is empty changes nothing (dispatching it records no history entry).
//
//     auto e = ops::splitClips(*store.current(), store.ids(), selection, playhead);
//     if (e && !e->empty()) store.dispatch(e->command);   // one undo step; select e->clips
//
// Errors (Result): unknown ids, a selection the operation does not accept (e.g. consolidating clips with different
// tunings), parameters out of range. Nothing is half-built: an error returns no command.
//
// Cost: each builder is proportional to what it touches (the clips/notes/points it edits, plus a lookup per
// selected id), never to the project size, except the time edits (insert/delete/duplicate time), which by definition
// visit every track, lane and locator.
//
// Ableton semantics followed throughout (SPEC §6.1, §9.4, §9.6):
// - Clips on a track do not overlap: a clip placed, moved, pasted or grown over others overwrites them (covered
//   clips are removed, partly covered ones are trimmed or split).
// - Resizing a clip edge keeps every note at its absolute time (the start marker moves with the left edge).
// - Time edits (insert / delete / duplicate time) act on all tracks; clips across a cut are split.
//
// Not RT code (UI thread).

#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include "pq/core/result.h"
#include "pq/document/commands.h"
#include "pq/document/model.h"
#include "pq/document/store.h"

namespace pq::doc::ops {

struct Edit {
  Command command;  // always a Batch labelled with the operation
  // The selection after the edit (created or surviving entities), for the view to adopt.
  std::vector<TrackId> tracks;
  std::vector<ClipRef> clips;
  ClipRef noteClip;               // the clip `notes` belong to
  std::vector<NoteKey> notes;     // keys as they are in the resulting snapshot
  std::vector<BreakpointId> points;
  std::vector<TuningId> tunings;  // main tunings created or kept (T3.19)
  std::vector<DeviceId> devices;  // devices created or kept (T4.1)
  std::vector<WireId> wires;      // wires created or kept (T4.7)
  std::vector<JiGroupId> jiGroups;  // JI groups created or changed, in `noteClip` (T7.13)
  std::vector<GrooveId> grooves;    // grooves created (GL.5)
  // TB.1: every device the edit made as a copy of one it was given: (the original's id, the copy's). What the document does
  // not hold — a plugin's state now — goes from the one to the other by it (ViewContext::seedPluginCopies).
  std::vector<std::pair<DeviceId, DeviceId>> copies;
  // BR25.E: the blocks that were to go into a signal path and stand beside it instead (edit_devices.h "SOUND STAYS").
  std::vector<DeviceId> beside;

  bool empty() const noexcept;    // the batch has no commands
  const Batch& batch() const noexcept;
};
using EditResult = Result<Edit>;

// Here because the view context hands them over by value (it includes no builders); commitRecording: edit_clips.h.
// AR.1 (docs/plans/TU.md "AR.1"): automation written while recording (Automation Arm on), committed in the same "Record"
// step. One touch of a parameter: its values at song ticks in the order they were set (`samples`: tick, value; ids
// ignored; ticks never decrease; on one tick the last value counts). A touch held by a gesture (a knob drag) ends at
// `end` (its release, >= the last sample): it overwrites the lane over [first sample, end], the existing envelope
// plays again from `end`. A `latch` touch (one edit outside a gesture: a click, a typed value) holds its value up to the
// lane's next point after it (none: for good). The samples are thinned first: the fewest that keep the touch's
// polyline within `tolerance` (the parameter's unit) of every sample.
struct RecordedTouch {
  std::vector<Breakpoint> samples;
  Ticks end = 0;
  bool latch = false;
};
// One parameter's touches, in the order they happened (a later touch overwrites an earlier one where they overlap, as
// loop passes do). The lane is the parameter's existing one (wherever it is), else a new lane on its home: a track
// param's own track, a device / wire param's laneHome, a tuning param's `home` (any track); a new lane holds `before`
// (the value before the first touch) up to the first touch. `paramName`: a DeviceParam's name (AutomationLane::paramName).
struct RecordedAutomation {
  ParamRef param;
  std::string paramName;
  TrackId home;
  double before = 0.0;
  double tolerance = 0.0;
  std::vector<RecordedTouch> touches;
};

}  // namespace pq::doc::ops
