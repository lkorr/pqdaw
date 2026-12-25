#pragma once

// DocumentStore: the UI thread's owner of the document (T3.4). Holds the current snapshot, applies commands,
// records undo history, coalesces gestures and notifies listeners with the ChangeSet of every change.
//
// Gestures: a drag or knob turn dispatches many commands between beginGesture() and commitGesture(). Each one
// updates the current snapshot and notifies listeners at once (live preview: the engine gets param writes during
// the drag), but only commitGesture() records history, as ONE entry from the snapshot before the gesture to the
// last one. cancelGesture() (Esc) restores the snapshot from before the gesture and leaves no history.
//
// Late edits (VS.5): what the user has done and is still being worked out. See LateEdits.
//
// Not thread-safe: UI thread only. The engine sees the document only through the plain-data images T3.16/T3.17
// build from snapshots.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/change_set.h"
#include "pq/document/commands.h"
#include "pq/document/history.h"
#include "pq/document/model.h"

namespace pq::doc {

class DeviceLibrary;

// View state that is saved with the project but is not part of undo (Q15: fold, heights, like Ableton; selection,
// zoom and scroll stay in the views). Keyed by id, so it survives undo/redo of the entities it describes.
struct TrackView {
  bool folded = false;
  int32_t height = 0;  // px; 0 = the theme's default
};
struct LaneView {
  bool visible = true;
  int32_t height = 0;
};
// T4.13: a manual nudge of the project patch view's automatic layout (QUESTIONS Q129 item 7): world units (logical px
// at zoom 1) added to where the layout puts a band (key: its track id) or a device block (key: its device id).
// TX.resize (SPEC §15 2026-11-01 "resize, groups, and the free-device rack"): a device block's uniform scale (its face,
// panel or plain block and everything on it in proportion; S-drag in the view), kMinPatchScale … kMaxPatchScale, 1 = its
// own size. Bands keep 1. Saved as the entry's optional "scale" (written only when not 1); like the nudge, not undoable.
inline constexpr float kMinPatchScale = 0.05f;  // TX.block-drag (from 0.5)
inline constexpr float kMaxPatchScale = 3.0f;
// TX.orbit-ports (SPEC §15 2026-11-03 "orbiting ports, a round VCA, Delete on a cable"): a device block's main input /
// output PINNED on its outline at an angle (radians in [0, 2π), atan2 with y down: 0 = right, π/2 = down), the user's
// drag of the port along the block's edge; unpinned ports follow their cables. Saved as the entry's optional "pinIn" /
// "pinOut" (degrees); view state like the nudge (not undoable).
// TX.mixer-look (bug report 2026-11-03: the mixer "positioned always at the top right … though you should be able to
// move it"): a track's entry also keeps where the user PLACED its mixer (`mixerPlaced`; mixerX / mixerY: the mixer's
// top-left from its band's top-left, world units, so it travels with its band and no re-layout of the band's other
// blocks moves it). Unplaced, the layout puts the mixer at the band's top right. Saved as the entry's optional "mixerX" /
// "mixerY"; view state like the nudge (not undoable; Reset Layout clears it).
// TL.1 (SPEC §15 2026-11-08 "track lanes in the circuit view"): a track's entry also keeps its band's LANE HEIGHT (world
// units, kMinPatchLaneH … kMaxPatchLaneH; 0 = the view's default; dragging the lane's bottom edge) and whether its band's
// circuit is FOLDED (collapsed: the band shows its title strip and its lane only). Saved as the entry's optional "laneH" /
// "folded"; view state like the nudge (not undoable).
// BR.tuning-block: a MIDI track's entry also keeps whether its band's TUNING BLOCK (the view of the track's tuning, hitched
// outside its band's left edge) is OPENED to its MOS circle, and (BR.tuning-outside) whether that opened block is grown
// to the full WHEEL (the region chart left of the circle). Saved as the entry's optional "tuningOpen" / "tuningWheel";
// view state like the nudge (not undoable).
// GL.2: a MIDI or audio track's entry also keeps whether its band's GROOVE BLOCK (the view of the track's groove, hitched
// outside its band's left edge, left of the tuning block) is OPENED to its groove circle. Saved as the entry's optional
// "grooveOpen"; view state like the nudge (not undoable).
// BR.H: a block inside an opened group has a PLACE there instead of a nudge: `placeIn` its group's device id, dx / dy its
// top-left in the group's own units (from the capsule's top-left, before the group's scale), kept whatever the group's
// layouter does later (wires, blocks added or removed, sizes); 0 = none (a block outside any group: dx / dy its nudge).
// A place in another group than the block's (it was moved, an undo) counts as none. Saved as the entry's optional "in".
// IS.8c: `byHand` (saved as "byHand", only with "in"): the user put it there. The places of a group in which none is are the
// app's, held over an edit or a push, and given up when a group in it opens or closes: it is laid out afresh.
// A group's entry keeps its SLOT as its blocks got their places (its own units; 0 = the layouter's): `pinTop` its chain
// pins' row from its top-left (where its band's spine holds it) and slotW × slotH its size (what the blocks after it on
// a path make room for). Saved as the optional "slot": [pinTop, w, h].
inline constexpr float kMinPatchLaneH = 16.0f;
inline constexpr float kMaxPatchLaneH = 1024.0f;
struct PatchNudge {
  float dx = 0.0f;
  float dy = 0.0f;
  float scale = 1.0f;
  bool inPinned = false, outPinned = false;
  bool byHand = false;  // IS.8c
  float inAngle = 0.0f, outAngle = 0.0f;
  bool mixerPlaced = false;
  float mixerX = 0.0f, mixerY = 0.0f;
  float laneH = 0.0f;   // TL.1
  bool folded = false;  // TL.1
  bool tuningOpen = false;   // BR.tuning-block
  bool tuningWheel = false;  // BR.tuning-outside (only while tuningOpen)
  bool grooveOpen = false;   // GL.2
  uint32_t placeIn = 0;      // BR.H
  float pinTop = 0.0f, slotW = 0.0f, slotH = 0.0f;  // BR.H (a group's)
  bool empty() const noexcept {
    return dx == 0.0f && dy == 0.0f && scale == 1.0f && !inPinned && !outPinned && !mixerPlaced && laneH == 0.0f && !folded &&
           !tuningOpen && !tuningWheel && !grooveOpen && placeIn == 0 && pinTop == 0.0f;
  }
  friend bool operator==(const PatchNudge&, const PatchNudge&) noexcept = default;
};
// TX.orbit-ports: a pinned angle as saved (degrees in [0, 360), whole hundredths) and back; quantised angles survive a
// save and load exactly (the view pins quantised angles).
inline float patchPinDegrees(float radians) noexcept {
  constexpr float kDeg = 180.0f / 3.14159265358979f;
  float d = std::round(radians * kDeg * 100.0f) / 100.0f;
  d = std::fmod(d, 360.0f);
  return d < 0.0f ? d + 360.0f : d;
}
inline float patchPinRadians(float degrees) noexcept {
  float d = std::fmod(degrees, 360.0f);
  if (d < 0.0f) d += 360.0f;
  return d * (3.14159265358979f / 180.0f);
}
inline float patchPinQuantise(float radians) noexcept { return patchPinRadians(patchPinDegrees(radians)); }
// GU.5 (docs/plans/GU.md "Panels and the panel window"): a group's PANEL WINDOW in the project patch view — open or not,
// minimised (its title bar only), in edit or play mode, and where it floats over the canvas: its top-left from the
// canvas's top-left and its size, logical px (w, h 0: not placed yet, the view's default). View state like a nudge
// (saved with the project as the view's optional "panels", not undoable). Key: the device id (a group's window; any device face's folds).
// SM.9: the entry also keeps the panel's FOLD sections the user opened or folded (pq/document/panel.h foldLayout), in
// every host of the panel (its block, its window, the Device view): `folds` (fold element id, open), sorted by id. Saved
// as the entry's optional "folds": [[id, 0 | 1], …].
struct PanelWindowView {
  bool open = false, minimised = false, edit = false;
  float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
  std::vector<std::pair<uint32_t, bool>> folds;  // SM.9
  // SM.9: whether fold element `id` is open as the user left it (nullopt: never toggled: its default).
  std::optional<bool> foldOpen(uint32_t id) const noexcept {
    for (const auto& [f, o] : folds)
      if (f == id) return o;
    return std::nullopt;
  }
  void setFoldOpen(uint32_t id, bool o) {
    for (auto& [f, v] : folds)
      if (f == id) {
        v = o;
        return;
      }
    folds.emplace_back(id, o);
    std::sort(folds.begin(), folds.end());
  }
  bool empty() const noexcept {
    return !open && !minimised && !edit && w == 0.0f && h == 0.0f && x == 0.0f && y == 0.0f && folds.empty();
  }
  friend bool operator==(const PanelWindowView&, const PanelWindowView&) noexcept = default;
};
inline constexpr float kMaxPanelWindowCoord = 1.0e5f;  // |x|, |y|, w, h (logical px) the reader accepts
// VP.6 (docs/plans/VP.md "Editors (VP.6)"): where a plugin device's own EDITOR is shown — not at all (Off), in its own
// top-level Window (owned by the main window: always above it; `placed`: its top-left at x, y in screen px, where the
// user left it), or projected into its block in the circuit (Node: the hidden editor captured onto the block's face).
// View state like a nudge (saved with the project as the view's optional "editors", not undoable). Key: the device id.
enum class PluginEditorMode : uint8_t { Off, Window, Node };
inline constexpr int32_t kMaxEditorWindowCoord = 100000;  // |x|, |y| the reader accepts
struct PluginEditorView {
  PluginEditorMode mode = PluginEditorMode::Off;
  bool placed = false;
  int32_t x = 0, y = 0;
  bool empty() const noexcept { return mode == PluginEditorMode::Off && !placed; }
  friend bool operator==(const PluginEditorView&, const PluginEditorView&) noexcept = default;
};
struct ViewState {
  std::unordered_map<TrackId, TrackView> tracks;
  std::unordered_map<LaneId, LaneView> lanes;
  std::unordered_map<uint32_t, PatchNudge> patchNudges;  // T4.13: by raw track or device id (TX.resize: + scale)
  std::unordered_map<uint32_t, PanelWindowView> panelWindows;  // GU.5: by group (device) id
  std::unordered_map<uint32_t, PluginEditorView> pluginEditors;  // VP.6: by plugin device id
  // IS.7 (circuit_places.h): where the app's arrangement put what the user has not moved, a set per layout. Written by
  // keepCircuitHomes, and by the store at an undo, a redo and a cancelled gesture. Null: none.
  std::shared_ptr<const CircuitPlaces> circuitHomes;
  PluginEditorMode editorMode(uint32_t device) const noexcept {
    const auto it = pluginEditors.find(device);
    return it == pluginEditors.end() ? PluginEditorMode::Off : it->second.mode;
  }
};

enum class StoreEventKind : uint8_t {
  Dispatch,       // a command changed the document (inside or outside a gesture)
  Undo,
  Redo,
  GestureCommit,  // the document did not change (before == after); `changes` = the whole gesture's union
  GestureCancel,  // the document went back to the pre-gesture snapshot; `changes` = what the gesture had touched
  Reset,          // a new document was loaded; `changes` is empty (listeners rebuild everything)
  SamplesRelocated,  // T5.8: sample paths changed outside the history (relocateSamples); `changes`: Meta + samples
  PluginValues,      // VP.13a: a plugin's own values written outside the history (amendPluginValues); `changes`: params
};

struct StoreEvent {
  StoreEventKind kind;
  const Snapshot& before;
  const Snapshot& after;
  const ChangeSet& changes;
};

// VS.5: edits the user has made that are not in the document yet, since what they come to is still being worked out (the strokes
// of the Visualizer's EQ brush: a fit of some frames). They are the store's to know, because whatever comes next must find them
// done, wherever it comes from (a key, a menu, a button, a timer, a controller):
//   every edit and gesture, redo   finishes them first (so a freeze renders them, a clip takes them along)
//   settled()                      the same, for what reads the document as a whole and is no edit: saved, autosaved, exported
//   undo                           takes the newest of them back, and nothing else
//   reset                          drops them: they belong to the document that goes
// Not while a gesture is open: they come after it, as steps of their own.
// VS.49: the oldest of them may have a gesture itself: the stroke that was heard while it was painted, whose last step is still being worked out when
// the button is up (DocumentStore::leaveGesture). To everybody else that gesture is over, and what is waited for is this edit, as any other late one.
class LateEdits {
public:
  virtual ~LateEdits() = default;
  virtual size_t late() const noexcept = 0;                  // how many
  virtual std::string_view lateLabel() const noexcept = 0;   // the newest one's, as its step in the history will be called
  virtual uint64_t latePlace() const noexcept = 0;           // VS.32: … and the place it took when it was made (DocumentStore::nextPlace)
  virtual void finishLate() = 0;                             // all of them, in their order, each through DocumentStore::dispatchLate
  virtual void dropLate() = 0;                               // the newest one
  virtual bool growing() const noexcept { return false; }    // VS.49: one is heard already and not whole yet: what is heard now is not what stays
};

// VS.27: a command carried out AWAY from the store, on a snapshot of its document: what dispatching it there would have given, ready to be
// taken over (DocumentStore::dispatchLate). An edit builder draws ids: it gets an IdSource of its own that goes on where the
// store's stands, so that they are the very ones the store would have handed out, for as long as nobody has drawn one since.
// Made on any thread (a snapshot never changes; everything a builder and apply() read besides is constant while the app runs).
struct Applied {
  Snapshot before, after;
  ChangeSet changes;
  std::string label;
  IdSource idsBefore, ids;  // the store's as the edit began, and after what it drew
};
Result<Applied> applyAway(Snapshot before, const Command& c, IdSource idsBefore, IdSource ids);

using Listener = std::function<void(const StoreEvent&)>;
using ListenerId = uint32_t;

class DocumentStore {
public:
  // A new default project (makeDefaultProject).
  DocumentStore();
  // An existing project (e.g. loaded by T3.5); the id source continues after its largest id.
  explicit DocumentStore(Snapshot initial);
  DocumentStore(const DocumentStore&) = delete;
  DocumentStore& operator=(const DocumentStore&) = delete;

  const Snapshot& current() const noexcept { return current_; }
  // TB.1: which document this is: another number after every reset (open / new), unique in the process. Ids (samples,
  // tunings, tracks, devices …) mean something only inside their document: what keeps some for later (a clipboard) keeps this too.
  uint64_t serial() const noexcept { return serial_; }
  // The document with everything the user has done: late edits are finished first.
  const Snapshot& settled() {
    settle();
    return current_;
  }
  // One at a time; null: none. It outlives its registration or takes it back.
  void setLateEdits(LateEdits* e) noexcept { late_ = e; }
  LateEdits* lateEdits() const noexcept { return late_; }
  // Some wait (not: they are being brought in right now).
  bool waiting() const noexcept { return late_ != nullptr && !bringing_ && late_->late() > 0; }
  // An edit that was late: dispatch() without finishing the others first. `place`: the one it took when it was made.
  Status dispatchLate(const Command& c, uint64_t place);
  // VS.27: … that was carried out away from here. Only on the document it was made from, nothing drawn from ids() since and no gesture
  // open (`takes`; else an error and nothing happens): then it is the step that dispatching its command now would be.
  bool takes(const Applied& a) const noexcept { return !gesture_ && a.before == current_ && a.idsBefore.peek() == ids_.peek(); }
  Status dispatchLate(Applied a, uint64_t place);
  // VS.49: the open gesture goes on as one of the late edits (which has to be waiting() by now, and the oldest): inGesture() is false, undo() has it dropped
  // (LateEdits::dropLate: cancelGesture), whatever else comes has it finished first (its last dispatchReplacing, and commitLate).
  Status leaveGesture();
  Status commitLate(uint64_t place, std::string_view label = {});  // commitGesture, with the place it took when the button was let go, and as what (none: the gesture's own label)
  // VS.32: the order of what the user does, for views that have undo steps of their own (pq/views/view_steps.h). Every
  // entry of the history has its place in it (History::Entry::made, at), a late edit has it from when it was made. This
  // takes the next one, for something that is no edit; no later edit joins an entry from before it (dispatchCoalescing).
  uint64_t nextPlace() noexcept {
    coalesceKey_ = 0;
    return ++place_;
  }
  uint64_t lastPlace() const noexcept { return place_; }
  // The latest that a new entry took: whatever was undone before it cannot be done again.
  uint64_t newestEdit() const noexcept { return waiting() ? std::max(made_, late_->latePlace()) : made_; }
  // Of what undo() and redo() would take; 0: there is nothing, or a gesture is open.
  uint64_t undoPlace() const noexcept { return !canUndo() ? 0 : waiting() ? late_->latePlace() : history_.entries()[history_.cursor() - 1].at; }
  uint64_t redoPlace() const noexcept { return gesture_ || waiting() || !history_.canRedo() ? 0 : history_.entries()[history_.cursor()].at; }
  IdSource& ids() noexcept { return ids_; }
  // GU.1: the device library edits made in units resolve their params' curves with (ops::setDeviceParamValue: project
  // builders, scripts; the views set it: ViewContext::setDeviceLibrary). Null: none (the store never reads it itself).
  void setDeviceLibrary(const DeviceLibrary* lib) noexcept { devices_ = lib; }
  const DeviceLibrary* deviceLibrary() const noexcept { return devices_; }
  ViewState& view() noexcept { return view_; }
  const ViewState& view() const noexcept { return view_; }
  const History& history() const noexcept { return history_; }

  // Applies a command. A no-op command changes nothing (no history entry, no notification). On error the document
  // is unchanged. lastChanges() then describes this dispatch (empty for a no-op or an error).
  Status dispatch(const Command& c);
  // T4.4-fix1: as dispatch(), but a change dispatched with the same non-zero `key` as the one that recorded the latest
  // history entry — with nothing recorded, undone or redone since and no gesture open — joins that entry (its `after`
  // and ChangeSet) instead of adding one, still notifying every listener (each change plays at once). The circuit
  // editor's typing run in a device's text is one undo step this way. Any other dispatch, gesture, undo or redo ends the
  // run.
  Status dispatchCoalescing(const Command& c, uint64_t key);
  const ChangeSet& lastChanges() const noexcept { return *last_; }

  // Gestures (see the file comment). An empty label takes the first dispatched command's label.
  Status beginGesture(std::string label = {});
  Status commitGesture();
  Status cancelGesture();
  bool inGesture() const noexcept { return gesture_.has_value() && !gesture_->left; }  // (left: leaveGesture)
  bool gestureOpen() const noexcept { return gesture_.has_value(); }  // … or left
  // Whether the open gesture has changed param `r`, or any param of device `d` (false when none is open).
  bool gestureChanged(const ParamRef& r) const noexcept;
  bool gestureChanged(DeviceId d) const noexcept;
  // bug-live-shape: a dispatch inside a gesture that REPLACES the gesture's previous dispatchReplacing step instead of
  // adding to it: `c` is applied to the document as it was before that step (for the first one: as it is now), so a
  // drag that rebuilds its whole edit from the press every frame leaves exactly that edit, whatever its earlier frames
  // dispatched (a length it no longer changes, a mode it left). A command that is a no-op there puts that document
  // back. A dispatch that came in since the replaced step (a hardware knob, a plugin's own window) is kept: it goes into
  // the document the steps start from (AQ.21); only one that cannot, because it names what the step made, stays with
  // that step, and `c` applies on top of both. Listeners hear Dispatch with what this step and the one it replaced
  // touched. Outside a gesture: an error.
  Status dispatchReplacing(const Command& c);
  // VS.49: … carried out away from here, on stepBase() (`takesStep`; else an error and nothing happens).
  bool takesStep(const Applied& a) const noexcept { return gesture_ && a.before == stepBase() && a.idsBefore.peek() == ids_.peek(); }
  Status dispatchReplacing(Applied a);
  // VS.49: dispatch() in an open gesture, carried out away from here on current() (`takesAway`; else an error and nothing happens). `base`: after a step, the same
  // command on stepBase() too: it goes into the document the next step starts from (AQ.21).
  bool takesAway(const Applied& a, const std::optional<Applied>& base) const noexcept {
    return inGesture() && a.before == current_ && a.idsBefore.peek() == ids_.peek() && (!replacing() || (base && base->before == stepBase()));
  }
  Status dispatchAway(Applied a, std::optional<Applied> base = std::nullopt);
  // The last thing that happened is such a step: another one takes its place, or the gesture ends.
  bool replacing() const noexcept { return gesture_ && gesture_->replacing && current_ == gesture_->stepResult; }
  // What the next one is applied to: a builder of such steps works from this document.
  const Snapshot& stepBase() const noexcept { return replacing() ? gesture_->stepBase : current_; }

  // Undo/redo restore the stored snapshot pointer. Both return false when there is nothing to do or a gesture is
  // in progress (commit or cancel it first). While late edits wait undo() takes the newest of them back instead: the
  // document, its history and what can be redone stay as they are.
  bool undo();
  bool redo();
  // What undo() would do, and its label.
  bool canUndo() const noexcept { return !inGesture() && (waiting() || history_.canUndo()); }
  std::string_view undoLabel() const noexcept { return waiting() ? late_->lateLabel() : history_.undoLabel(); }

  // Replaces the document (open/new) and clears the history; ids continue after the new document's largest id.
  void reset(Snapshot s);

  // T5.8: replaces sample table entries (matched by id) in the current snapshot AND every snapshot of the history (and
  // an open gesture's base), so a relink or a Collect All and Save is not an undo step and no undo brings the old
  // path back (samples.h). Entries a snapshot does not hold are skipped there. No history entry; listeners hear
  // SamplesRelocated. Snapshots shared between entries stay shared. `kept`: one more snapshot that may be a state of this
  // document (what was saved), so that it is still the same one as the current state, a state in the history or the state
  // before an open gesture when it was.
  void relocateSamples(std::span<const SampleRef> updated, Snapshot* kept = nullptr);

  // VP.13a (review M4): values a plugin changed itself (a preset picked in its own editor, a state it loaded), as the
  // plugin device's params: written into the current document AND into every snapshot of the history (and an open
  // gesture's) where device `device` plays the same plugin (`patch`) and has that param set — no history entry, and no
  // undo brings the old values back (they are the plugin's state, which undo never restores; Q?-VP-e). Only params a
  // snapshot already sets are written (the exposed ones); a snapshot where the edit is refused (a frozen track) is
  // left as it is. Listeners hear PluginValues (the params changed in the current document).
  void amendPluginValues(DeviceId device, std::string_view patch, std::span<const DeviceValue> values);

  ListenerId subscribe(Listener l);
  // BR25: the same, and told of every end of a gesture: also of one that changed nothing (GestureCommit / GestureCancel with
  // before == after and no changes), which the others do not hear.
  ListenerId subscribeToEnds(Listener l);
  void unsubscribe(ListenerId id) noexcept;

private:
  struct Gesture {
    std::string label;
    Snapshot base;
    ChangeSet changes;
    // dispatchReplacing: the document before its last step, what that step made, what it touched.
    bool replacing = false;
    bool left = false;  // VS.49: leaveGesture
    Snapshot stepBase, stepResult;
    ChangeSet stepChanges;
    std::shared_ptr<const CircuitPlaces> homes;  // IS.7: as they were before it
  };

  void notify(StoreEventKind kind, const Snapshot& before, const Snapshot& after, const ChangeSet& changes, bool endOnly = false);
  void settle();
  Status replaceStep(Snapshot next, bool replace, std::string_view said);  // … by `next`, which step_ says the changes of
  // … up to current_, as a new entry. `homes`: ViewState::circuitHomes before it.
  void record(std::string label, const Snapshot& before, ChangeSet changes, std::shared_ptr<const CircuitPlaces> homes);
  static uint64_t nextSerial() noexcept;

  uint64_t serial_ = nextSerial();
  IdSource ids_;  // before current_: the default constructor draws the default project's ids from it
  const DeviceLibrary* devices_ = nullptr;  // GU.1
  Snapshot current_;
  ViewState view_;
  History history_;
  std::optional<Gesture> gesture_;
  LateEdits* late_ = nullptr;        // VS.5
  bool bringing_ = false;            // … they are being brought in
  uint64_t coalesceKey_ = 0;         // dispatchCoalescing: the key of the run that recorded entry coalesceAt_ − 1
  size_t coalesceAt_ = 0;
  ChangeSet step_;                   // scratch for each dispatch
  const ChangeSet* last_ = &empty_;  // what lastChanges() returns
  ChangeSet empty_;
  // Listeners live behind a pointer, so a call in progress survives the vector growing (a listener subscribing
  // another) and the listener unsubscribing itself (only flagged; entries are erased when no notification is running,
  // M3 review M11: compacting inside a notification shifted the running loop's index past a listener).
  struct Entry {
    ListenerId id;
    std::unique_ptr<Listener> fn;
    bool live = true;
    bool ends = false;  // subscribeToEnds
  };
  std::vector<Entry> listeners_;
  ListenerId nextListener_ = 1;
  uint32_t notifyDepth_ = 0;
  bool removedWhileNotifying_ = false;
  uint64_t place_ = 0, made_ = 0;  // VS.32: the last place taken; newestEdit()
  uint64_t latePlace_ = 0;        // … dispatchLate's (0: it is none)
};

}  // namespace pq::doc
