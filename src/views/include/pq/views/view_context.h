#pragma once

// ViewContext (T3.7): the controller every view works through. It owns the DocumentStore (the project), routes
// global actions (undo/redo, new/open/save, transport, detail view), keeps the view state that is not part of the
// document (start marker, grid, which panels are shown) and tells views when that state changes.
//
//   ViewContext ctx(transport);           // a new default project
//   ui::UiTree tree; ...
//   Shell shell(tree, ctx);               // the main window layout (pq/views/shell/shell.h)
//
// Views read the document from ctx.doc() / ctx.store(), edit it only through commands (pq::doc::ops builders,
// store().dispatch or begin/commitGesture for drags: one undo step per gesture), subscribe to document changes with
// ctx.subscribe(...) and to view-state changes with ctx.observe(...). Both return RAII handles that unsubscribe.
//
// Actions: views register their actions in ctx.actions() (string id → handler, before the keymap is applied) and
// set a keymap scope (ctx.scope("arrangement")) on their root widget. The keymap file (assets/keymaps/ableton.json)
// binds chords to action ids; a binding marked "implemented" whose action is not registered fails applyKeymap.
//
// Project I/O: newProject / openProject / saveProject / saveProjectAs take explicit directories (tests, CLI); the
// file.* actions ask the FileDialogs the app installs (SDL dialogs; asynchronous, the callback runs on the UI
// thread). Without dialogs, file.open / file.saveAs are disabled and file.save of an untitled project reports an
// error in the status line.
//
// UI thread only. Nothing here is RT-safe.

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/core/grid.h"
#include "pq/core/result.h"
#include "pq/document/audibility.h"
#include "pq/document/circuit_places.h"
#include "pq/document/edit_core.h"
#include "pq/document/lanes.h"
#include "pq/document/midi_export.h"
#include "pq/document/model.h"
#include "pq/document/module_enums.h"
#include "pq/document/pitch_resolve.h"
#include "pq/document/samples.h"
#include "pq/document/store.h"
#include "pq/ui/actions.h"
#include "pq/ui/keymap_file.h"
#include "pq/ui/theme_parts.h"
#include "pq/views/clipboards.h"
#include "pq/views/computer_keyboard.h"
#include "pq/views/export/export_port.h"
#include "pq/views/island_order.h"
#include "pq/views/shelved.h"
#include "pq/views/track_renders.h"
#include "pq/views/transport_port.h"

namespace pq {
class TapRing;  // pq/core/tap_ring.h (TX.spectrum: the analysis taps)
struct NoteStageStatus;  // pq/core/note_stage_status.h (AP.6)
}

namespace pq::dsp {
struct ConvIrSummary;  // pq/dsp/conv_irs.h (CV.2)
}  // namespace pq::dsp
namespace pq::views {

class PluginEditors;  // VP.6 (pq/views/plugin_editors.h)

class AudioPrefsPort;  // pq/views/prefs/audio_prefs.h
class PluginScanPort;  // pq/views/prefs/plugin_prefs.h (VP.7)
class MacroMode;       // pq/views/macro/macro_mode.h (T8.1)
class ProjectTabs;     // pq/views/project_tabs.h (TB.5)
class SongSpace;       // pq/views/song_space.h (SS.1)
class RenderEditPort;  // pq/views/render_edit_port.h (FZ.4)
struct RenderEditJob;
class Waveforms;       // pq/views/waveforms.h (T5.5)
class SampleAnalysis;  // pq/views/sample_analysis.h (T6.8)
class FileProbes;      // pq/views/file_probes.h (T5.7)
struct ProbedFile;
class NotePreviews;    // pq/views/note_preview.h (AP.7)
class Library;         // pq/views/browser/library.h (T5.10)
class ModulationSource;  // pq/views/device_chain/wiring.h (T4.7)
class VoiceTapReader;    // pq/views/meta/meta_face.h
class GroupResponses;    // pq/views/panel/group_responses.h (EQ.4)
class LiveModulation;    // pq/views/live_modulation.h (bug-mod-ghost)
class TonePort;          // pq/views/tone_port.h (VZ.3)
class VisualizerPort;    // pq/views/visualizer_port.h (VS.2)
class ViewSteps;         // pq/views/view_steps.h (VS.32)
class ClipView;          // pq/views/piano_roll/clip_view.h (PR.1: the clip views the pianoroll actions act on)
class MixerController;   // pq/views/mixer/mixer.h
struct TransformMemory;  // pq/views/transform_menu.h (TF.1)
namespace devices {
class AnalysisHub;  // pq/views/devices/analysis.h (TX.spectrum)
class SpectrumFeed;
}  // namespace devices
}  // namespace pq::views
namespace pq::doc {
class GroupMixIndex;  // pq/document/panel.h
enum class NotesRule : uint8_t;  // pq/document/tuning_notes.h (TW.1)
}  // namespace pq::doc
namespace pq::views::circuit {
class PatchPlayer;  // pq/views/circuit/patch_player.h
}  // namespace pq::views::circuit
namespace pq::doc {
class DeviceLibrary;  // pq/document/devices.h
struct LoweredProject;  // pq/document/lower.h
struct LoadedProject;   // pq/document/serialize.h
class CablePlan;
class CablePlans;
struct PaintEq;         // pq/document/paint_eq.h
struct PaintTarget;
struct PaintHome;
struct TrackEqs;
struct RackInfo;        // pq/document/racks.h
struct VoiceContexts;   // pq/document/instrument_groups.h
struct WiresByTrack;    // pq/document/racks.h
}  // namespace pq::doc
namespace pq::views {

// Bits passed to ctx.observe() callbacks: which part of the view state changed.
namespace view_change {
inline constexpr uint32_t kTransport = 1u << 0;  // play state requested, start marker moved, follow switched
inline constexpr uint32_t kGrid = 1u << 1;       // grid spec or the focused editor's resolved division
inline constexpr uint32_t kLayout = 1u << 2;     // detail view shown/hidden or switched clip ↔ device, browser
inline constexpr uint32_t kProject = 1u << 3;    // project directory, name or unsaved-changes state
inline constexpr uint32_t kStatus = 1u << 4;     // status line text
inline constexpr uint32_t kTool = 1u << 5;       // draw mode (B) toggled (T3.11)
inline constexpr uint32_t kDetailClip = 1u << 6; // the clip shown in the clip view changed (T3.11)
inline constexpr uint32_t kSignal = 1u << 7;    // KB.3: the engine is active again (a key, MIDI in, an audition): the
                                                // signal polls that stopped while it slept (meters, cable glow, faces,
                                                // cost labels, modulation rings) re-arm
inline constexpr uint32_t kAutomation = 1u << 8;     // automation overridden / re-enabled (T3.15)
inline constexpr uint32_t kSelection = 1u << 9;      // the selected track changed (T3.x-fix-look: the control bar's chip)
inline constexpr uint32_t kInfo = 1u << 10;          // the hovered widget's info text changed in place (T3.19: the roll's pitch readout)
inline constexpr uint32_t kDevices = 1u << 11;       // the device library changed (T4.1: the device menu, panels)
inline constexpr uint32_t kModulation = 1u << 12;    // the modulation source changed (T4.7: the knobs' live rings)
inline constexpr uint32_t kSamples = 1u << 13;       // the samples were resolved again (T5.4: the playback link)
inline constexpr uint32_t kWaveforms = 1u << 14;     // a waveform overview arrived or grew (T5.5: views drawing audio)
inline constexpr uint32_t kLibrary = 1u << 15;       // the browser's places, index or tags changed (T5.10)
inline constexpr uint32_t kShowAutomation = 1u << 16; // T4.18: a view asked to show a parameter's automation lane
inline constexpr uint32_t kAnalysis = 1u << 17;      // TX.spectrum: new analysis taps exist (displays without a feed look again)
inline constexpr uint32_t kResponses = 1u << 18;     // EQ.4b: the app's lowering of the current structure arrived (the response displays draw again)
inline constexpr uint32_t kTimeWindow = 1u << 19;    // TL.1: the shared visible time range (TimeWindow) moved or zoomed
inline constexpr uint32_t kSampleAnalysis = 1u << 20; // T6.8: a sample's transients / tempo arrived (SampleAnalysis)
inline constexpr uint32_t kKeyboard = 1u << 21;       // KB.1: the computer keyboard's state, or the auto-armed track; VS.19:
                                                      // who is listened to (listen()): what a mixer's buttons show beside the document
inline constexpr uint32_t kLiveNotes = 1u << 22;      // TU.2: a note the UI plays started or ended (the computer
                                                      // keyboard's held(), an audition: lastAudition()); TU.2b:
                                                      // or a hardware MIDI-in note (TransportPort::liveMidiNotes)
inline constexpr uint32_t kWireErrors = 1u << 23;     // WI.2: the wires the playback link cut from its compile changed
inline constexpr uint32_t kFreeze = 1u << 24;         // FZ.3: a frozen track's render status (or its slot) changed
inline constexpr uint32_t kMacro = 1u << 25;          // T8.1: macro mode (on / off, layer, cursor, anchor, composition)
inline constexpr uint32_t kPanelFolds = 1u << 26;     // SM.9: a group panel's fold section opened or folded (view state)
inline constexpr uint32_t kNotePreview = 1u << 27;    // AP.7: a roll preview arrived, or the preview switch flipped
inline constexpr uint32_t kPrefs = 1u << 28;          // OP.2: the view preferences changed (ViewContext::setViewPrefs)
inline constexpr uint32_t kLaneTab = 1u << 29;        // FD.10: the selected lane tab changed (ViewContext::setLaneTab)
inline constexpr uint32_t kModFocus = 1u << 31;      // MD.1: the cables whose depth arcs the knobs show changed
inline constexpr uint32_t kMidiMap = 1u << 30;       // VP.9: MIDI Map mode on / off, its picked control, a learn
}  // namespace view_change

// BR22.L: a text typed into a field of a face that does not parse yet (a Math module's equation), kept while the focus is
// elsewhere; `stored` is the document's text it was typed over (the document moved on: the draft is not shown).
struct TextDraft {
  std::string text, stored;
};

// FZ.3 (docs/plans/RB.md FZ.3): what the views show of a frozen track's render (the playback link's FreezeStatus,
// pq/app/freeze_service.h, without the app types). None: not frozen, or no freeze source (tests, scenes).
struct FreezeView {
  enum class State : uint8_t { None, Rendering, Ready, Failed };
  State state = State::None;
  float progress = 0.0f;  // Rendering: 0 … 1
  std::string error;      // Failed
  bool waiting = false;   // Rendering: it has not begun (others go first)
  bool operator==(const FreezeView&) const = default;
};
// FZ.3: where the views read it (the playback link, ProjectLink::attach). `generation` bumps whenever any status may
// have changed (renders queued, progress, results, a render's slot published): the context compares it and reads the
// frozen tracks' statuses only then. `slot`: the clip slot a frozen track plays its render from (graph::kNone: live);
// the cable views draw that track's dropped wires Inactive (doc::wireStates with frozenSlotOf). Any of them may be null.
struct FreezeSource {
  std::function<uint64_t()> generation;
  std::function<FreezeView(doc::TrackId)> status;
  std::function<uint32_t(doc::TrackId)> slot;
};
// FZ.3: a clickable action the status line offers next to its message (the "Unfreeze" of a refused edit).
struct StatusAction {
  std::string label;
  std::function<void()> run;
  explicit operator bool() const noexcept { return static_cast<bool>(run); }
};

// What a tuning control is about (T3.14; TU.3): one clip, one track, a named tuning, or the project's default. Every
// tuning is a named project tuning, so an EDIT always edits the named tuning the target resolves to (mos_wheel.h
// targetTuningId: SetTuningParam / SetTuningDef), and every clip and track linked to it changes with it; what the
// target CHOOSES is its assignment (a clip's / track's Inherit or tuning; the project's default tuning).
struct TuningTarget {
  enum class Kind : uint8_t { Clip, Track, Main, Project };
  Kind kind = Kind::Main;
  doc::ClipRef clip{};   // Kind::Clip
  doc::TrackId track{};  // Kind::Track (and the clip's track for Kind::Clip)
  doc::TuningId main{};  // Kind::Main
  static TuningTarget forClip(doc::ClipRef c) { return {Kind::Clip, c, c.track, {}}; }
  static TuningTarget forTrack(doc::TrackId t) { return {Kind::Track, {}, t, {}}; }
  static TuningTarget forMain(doc::TuningId id) { return {Kind::Main, {}, {}, id}; }
  static TuningTarget forProject() { return {Kind::Project, {}, {}, {}}; }
};

enum class DetailMode : uint8_t { Clip, Device };

// CI.1: where the circuit key shows the circuit (ViewPrefs::circuitMode): the project patch view over the track area or in
// a floating window; the clicked device's circuit inside its frame in the Device view, or under its track's row in the
// arrangement.
enum class CircuitMode : uint8_t { InPlace, Floating, DeviceStrip, TrackRow };
inline constexpr size_t kCircuitModes = 4;
inline constexpr const char* kCircuitModeIds[kCircuitModes] = {"inPlace", "floating", "deviceStrip", "trackRow"};  // the settings file
inline constexpr const char* kCircuitModeNames[kCircuitModes] = {"In place", "Floating", "In device", "In track"};

// IS.5: the ways the circuit can be laid out, as they are offered (ViewPrefs::circuitLayout; the circuit window's title bar,
// View > Circuit Layout). None: tracks as strips under each other.
struct CircuitLayoutChoice {
  std::optional<doc::CircuitLayout> layout;
  const char* id;  // the settings file
  const char* name;
  const char* info;
};
inline constexpr std::array<CircuitLayoutChoice, 2> kCircuitLayoutChoices{{
    {std::nullopt, "classic", "Classic", "The selected tracks as strips under each other, each with its lane."},
    {doc::CircuitLayout::Islands, "islands", "Islands",
     "The whole song: every track an outline round its circuit, inside its group's. Selecting a track goes to it."},
}};

// app-8: what Don't Save (or, `discard`, the recovery window's Discard) does with `n` takes and bounces, in words.
std::string untitledTakesText(size_t n);
std::string discardTakesText(size_t n);
// The status line's words for a project that does not open: why, and what to do next.
std::string openFailureText(std::string_view dirUtf8, const Error& e);

// Asked before discarding unsaved changes (new / open / quit).
enum class SaveChoice : uint8_t { Save, Discard, Cancel };

// Platform dialogs (the app implements them with SDL3's file dialogs and message boxes). Callbacks must be invoked
// on the UI thread (the SDL implementation marshals them through the event queue). An empty path = cancelled.
class FileDialogs {
public:
  using PathCallback = std::function<void(std::string pathUtf8)>;
  virtual ~FileDialogs() = default;
  // A project to open: the path of its project.pqd or its directory (see projectDirFromPickedPath).
  virtual void chooseProjectToOpen(PathCallback done) = 0;
  // Where to save: a new project name/directory (see projectDirFromPickedPath).
  virtual void chooseProjectToSave(std::string_view suggestedName, PathCallback done) = 0;
  // Unsaved changes in `projectName`: save them first, discard them, or cancel the operation. Synchronous.
  virtual SaveChoice askSaveChanges(std::string_view projectName) = 0;
  // app-8: the same for an untitled project whose folder holds `recordings` takes and bounces (≥ 1), changed or not:
  // untitledTakesText says what Don't Save does with them.
  virtual SaveChoice askSaveUntitled(std::string_view projectName, size_t /*recordings*/) { return askSaveChanges(projectName); }
  virtual void tell(std::string_view /*text*/) {}  // app-8: a message with OK alone. Synchronous
  // TB.5: a question with one way on, the button `yes` (true), or Cancel. Synchronous. The default goes on.
  virtual bool confirm(std::string_view /*question*/, std::string_view /*yes*/) { return true; }
  // AL.1: an Ableton Live Set (.als) to import as a new project. The default implementation cancels (no dialogs).
  virtual void chooseAbletonSet(PathCallback done) { done(std::string()); }
  // AL.1: a read-only text report (the import's skipped items). The default does nothing (tests, scenes).
  virtual void showReport(std::string_view /*title*/, std::string_view /*text*/) {}
  // A Scala scale file (.scl) to import as a tuning (T3.14). The default implementation cancels (no dialogs).
  virtual void chooseScalaFile(PathCallback done) { done(std::string()); }
  // VP.8: where to save a Scala export (the .scl; the .kbm goes beside it; `suggestedName` e.g. "Main.scl"). The default
  // cancels.
  virtual void chooseScalaFileToSave(std::string_view /*suggestedName*/, PathCallback done) { done(std::string()); }
  // A patch file (.pqp) to open in the circuit view (T4.2). The default implementation cancels (no dialogs).
  virtual void choosePatchFile(PathCallback done) { done(std::string()); }
  // T5.8: a folder to search for missing samples (Relink). The default implementation cancels (no dialogs).
  virtual void chooseFolder(PathCallback done) { done(std::string()); }
  // MF.3: where to save a MIDI export (a .mid file; `suggestedName` e.g. "Lead.mid"). The default cancels.
  virtual void chooseMidiFileToSave(std::string_view /*suggestedName*/, PathCallback done) { done(std::string()); }
  // T5.10: the browser's context menu: show a file in Explorer (selected), move a file to the Recycle Bin (an error,
  // in words for the status line: it was not put there; it is never deleted instead). The defaults do nothing (tests, scenes).
  virtual void showInExplorer(const std::string& /*pathUtf8*/) {}
  virtual Status recycle(const std::string& /*pathUtf8*/) { return Error{ErrorCode::Io, "the Recycle Bin is not available", {}}; }
};

// What a file dialog returned → the project directory: "…/X/project.pqd" → "…/X"; "…/Song.pqd" → "…/Song" (a save
// dialog with a .pqd filter appends the extension to a new name); anything else is the directory itself. Trailing
// separators are dropped. Pure string work, '/' and '\\' both accepted.
std::string projectDirFromPickedPath(std::string_view picked);
// TB.5: whether two paths name one folder (absolute, case and separators ignored).
bool sameFolder(std::string_view a, std::string_view b);
// The display name of a project directory: its last path component ("Untitled" for an empty path).
std::string projectNameOf(std::string_view dirUtf8);

// SP.1: the order of the sample picker's results (pq/views/browser/sample_picker.h): the search's, or by use count
// (pq/library/usage.h) first.
enum class SampleSort : uint8_t { Relevance, MostUsed };
inline constexpr const char* kSampleSortNames[] = {"relevance", "mostUsed"};  // as saved in the user settings

// VS.3: how the Visualizer's stereo image follows the sound (views/src/visualizer/stereo_pane.h, response_card.h): the times
// of its ballistics, the levels between which a ribbon goes from invisible to full, and how (0: in a straight line).
struct VisualizerResponse {
  float attackMs = 60.0f, releaseMs = 400.0f, widthMs = 400.0f;
  float floorDb = -82.0f, ceilDb = -18.0f;
  float contrast = 60.0f;  // %
  bool hold = true;  // what falls silent stays where it was
  bool operator==(const VisualizerResponse&) const = default;
};

// VS.10: how the Visualizer's spectrogram is seen (views/src/visualizer/turn_view.h): from above, turned, or from the front.
enum class VisualizerTurn : uint8_t { Flat, Turned, Front };
inline constexpr const char* kVisualizerTurnIds[] = {"flat", "3d", "front"};  // the settings file

// VS.17: how what the EQ's lines and strokes do is shown in the spectrogram (views/src/visualizer/eq_marks.h).
enum class MarkLook : uint8_t { Cloud, Outline, Contours, Off };
inline constexpr const char* kMarkLookIds[] = {"cloud", "outline", "contours", "off"};  // the settings file

// T4.15: view preferences that are not part of a project (kept by the app in its user settings).
struct ViewPrefs {
  bool circuitShowInactive = false;  // the circuit editor's Inactive toggle: draw switched-off branches (dimmed)
  float browserWidth = 440.0f;       // T5.11: the browser's width (logical px; its right edge is a resize handle)
  bool dragOut24Bit = false;         // T5.12: clips dragged out to Explorer render as 24-bit WAV (else 32-bit float)
  // TX.free-rack: the Device view's free-device rack — expanded, and its canvas's height (logical px; its bottom edge
  // is a resize handle).
  bool freeRackOpen = false;
  float freeRackHeight = 200.0f;
  // BR.I: the detail area's height the user set by dragging the body splitter (logical px); 0: it follows the Device
  // view's tallest panel (DeviceChainView::onFitHeight). A double-click on the splitter clears it.
  float deviceViewHeight = 0.0f;
  // T6.8 (Preferences → Warp; Q?-M6-a item 10): a dropped sample longer than 8 s is warped when its tempo is known (a
  // tempo tag or name, else a detection of confidence >= 0.6); the mode used whenever a clip gets warped from Off by
  // auto-warp or a warp command (never Off or Re-Pitch-less: any warped mode).
  bool autoWarpLongSamples = false;
  doc::AudioWarp defaultWarpMode = doc::AudioWarp::Beats;
  // QZ.1: Quantize Settings of audio clips (pq/views/audio_clip/clip_quantize.h): the lines per beat (0: the grid as it is
  // shown; kAudioQuantizeDivisions) and how far a hit goes, %.
  int32_t audioQuantizeDivision = 0;
  int32_t audioQuantizeAmount = 100;
  static constexpr int32_t kAudioQuantizeDivisions[] = {0, 1, 2, 3, 4, 6, 8};  // Grid, 1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32
  // T6.7b (Preferences → Record): the manual record offset, ms, signed, within ±kMaxRecordOffsetMs. Added to the record
  // latency (engine::Recorder::setManualOffset, in frames at the engine's rate): positive = recorded audio moves earlier.
  float recordOffsetMs = 0.0f;
  static constexpr float kMaxRecordOffsetMs = 100.0f;
  // AS.1 (Preferences → Record → Saving): the edited document is autosaved into this run's Unsaved session folder
  // (pq/app/autosave.h); off: nothing is written and an existing autosave is deleted.
  bool autosave = true;
  // EX.2: the Export Audio window's choices (pq/views/export/export_port.h).
  ExportPrefs exportAudio;
  // MF.3: the last MIDI export mode chosen in the clip menu (Export MIDI); MIDI clips dragged out use it.
  doc::MidiExportMode midiExportMode = doc::MidiExportMode::Mpe;
  // GZ.1: the editing grid as it was last set (adaptive density or fixed value, tuplet): the next start has it, and the
  // other open projects. Snap and Off are not kept: snap is always on here, off never.
  GridSpec grid{};
  // T8.1 (Preferences → MIDI → Macro mode): the macro-mode key preset, the stem of a file in assets/macro.
  std::string macroPreset = "trainer";
  // OP.2 (Preferences → Display): how often meters, visualiser faces, analysers, modulation rings and cable glow are
  // redrawn, Hz: 30 or 60 (ui::UiTree::setReadoutRate; the Shell applies it to its tree at once). The playhead and
  // whatever is being dragged stay at the display's rate.
  uint32_t readoutHz = 60;  // BR.AQ: 60 by default (was 30): capped by the display's refresh (readoutPasses)
  static constexpr uint32_t kReadoutRates[] = {30, 60};
  // SP.1: the sample picker's sort (its header; Tab in the picker).
  SampleSort samplePickerSort = SampleSort::Relevance;
  // SP.4: it opens on All (every place, one ranked list) instead of the Samples folder's tree: what was chosen last.
  bool samplePickerAll = false;
  // SP.2: the picker's size, logical px (0: its default; the right / bottom edges drag it).
  float samplePickerWidth = 0.0f, samplePickerHeight = 0.0f;
  // PR.1 (Preferences → Display → Windows; docs/plans/UX.md D1): the MIDI clip editor Docked in the detail view (Live's
  // layout, the default) or Floating: a movable window over the app (pq/views/piano_roll/clip_window.h) while the
  // detail view shows the device chain. ZW.4: the place and size of both editors' window (logical px from the main window's
  // top-left; w, h 0: the default size). It opens by the clip until the user drags it somewhere (clipWindowPlaced): from
  // then on there.
  bool floatingClipEditor = false;
  float clipWindowX = 0.0f, clipWindowY = 0.0f, clipWindowW = 0.0f, clipWindowH = 0.0f;
  bool clipWindowPlaced = false;
  // ZW.6: that window is wanted (the piano roll's, the sample window): it comes with the first clip clicked and stays up from
  // then on, whatever is selected or dragged. Off (its ×, view.toggleClipWindow): no click opens it; the same key, View >
  // Clip Editor Window or a double-click on a clip does.
  bool clipWindowOpen = true;
  // ZW.1 (Preferences → Display → Windows → Sample Editor): the audio clip panel Docked in the detail view (the default,
  // with the popup around the clip) or as a Zoom window that opens under the selected clip, joined to it by a lens
  // (pq/views/audio_clip/sample_window.h). ZW.4: its place and size are the clip editor's (clipWindow*).
  bool sampleWindow = false;
  // CW.1 / CI.1 (Preferences → Display → Windows → Circuit, View > Circuit View): where the circuit key (view.togglePatch)
  // shows the circuit — the project patch view In place (over the track area, the default) or Floating in a window beside
  // the arrangement (pq/views/project_patch/circuit_window.h), and that window's place; or only the clicked device's own
  // circuit, built into the normal views (pq/views/project_patch/inline_circuit.h).
  CircuitMode circuitMode = CircuitMode::InPlace;
  // CI.3 (View > Keep Circuit Mixers in View): the floating circuit's column of track headers and mixers stays at the
  // window's right edge whatever the pan and zoom. Off (the default): it is at the lanes' right end and scrolls with them.
  bool circuitPinMixers = false;
  bool visualizerMixer = true;  // VS.34: the Visualizer's names are a small mixer
  float circuitWindowX = 0.0f, circuitWindowY = 0.0f, circuitWindowW = 0.0f, circuitWindowH = 0.0f;
  std::optional<doc::CircuitLayout> circuitLayout;  // IS.5: one of kCircuitLayoutChoices
  IslandOrder islandOrder = IslandOrder::Track;     // IS.16: in which order the islands lie
  // VS.2: the Visualizer's place (as the circuit window's), the height of its upper view, and which of the two it shows.
  float visualizerX = 0.0f, visualizerY = 0.0f, visualizerW = 0.0f, visualizerH = 0.0f;
  float visualizerSplit = 220.0f;
  bool visualizerStereo = true, visualizerSpectrogram = true;
  VisualizerTurn visualizerTurn = VisualizerTurn::Flat;  // VS.10
  bool visualizerSummed = false, visualizerAfter = false, visualizerCancelled = false;  // VS.12: Summed | After | the marks
  bool visualizerAhead = true;                           // VS.23, VS.48: what lies after the playhead is seen while it plays
  MarkLook visualizerMarks = MarkLook::Cloud;            // VS.13, VS.17: what the EQ's lines and strokes leave in the picture
  MarkLook visualizerMarkLook = MarkLook::Cloud;         // … and when they are switched on again (never Off)
  bool visualizerMarkLines = false;                      // VS.37: a line along the middle of each too
  bool visualizerSoloShows = false;                      // VS.19: a solo made in the highlight's card is seen too, not only heard
  float visualizerTilt = 1.5f;                           // VS.43: the tilt of its heights, dB an octave (visualizer/print_compose.h kSlope)
  bool visualizerPlane = true;                           // VS.25: the EQ as a plane over the land
  bool visualizerFollow = true;                          // VS.33: it shows what is selected in the arrangement
  bool visualizerFindRegion = false;                     // VS.39: Find draws a loop or a box; else it has a brush
  uint8_t visualizerFindSize = 24;                       // … of this radius, px
  uint8_t visualizerMixerH = 64;                         // VS.34: how high the small mixer's strips are, px (the bar keeps it in its range)
  bool visualizerRuns = false;                           // VS.48 "Follow Playhead": the song runs under the playhead; else that goes through the song
  float visualizerLineDb = 6.0f, visualizerLineWidth = 0.5f;  // VS.4: its EQ Line's strength and width (octaves)
  float visualizerBrushDb = 1.0f;                              // VS.16: what one pass of its EQ Brush gives
  VisualizerResponse visualizerResponse;  // VS.3
  // TH.1 (Preferences → Display → Look → Theme): the chrome theme's preset id (pq/ui/theme.h themePresets; "slate" is
  // the default file). A change reaches the host through ViewContext::setThemeApplier.
  std::string theme = "slate";
  // BR20.E (Look → Palette, Knobs, Cables, Group Frames, Background, Extras): parts chosen apart from the preset (none:
  // the preset as it is). Choosing a preset clears them.
  ui::ThemeParts themeParts;
  bool operator==(const ViewPrefs&) const = default;
};

// ZW.1: the sample window as the arrangement's editor drives it (pq/views/audio_clip/sample_window.h implements it; the
// editor knows the selection, where it is drawn and where it was pressed). UI thread.
class SampleZoom {
public:
  struct Target {
    std::span<const doc::ClipRef> clips;  // the selected audio clips, the one pressed last first (empty: none yet, or gone)
    std::optional<TickRange> highlight;   // a time selection's range (none: whole clips)
    ui::IRect region{};    // the clips' selected part as drawn, inside their surface's viewport (device px); empty: out of view
    ui::IRect clear{};     // everything highlighted there (`region` and the rest of a time selection): never covered
    ui::IRect lanes{};     // their surface's viewport: the window keeps to its width when that is enough
    float pressX = 0.0f;   // where it was pressed (device px; NaN: nowhere, the region's centre)
    std::optional<TickRange> group;  // ZW.5: the clips are all the audio clips of one track in this stretch
    bool stays = false;    // ZW.7: ... the stretch on show already, as its clips lie now: the window and what it shows stay
    uint64_t serial = 0;   // a new one for every press in the lanes: a window closed by its × opens again
    // The button is still down, a drag runs in the arrangement: a window on show goes on with what it shows (the editor sends
    // the new selection at the end, ZW.6), one that is not waits.
    bool pressed = false, hidden = false;
    bool kept = false;     // ZW.6: no audio clip is selected: the clips it showed last, for a window on show; none opens
  };
  virtual ~SampleZoom() = default;
  virtual void show(const Target& t) = 0;  // cheap when nothing changed (it runs after every layout)
  virtual void hide() = 0;                 // the sample window is switched off (Docked)
  virtual void want() = 0;                 // ZW.6: asked for by name: the next show() opens it, with nothing to show too
  // The keyboard goes to the window (a double-click on the clip): now, or once it is placed.
  virtual void focus() = 0;
};

// KB.help2: the piano roll's help window as the session last had it (views/src/piano_roll/roll_help.h): open or not,
// its place over the main window and size (logical px from the window's top-left; w, h 0: not placed yet, the first
// opening places it over the roll) and the section it showed. Session view state: not saved with the project (the help
// is not part of it), not undoable.
struct RollHelpView {
  bool open = false;
  float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
  uint32_t section = 0;
  bool operator==(const RollHelpView&) const = default;
};

class DepthWireIndex;  // pq/views/depth_arcs.h

class ViewContext {
public:
  // A new default project (doc::makeDefaultProject). `transport` must outlive the context.
  explicit ViewContext(TransportPort& transport);
  ~ViewContext();
  ViewContext(const ViewContext&) = delete;
  ViewContext& operator=(const ViewContext&) = delete;

  // --- document ---
  doc::DocumentStore& store() noexcept { return store_; }
  const doc::DocumentStore& store() const noexcept { return store_; }
  const doc::Snapshot& doc() const noexcept { return store_.current(); }
  // VS.5: the same, with what is still being worked out finished first (doc::LateEdits): for what saves, renders or exports it.
  const doc::Snapshot& settledDoc() { return store_.settled(); }
  // BR25: THE way for an edit that comes from the background: what something that went on beside the user comes to when it is
  // done (a render, the probes of dropped files, an analysis). Dispatched while a gesture is open (a drag, a Transform preview)
  // it would belong to that: no undo step of its own, and gone when the gesture is taken back. `edit` runs now when none is open
  // (true), else (false) after the gesture has ended, kept or taken back, in the order the edits came. While one waits nothing
  // runs for it. It judges the document when it runs: what it was for may be gone, the project another one (store().serial()).
  bool applyFromBackground(std::function<void()> edit);
  // Runs those that wait, unless a gesture is open: posted when one ends; also what closing does before it asks anything (and
  // tests without a poster).
  void applyWaitingEdits();
  size_t waitingEdits() const noexcept { return waitingEdits_.size(); }
  // SW.P1: doc::findDevice(*doc(), id), the same answer. A view rebuild asks it thousands of times (a panel element's
  // face, a cable end), each a walk of every device of the project: after a few lookups on one document the context
  // indexes it (one walk; kept until the document changes).
  doc::DeviceLoc findDevice(doc::DeviceId id) const;
  // SS.8b: the blocks of the track that holds `id`, by id (null: there is no such block). One table for all who look many of them up:
  // every panel of a circuit had one of its own of its whole track, and made it anew at every edit. It stays while someone holds it and
  // the document has that very track, so an edit of one track makes one. Points into the track: hold the document beside it.
  struct TrackBlocks {
    const doc::Track* track = nullptr;
    IdMap<const doc::DevicePtr*> byId;
  };
  std::shared_ptr<const TrackBlocks> trackBlocks(doc::DeviceId id) const;
  // AQ.6: a serial that moves when the cables' ENDS do (doc::sameWireEnds: one made, removed, plugged elsewhere, its law
  // switched), not at each step of a depth drag: what a view derives from the ends alone is redone only then. From 1.
  uint64_t wireEnds() const;
  // doc::audioInWireOf on the current document (the cable onto `track`'s Audio In, or null): one walk per wireEnds() for all
  // the mixer's strips. Valid until the document changes.
  const doc::Wire* audioInWire(doc::TrackId track) const;
  // Whether a cable goes into (device, param) — a control or an input, a macro's mapping too (a mixer's or a main port's
  // cable names none): one index per wireEnds() for every panel (each made its own: 5,000 names copied and sorted per
  // panel at each step of a drag).
  bool wireInto(doc::DeviceId device, std::string_view param) const;
  // AQ.6: doc::isInstrumentGroup / doc::findRacks / doc::rackOfChain (null: `d` is no rack's chain) on the current document,
  // worked out once for every view that asks: each answer walks the project, and the Device view asked per frame, sync
  // and paint (16 – 30 ms a step of a depth drag on a track of 2,000 devices). Valid until the document changes.
  bool isInstrumentGroup(doc::DeviceId d) const;
  const std::vector<doc::RackInfo>& racks(doc::TrackId track) const;
  const doc::RackInfo* rackOfChain(doc::DeviceId d) const;
  // doc::GroupMixIndex of the current document (null: there is none), made at the first ask; valid until it changes. Each
  // closed group's face asked doc::offersGroupMix, which reads every cable of the project.
  const doc::GroupMixIndex* groupMixes() const;
  // SS.8b: … the same, to keep (it points into the document: hold that too), and the document's cables by track (doc::wiresByTrack), made
  // at the first ask as well: a circuit's build and the racks of many tracks read them.
  std::shared_ptr<const doc::GroupMixIndex> sharedGroupMixes() const;
  std::shared_ptr<const doc::WiresByTrack> trackWires() const;
  // The control (`device`, `param`) as a rack's macro drives it (null: none does): the mapping's cable, the rack and the macro.
  // One table for all panels, found by device and param. It holds ids only (no pointer into a document) and is made again when
  // a cable is plugged elsewhere (wireEnds) or a rack's blocks change (doc::sameRackBlocks), not at each step of a drag; the
  // range is read from the document (the control's own position, plus the cable's amount). Valid until the document changes.
  struct MacroMapping {
    doc::DeviceId device;
    std::string param;
    doc::WireId wire;
    doc::DeviceId rack, block;  // the rack's id, the macro's value block
    uint32_t macro = 0;         // its slot, from 0
  };
  const MacroMapping* macroMapping(doc::DeviceId device, std::string_view param) const;
  uint64_t macroTables() const noexcept;  // how often it was made (tests)

  // Document change notifications (StoreEvent: Dispatch / Undo / Redo / Gesture* / Reset). The context's own
  // listener runs first, so dirty() and the transport loop are current when views are called.
  class Subscription {
  public:
    Subscription() = default;
    Subscription(Subscription&& o) noexcept : fn_(std::exchange(o.fn_, nullptr)) {}
    Subscription& operator=(Subscription&& o) noexcept {
      if (this != &o) {
        reset();
        fn_ = std::exchange(o.fn_, nullptr);
      }
      return *this;
    }
    ~Subscription() { reset(); }
    void reset() noexcept {
      if (fn_) fn_();
      fn_ = nullptr;
    }

  private:
    friend class ViewContext;
    explicit Subscription(std::function<void()> unsubscribe) : fn_(std::move(unsubscribe)) {}
    std::function<void()> fn_;
  };
  [[nodiscard]] Subscription subscribe(doc::Listener listener);
  // View-state notifications: `fn(bits)` with view_change bits.
  [[nodiscard]] Subscription observe(std::function<void(uint32_t)> fn);
  // AF.2: whose circuits are open and on screen. A view that can show one adds the tracks when asked (they may repeat);
  // the playback link asks a few times a second while a track sleeps (such a track wakes). `fn` must not subscribe.
  [[nodiscard]] Subscription addCircuitsShown(std::function<void(std::vector<doc::TrackId>&)> fn);
  void circuitsShown(std::vector<doc::TrackId>& out) const;
  // CP.13a: a display on screen shows what block `d` does NOW, and would stand still if the block did not run: a control that
  // live modulation moves, the step an arpeggiator plays. The panels say so at their ticks (Face::tellShown).
  void liveShown(doc::DeviceId d);
  // The tracks of the blocks shown so for kGlanceSeconds (what only scrolls past is none) and gone for no longer than
  // kGoneSeconds, appended (they may repeat). The playback link asks as it asks for circuitsShown.
  void liveTracksShown(std::vector<doc::TrackId>& out);
  static constexpr double kGlanceSeconds = 0.25, kGoneSeconds = 0.5;

  // --- project I/O (explicit paths) ---
  // New default project; history cleared; the project becomes untitled. Stops the transport.
  void newProject();
  // Asks about unsaved changes; runs `proceed` when it may go ahead (possibly after an asynchronous save-as).
  void guardUnsaved(std::function<void()> proceed);
  // Loads `dirUtf8` (doc::openProject: history cleared, view state from the file). On failure nothing changes and
  // the error is returned (and shown in the status line). Stops the transport.
  Status openProject(std::string_view dirUtf8);
  // SS.3: ... with what doc::loadProject has read of it already, on another thread; `repairs`: what that left out. This cannot fail.
  void openProject(std::string_view dirUtf8, doc::LoadedProject&& loaded, const std::vector<std::string>& repairs);
  // Saves to projectDir(). Fails for an untitled project (use saveProjectAs).
  Status saveProject();
  // Saves to `dirUtf8` (created if needed); the project is then titled `dirUtf8`. M6 review H1: a target inside the
  // unsaved-recordings root is refused (InvalidArgument).
  Status saveProjectAs(std::string_view dirUtf8);
  // T6.7 / T6.7b / M6 review C1, H1: recordings of untitled projects (the playback link provides them).
  //   Every untitled document records into its OWN folder: `current` for the one there now (when untitled), fresh() for
  //   each new one (newProject). The first save of an untitled project moves EVERY file in its folder into
  //   <project>/samples/recorded (a copy when a move is refused; a file still being recorded stays: it is moved when its
  //   take is committed) and remaps every snapshot of the history that references one (DocumentStore::relocateSamples).
  //   An untitled document discarded — replaced by newProject() / a successful openProject(), or left by a quit
  //   confirmQuit() lets go ahead — has its folder deleted through discard(dir), unless unsavedFolderInUse(dir).
  // M6 review L13: the folder of an earlier run that ended without cleaning up (a crash), with its takes and (AS.2) the
  // autosave of the document it was editing (pq/app/autosave.h; only one that is newer than its origin's project.pqd).
  struct StaleAutosave {
    std::string dir;            // <session>/autosave (UTF-8): project.pqd
    std::string originDir;      // the project's folder; "" untitled
    std::string recordingsDir;  // untitled: the folder its recordings were in (inside `dir`'s session)
    std::string name;           // the display name
    int64_t savedAt = 0;        // unix seconds
  };
  struct StaleRecordings {
    std::string dir;                 // UTF-8
    std::vector<std::string> files;  // its .wav files (UTF-8, absolute)
    uint64_t bytes = 0;
    int64_t started = 0;             // that run's start (unix seconds)
    std::optional<StaleAutosave> autosave;  // AS.2
  };
  struct UnsavedRecordings {
    std::string root;                                  // every untitled folder lies inside it
    std::string current;                               // the folder of the document attached now (if untitled)
    std::function<std::string()> fresh;                // a new untitled document's folder
    std::function<void(const std::string&)> discard;   // deletes a discarded untitled document's folder
    std::function<std::vector<StaleRecordings>()> findStale;  // L13: earlier runs' folders (reads only)
    std::function<bool(const std::string&)> discardStale;     // L13: deletes one of them (the user chose Discard), or
                                                              // AS.2: only its autosave folder (<session>/autosave)
    std::function<bool(const std::string&)> takeWaits;        // this file's take is not in the document yet (an open
                                                              // gesture): who puts it there moves it then
    std::function<Status(const std::string&)> recycleStale;   // app-8: the user's Discard of an earlier run's folder: into
                                                              // the Recycle Bin, or it stays (discardStale deletes)
  };
  void setUnsavedRecordings(UnsavedRecordings u);
  // How a recording is moved: pq::renameFile, which refuses another volume. Tests set one that refuses, to stand for one.
  using TakeRename = std::function<Status(const std::string& from, const std::string& to)>;
  void setTakeRename(TakeRename f) { takeRename_ = std::move(f); }
  Status renameTake(const std::string& from, const std::string& to) const;
  // VP.4: writes the plugin instances' states into `<dir>/plugins/` before a save and gives their keys by device (the
  // saved project names them: doc::withPluginStates). Unset: plugin devices keep the state their description names.
  using PluginStateSaver =
      std::function<Result<std::vector<std::pair<doc::DeviceId, std::string>>>(const std::string& dir)>;
  void setPluginStateSaver(PluginStateSaver s) { pluginStateSaver_ = std::move(s); }
  // AU.2: after a save succeeded, the `<dir>/plugins/` files the saved project (the second argument) does not name are
  // deleted (app::prunePluginStates). Unset: none is.
  using PluginStatePruner = std::function<void(const std::string& dir, const doc::Project& saved)>;
  void setPluginStatePruner(PluginStatePruner p) { pluginStatePruner_ = std::move(p); }
  // VP.4b (Q330): the plugin instances' states as they are now, by device (the autosave writes them beside its
  // project). Unset: none.
  using PluginStateCapture = std::function<std::vector<std::pair<doc::DeviceId, std::vector<uint8_t>>>()>;
  void setPluginStateCapture(PluginStateCapture c) { pluginStateCapture_ = std::move(c); }
  std::vector<std::pair<doc::DeviceId, std::vector<uint8_t>>> capturePluginStates() const {
    return pluginStateCapture_ ? pluginStateCapture_() : std::vector<std::pair<doc::DeviceId, std::vector<uint8_t>>>{};
  }
  // VP.4b: what is wrong with plugin device `d`'s instance ("" nothing; a missing plugin: the Device view's red title).
  // IS.8d: the circuit marks what is wrong, not what may be (Note). A text alone: the plugin is not there.
  struct PluginTrouble {
    enum class Kind : uint8_t { None, Note, Warning, Missing };
    PluginTrouble(std::string t = {}, Kind k = Kind::Missing) : text(std::move(t)), kind(text.empty() ? Kind::None : k) {}
    std::string text;
    Kind kind;
  };
  using PluginProblem = std::function<PluginTrouble(doc::DeviceId)>;
  void setPluginProblem(PluginProblem p) { pluginProblem_ = std::move(p); }
  PluginTrouble pluginProblem(doc::DeviceId d) const { return pluginProblem_ ? pluginProblem_(d) : PluginTrouble{}; }
  // VP.4b: a recovered autosave's folder (its plugins/ holds the states the recovered document names); "" otherwise.
  const std::string& pluginStateFallbackDir() const noexcept { return pluginStateFallback_; }
  // VP.4: the scanned plugins the Device view's + menu offers (the app's background scan; VP.7 adds the browser).
  // Unset / empty: none listed. AQ.21: one list handed on, not copied: with 140 plugins it holds over 100,000 parameters,
  // and each menu that lists them made two copies per plugin.
  using PluginRefs = std::shared_ptr<const std::vector<doc::PluginRef>>;
  struct PluginRefsOf {  // what a provider returns: the list it keeps, or one it makes
    PluginRefs list;
    PluginRefsOf(PluginRefs l) : list(std::move(l)) {}
    PluginRefsOf(std::vector<doc::PluginRef> v) : list(std::make_shared<const std::vector<doc::PluginRef>>(std::move(v))) {}
  };
  using PluginCatalog = std::function<PluginRefsOf()>;
  void setPluginCatalog(PluginCatalog c) {
    pluginCatalog_ = std::move(c);
    pluginCatalogGen_ = nextPluginCatalogGeneration();  // VP.7
  }
  PluginRefs pluginCatalog() const {  // never null
    PluginRefs l = pluginCatalog_ ? pluginCatalog_().list : nullptr;
    return l ? l : std::make_shared<const std::vector<doc::PluginRef>>();
  }
  // VP.7: the catalog changed (a scan finished): the browser's Plugins category rebuilds (kLibrary). UI thread.
  void pluginCatalogChanged() {
    pluginCatalogGen_ = nextPluginCatalogGeneration();
    notify(view_change::kLibrary);
  }
  // PB.2: unique across contexts (0: never set, no plugins), so a cache keyed by it (the node menu's catalog) never
  // takes one context's plugins for another's.
  uint64_t pluginCatalogGeneration() const noexcept { return pluginCatalogGen_; }
  static uint64_t nextPluginCatalogGeneration() noexcept {
    static uint64_t g = 0;  // UI thread only
    return ++g;
  }
  // VP.7: one live instance's state now (a device preset's save; empty: none, or it saves nothing), and a state a new
  // device's instance is created with (a device preset's load: called before the edit that adds the device).
  using PluginStateOf = std::function<std::vector<uint8_t>(doc::DeviceId)>;
  using PluginStateSeed = std::function<void(doc::DeviceId, std::vector<uint8_t>)>;
  void setPluginStateHooks(PluginStateOf of, PluginStateSeed seed) {
    pluginStateOf_ = std::move(of);
    pluginStateSeed_ = std::move(seed);
  }
  std::vector<uint8_t> pluginStateOf(doc::DeviceId d) const { return pluginStateOf_ ? pluginStateOf_(d) : std::vector<uint8_t>{}; }
  void seedPluginState(doc::DeviceId d, std::vector<uint8_t> blob) const {
    if (pluginStateSeed_ && !blob.empty()) pluginStateSeed_(d, std::move(blob));
  }
  // TB.1: the plugins an edit copies (Edit::copies) start as their originals are now — a paste's as they were at the copy —,
  // not as last saved. Call it before the edit is dispatched.
  void seedPluginCopies(const doc::ops::Edit& e) const;  // a duplicate
  using PluginStates = std::vector<std::pair<doc::DeviceId, std::vector<uint8_t>>>;
  void seedPastedPlugins(const doc::ops::Edit& e, const PluginStates& states) const;  // a paste: `states` as they were at the copy
  // VP.6: the plugin devices' editors (pq/views/plugin_editors.h; the app's editor host). Null: none.
  void setPluginEditors(PluginEditors* e) noexcept { pluginEditors_ = e; }
  PluginEditors* pluginEditors() const noexcept { return pluginEditors_; }
  // M6 review L13: earlier runs' recordings, offered at start (views::offerRecordingRecovery). Nothing is deleted
  // unless the user chooses Discard. recoverStaleRecordings moves the takes into a new untitled document's own folder
  // (so its first save moves them into the project, as any recording) and places them one after another on a new
  // audio track; the emptied folder goes. False (status line says why) when nothing could be recovered.
  // AS.2 (D6): recoverAutosave replaces the document by `s.autosave`'s (call it through guardUnsaved): history empty,
  // dirty. Untitled: a new untitled document whose own folder receives every take of the session (moved; the
  // autosave's references follow them, a take it does not reference is placed on a "Recovered" track as above). Saved
  // project: titled `originDir` (relative samples resolve there; the session's takes stay for a later offer). AU.app
  // H1: the session's autosave stays on disk (the only copy of the recovered document) until this session holds the
  // document itself (heldRecovery below); then the autosave folder goes, and the session folder when nothing else is
  // left (a `cache` folder does not count, M5). False (status line says why) when the autosave cannot be read: nothing
  // changes then.
  std::vector<StaleRecordings> staleRecordings() const;  // (never the held session)
  bool recoverStaleRecordings(const StaleRecordings& s);
  bool recoverAutosave(const StaleRecordings& s);
  bool discardStaleRecordings(const StaleRecordings& s);
  // AU.app H1: nonzero while a recovered session's autosave is kept (above). releaseRecovery(n) drops it when `n` is
  // still the held one: the Autosaver calls it once a write it submitted while `n` was held succeeded; a successful
  // save, New and Open release it too.
  uint64_t heldRecovery() const noexcept { return held_ ? heldSerial_ : 0; }
  void releaseRecovery(uint64_t serial);
  const std::string& unsavedRecordingDir() const noexcept { return unsavedRecordingDir_; }
  // The last line of defence before a discard deletes `dir` (M6 review C1 / H1): true when the project directory lies
  // inside it, when any project this context saved referenced a file inside it, or (`includeStore`: the store no
  // longer holds the discarded document) when the store's current snapshot, its undo / redo history or the last saved
  // snapshot references one.
  bool unsavedFolderInUse(std::string_view dirUtf8, bool includeStore) const;
  // TB.7: ... or it holds that session until it is saved (heldRecovery). With several projects open the app asks the others:
  // what one of them needs is neither offered nor deleted by this one (unset: there are no others).
  bool usesSession(std::string_view dirUtf8) const;
  void setUsedElsewhere(std::function<bool(const std::string& dir)> f) { usedElsewhere_ = std::move(f); }
  // Whether this project or another open one (its document, undo history or saved state) names a file in `dir`.
  bool usedByOpenProjects(const std::string& dir) const { return usesSession(dir) || (usedElsewhere_ && usedElsewhere_(dir)); }
  const std::string& projectDir() const noexcept { return projectDir_; }
  std::string projectName() const { return projectNameOf(projectDir_); }
  // The document differs from the last saved/loaded one (pointer comparison: undoing back to it is clean again), or
  // view state that the project file keeps (folds, track and lane heights, lane visibility) changed since, or a plugin's
  // own state did (AU.2), or an edit is still being worked out (VS.5).
  bool dirty() const noexcept { return store_.current() != saved_ || store_.waiting() || viewStateDirty_ || pluginStateDirty_; }
  // AS.1: the snapshot last saved or loaded (the autosave compares the current one with it: equal = nothing to keep).
  const doc::Snapshot& savedSnapshot() const noexcept { return saved_; }
  // Views call this after changing the store's ViewState (it is saved with the project but not undoable, so the
  // snapshot comparison cannot see it: T3.x-fix-edit, M3 review L19).
  void viewStateChanged();
  // AU.2: a plugin said its own state changed (VST3 setDirty, CLAP mark_dirty; ProjectLink::pumpPlugins). Its state is
  // saved with the project but is not in the snapshot: dirty() until the next save / load, and the autosave writes
  // again (pluginStateRev counts the changes).
  void pluginStateChanged();
  bool pluginStateDirty() const noexcept { return pluginStateDirty_; }
  uint64_t pluginStateRev() const noexcept { return pluginStateRev_; }

  // --- dialogs (the action layer) ---
  void setFileDialogs(FileDialogs* d) noexcept { dialogs_ = d; }
  FileDialogs* fileDialogs() const noexcept { return dialogs_; }
  // T3.18: the app's audio device manager, for the preferences window (Ctrl+,); null in tests and scenes without one.
  // VP.7: Preferences → Plugins (the app's plugin scan: folders, Rescan, failed files, the window-editor flags). Null:
  // no Plugins tab.
  void setPluginScanPort(PluginScanPort* p) noexcept { pluginScan_ = p; }
  PluginScanPort* pluginScanPort() const noexcept { return pluginScan_; }
  // PX.1: attaching one notifies view_change::kSignal, so the control-bar CPU meter takes its first reading (and polls
  // if the engine is awake) without waiting for the first play or note.
  void setAudioPrefs(AudioPrefsPort* p) {
    audioPrefs_ = p;
    if (p != nullptr) notify(view_change::kSignal);
  }
  AudioPrefsPort* audioPrefs() const noexcept { return audioPrefs_; }
  // SW.U4: the app calls it when the audio device's state may have changed (AudioPrefsPort::status): going to NoDevice
  // (none could be opened, or the device was lost) puts it on the status line with what to do next and an "Audio
  // Settings" button (Preferences); a device running again says so. Nothing while the state stays the same.
  void noteAudioStatus();
  // EX.2: the app's export job, for the Export Audio window (Ctrl+Shift+R); null in tests and scenes without one.
  void setExportPort(ExportPort* p) noexcept { exportPort_ = p; }
  ExportPort* exportPort() const noexcept { return exportPort_; }
  // FZ.4: the app's render edits (Flatten, Bounce to New Track, Consolidate on audio; pq/views/render_edit_port.h);
  // null in tests and scenes without one. startRenderEdit: the port's start(), or (no port) false with a status line.
  void setRenderEditPort(RenderEditPort* p) noexcept { renderEdits_ = p; }
  RenderEditPort* renderEditPort() const noexcept { return renderEdits_; }
  bool startRenderEdit(const RenderEditJob& job);
  // T4.1: the device library (pq/document/devices.h: the catalog the device view's menu and generic panels are built
  // from). The app sets the playback link's; null in bare tests and scenes without one (the device view then shows
  // chains without param controls and offers nothing to add). Must outlive its use. Notifies kDevices.
  void setDeviceLibrary(const doc::DeviceLibrary* lib);
  const doc::DeviceLibrary* deviceLibrary() const noexcept { return devices_; }
  // GU.2: the blocks Ctrl+C copied in a circuit (doc::BlockSet: blocks with the wires among them, the ids they had;
  // Ctrl+V pastes a fresh copy). One per session, shared by every project patch view (the main one, group panels).
  // AQ.7: one clipboard for the circuit and the Device view: the blocks, and which of them stand in series
  // (deviceClipboard: what the Device view pastes on a path).
  // TB.1: taken with it: the document it came from, and what its plugins were set to (their live states).
  // TB.9: ... and the samples it plays. One for all open projects (pq/views/clipboards.h): setClipboards, before the
  // first copy; without it a context has its own.
  void setBlockClipboard(doc::DeviceSet blocks);
  const doc::BlockSet& blockClipboard() const noexcept { return clipboards_->blocks.set.blocks; }
  const doc::DeviceSet& deviceClipboard() const noexcept { return clipboards_->blocks.set; }
  bool blockClipboardHere() const noexcept { return clipboards_->blocks.document == store_.serial(); }  // copied in the open document
  // TB.9: `make`'s edit pasting the clipboard's blocks into the open document. Copied in another project, they come with
  // the samples they play (found in this project's table or added to it, in the same undo step; a recording of an unsaved
  // project goes into this one's recordings), a Send X / Return X naming no return. `note`: what the status line adds
  // about that ("": nothing). The plugins' states are seeded: dispatch the edit next.
  using PasteBlocksFn = std::function<doc::ops::EditResult(const doc::Project&, const doc::DeviceSet&)>;
  doc::ops::EditResult pasteBlockClipboard(const PasteBlocksFn& make, std::string* note = nullptr);
  // TB.10: clips copied in this document: with the samples they play and the tuning each is heard in. A paste of clips copied
  // elsewhere asks sampleEntries for `samples` and doc::adoptTuning for the tunings.
  void setClipClipboard(ClipClipboard clips);
  void setTrackClipboard(doc::ops::TrackSet tracks);  // BR25.B
  // The states the plugins of `tracks` had at the copy, for the ones `e` (a paste of them) makes: call it before the dispatch.
  void seedPastedTracks(const doc::ops::Edit& e) const { seedPastedPlugins(e, clipboards_->tracks.plugins); }
  // They were pasted (TrackSet::pasted: what a cut took from other tracks comes back once).
  void tracksPasted(const doc::ops::TrackCopies& made) {
    auto& p = clipboards_->tracks.set.pasted;
    p.insert(p.end(), made.tracks.begin(), made.tracks.end());
  }
  // The open document's entries for samples copied in `document` (a DocumentStore::serial): `added` has to go into its table
  // first. Copied here, only what the table has lost since (undone) is added, under its own id, and `ids` stays empty. A take
  // is put into this project's recordings (its new path in `placed`): dropPlaced when the paste does not happen after all.
  Result<doc::AdoptedSamples> sampleEntries(std::span<const doc::CarriedSample> samples, uint64_t document, std::vector<std::string>& placed);
  static void dropPlaced(const std::vector<std::string>& placed);
  void setClipboards(std::shared_ptr<Clipboards> c) { clipboards_ = std::move(c); }
  Clipboards& clipboards() noexcept { return *clipboards_; }
  // KB.help2: the piano roll's help window, per session (RollHelpView).
  RollHelpView& rollHelpView() noexcept { return rollHelp_; }
  const RollHelpView& rollHelpView() const noexcept { return rollHelp_; }
  RollHelpView& hotkeySheetView() noexcept { return hotkeySheet_; }  // HK.1: the hotkey sheet's, the same way
  // TF.1: the transform menu's settings and last transform, per session (pq/views/transform_menu.h transformMemory).
  std::shared_ptr<TransformMemory>& transformMemorySlot() noexcept { return transformMemory_; }
  // T4.7: where the modulated knobs' live rings read their sweeps (the playback link; null: no rings move). Must
  // outlive its use. Notifies kModulation.
  void setModulationSource(ModulationSource* source);
  ModulationSource* modulationSource() const noexcept { return modulation_; }
  // bug-mod-ghost: the modulated params' values now, read from the source at most once per UI frame for every host's
  // ghosts (pq/views/live_modulation.h).
  LiveModulation& liveModulation();
  // TX.spectrum: the project's analysis feeds (devices::AnalysisHub: one per device with an analysis tap). The app gives
  // the source of the taps (the playback link's, at its sample rate); without one there are no feeds (the displays show
  // their grid). analysisFeed: the device's feed, or null.
  void setAnalysisSource(std::function<std::shared_ptr<TapRing>(doc::DeviceId)> tapOf, double sampleRate);
  devices::SpectrumFeed* analysisFeed(doc::DeviceId device);
  devices::AnalysisHub* analysisHub() noexcept { return analysis_.get(); }
  // GU.7 (pq/document/panel.h "Displays tapped by the lowering"): the analysis feed of a display's signal tap, requested
  // under name path `path` (doc::tapPath) of `device`; the app gives the source (the link's metaSignalTap). Null: no
  // source, or the lowering has not made that tap (yet).
  void setSignalTapSource(std::function<std::shared_ptr<TapRing>(doc::DeviceId, std::string_view)> tapOf);
  devices::SpectrumFeed* analysisFeed(doc::DeviceId device, std::string_view path);
  // GU.7: the voice readers of meta instances and of the lowering's voice taps, by (device, name path) — the app's
  // FaceVoiceHub — for group panels' rich elements (the Wavetable's and the Envelope's dots, the phase orbit's). Null:
  // none (tests, scenes without an engine).
  using FaceVoices = std::function<VoiceTapReader*(doc::DeviceId, std::string_view)>;
  void setFaceVoices(FaceVoices f) { faceVoices_ = std::move(f); }
  // AP.6: what a note device's stage plays now (pq/core/note_stage_status.h: the lanes' current steps, the pattern), the
  // app's source (the playback link's statuses); null: none (no source, the device plays in no published chain yet).
  using NoteStatusSource = std::function<std::shared_ptr<const NoteStageStatus>(doc::DeviceId)>;
  void setNoteStatusSource(NoteStatusSource f) { noteStatusOf_ = std::move(f); }
  // CV.2: what a Convolution Reverb's face shows of its IR (pq/dsp/conv_irs.h ConvIrSummary: the source's envelope,
  // the prepared IR's RT60), by its Convolver engine block — the app's source (the playback link's, made where it
  // prepares the IR); null: none (no source, or not prepared yet).
  using ConvolverIrSource = std::function<std::shared_ptr<const dsp::ConvIrSummary>(doc::DeviceId)>;
  void setConvolverIrSource(ConvolverIrSource f) { convIrOf_ = std::move(f); }
  bool hasConvolverIrSource() const noexcept { return static_cast<bool>(convIrOf_); }
  std::shared_ptr<const dsp::ConvIrSummary> convolverIr(doc::DeviceId engine) const {
    return convIrOf_ ? convIrOf_(engine) : nullptr;
  }
  std::shared_ptr<const NoteStageStatus> noteStageStatus(doc::DeviceId device) const {
    return noteStatusOf_ ? noteStatusOf_(device) : nullptr;
  }
  // AP.7 (pq/views/note_preview.h): the roll preview of note devices — the worker that computes it (the app installs
  // its source: NotePreviews::setSource) and the ONE switch the roll's toolbar and the arpeggiator's panel show (on by
  // default: a roll shows the preview whenever its clip's track has an active note device). View state: not saved,
  // not undoable.
  NotePreviews& notePreviews() noexcept { return *notePreviews_; }
  bool notePreview() const noexcept { return notePreviewOn_; }
  void setNotePreview(bool on) {
    if (on == notePreviewOn_) return;
    notePreviewOn_ = on;
    notify(view_change::kNotePreview);
  }
  void notePreviewsChanged() { notify(view_change::kNotePreview); }
  // FD.10 (docs/plans/FD.md "FD.10"; pq/document/lanes.h "Lane tabs"): the SELECTED LANE TAB — a module on a lane cable
  // and one of its lanes, chosen by a click on that lane's dot; none: All. While one is selected, every control of that
  // module (its closed face, its panel window, the Device view's panel, the value blocks inside it, the response
  // displays) shows and edits that lane. One for the whole view (a click on another module's dot moves it). View state:
  // not saved, not undoable; notifies kLaneTab. `serial` moves on every change (the panel targets compare it).
  struct LaneTab {
    doc::DeviceId module;
    uint32_t lane = 0;
    friend bool operator==(const LaneTab&, const LaneTab&) = default;
  };
  std::optional<LaneTab> laneTab() const noexcept { return laneTab_; }
  void setLaneTab(std::optional<LaneTab> t) {
    if (t == laneTab_) return;
    laneTab_ = t;
    ++laneTabSerial_;
    notify(view_change::kLaneTab);
  }
  uint64_t laneTabSerial() const noexcept { return laneTabSerial_; }
  // FD.12 (docs/plans/FD.md "FD.12"; pq/document/lanes.h "Lane tabs"): the SPREAD TOOL — a module on a lane cable whose
  // Spread column is in use. While `on`, a drag on a knob of that module (its closed face, its panel window, the Device
  // view's panel) sets that control's spread range instead of its value (PanelTarget::spreadTool). `last`: the control
  // (value block) last spread with it — what the column's shape buttons, re-roll and Clear act on; `shape` / `seed`:
  // what a new spread gets. One for the whole view (the column of another module moves it); goes with its module. View
  // state: not saved, not undoable; notifies kLaneTab and moves laneTabSerial (the panel targets compare it).
  struct LaneSpreadTool {
    doc::DeviceId module;
    bool on = false;
    doc::DeviceId last;
    doc::SpreadShape shape = doc::SpreadShape::Even;
    uint32_t seed = 1;  // (doc::kLaneSpreadSeed)
    std::string lastField;  // SL.5: `last` is a native engine and this its data knob ("": a value block's control)
    friend bool operator==(const LaneSpreadTool&, const LaneSpreadTool&) = default;
  };
  std::optional<LaneSpreadTool> laneSpreadTool() const noexcept { return spreadTool_; }
  void setLaneSpreadTool(std::optional<LaneSpreadTool> t) {
    if (t == spreadTool_) return;
    spreadTool_ = t;
    ++laneTabSerial_;
    notify(view_change::kLaneTab);
  }
  bool spreadToolOn(doc::DeviceId module) const noexcept { return spreadTool_ && spreadTool_->on && spreadTool_->module == module; }
  // FD.12: the module whose lanes block `block`'s control has and their count N (doc::laneTabsOwner over the document's
  // lane-width estimate, made once per document snapshot and only when asked); N 0: none.
  struct LaneOwner {
    doc::DeviceId module;
    uint16_t lanes = 0;
    uint32_t off = 0;  // the module's lanes that are off (doc::laneMaskOn: bits below N)
  };
  LaneOwner laneOwner(doc::DeviceId block) const;
  // SL.2: the shape of the lane cable module `module` is on (doc::LaneWidths::onShape, the same estimate: its lane count
  // N and whether the lanes are stereo — lane k's channels are shape.of(k)); {0, false}: not on a lane cable.
  doc::LaneShape laneShapeOn(doc::DeviceId module) const;
  // SW.P1: doc::laneWidths of the current document, the same estimate made once per document (a project patch re-layout
  // reads it at every S-drag step).
  const doc::LaneWidths& laneWidths() const;
  // SS.8b: doc::voiceContexts of the current document when its cable plan has them (null: it is of another one, or there is none): for a
  // circuit that was just lowered.
  const doc::VoiceContexts* plannedVoiceContexts() const noexcept;
  // VS.27: the cable plan of doc() with deviceLibrary() (doc::CablePlan), made when someone asks and shared by all who do: the
  // cable layer and the playback link, whichever hears of an edit first. Null without a library.
  std::shared_ptr<const doc::CablePlan> cablePlan();
  // … and what was made on another thread, with this device library, of the document that is dispatched next: its cable plan, and the
  // circuits' lowering of it (null: not made). They are there when the views hear of it. Gives back the cable plan it had until now (null:
  // none was given, or there was none): whoever has another thread at hand lets go of it there, once the document is dispatched.
  std::shared_ptr<const doc::CablePlan> setNext(const doc::Snapshot& next, const doc::DeviceLibrary* devices, std::shared_ptr<const doc::CablePlan> plan, std::shared_ptr<const doc::LoweredProject> lowered);
  // VS.27: an edit that takes long may be made on another thread and dispatched in a later frame (a stroke of the EQ brush): the app,
  // whose link compiles on one too (ProjectLink::attach). False: tests, scenes; everything is made where it is asked for.
  // (What comes of it is a late edit, doc::LateEdits, not one of applyFromBackground: the user has done it already.)
  void setBackgroundEdits(bool on) noexcept { backgroundEdits_ = on; }
  bool backgroundEdits() const noexcept { return backgroundEdits_; }
  // VS.27: the circuits' lowering of doc() with deviceLibrary() (no slots, tables or cuts of a player's), made when the first of them asks
  // and shared by all that are shown. Every track that is as it was in the lowering before keeps its patch (PF.6); `before`: one to
  // go on from when there is none here yet.
  Result<std::shared_ptr<const doc::LoweredProject>> viewLowering(const doc::LoweredProject* before = nullptr);
  // … one that is there already: the playback link's of this document (currentLowering).
  void setViewLowering(std::shared_ptr<const doc::LoweredProject> lowered);
  // The last one, while a circuit is shown: it was made since the structure changed last (null: none is). What somebody who makes the
  // next document on another thread goes on from, to hand over that one's lowering with it.
  std::shared_ptr<const doc::LoweredProject> viewLoweringShown() const noexcept { return viewLoweringAt_ == structural_ ? viewLowering_ : nullptr; }
  // VS.27: the EQs of a track (doc::trackEqs), read once per document however many ask: the Visualizer does several times at every move of
  // the brush, and its window, its service and the picture's sources (source_eq.h) at every edit, the service of the document before it
  // too. So those of doc() and of the document it was asked about before are kept; of any other project they are read. Never null.
  std::shared_ptr<const doc::TrackEqs> trackEqs(const doc::Project& p, doc::TrackId track) const;
  // … of doc(): all of them, good until the document changes; the one `t` names (doc::paintEq), null: none; and doc::TrackEqs::home.
  const std::vector<doc::PaintEq>& paintEqs(doc::TrackId track) const;
  const doc::PaintEq* paintEq(const doc::PaintTarget& t) const;
  std::optional<doc::PaintHome> paintHome(const doc::PaintTarget& t) const;
  VoiceTapReader* faceVoices(doc::DeviceId device, std::string_view path) const { return faceVoices_ ? faceVoices_(device, path) : nullptr; }
  // EQ.4: the sample rate the analysis source runs at (48 kHz until one is set): the response displays evaluate at it.
  double sampleRate() const noexcept { return sampleRate_; }
  // EQ.4: changes with every structural change of the document (a kChangeStructural edit, its undo / redo, a reset)
  // and a new device library: what a lowering of the project depends on (a knob turn does not change it).
  uint64_t structuralRevision() const noexcept { return structural_; }
  // EQ.4: the analytic responses of groups the displays draw (pq/views/panel/group_responses.h): one lowering per
  // structural revision, shared by every panel.
  GroupResponses& groupResponses();
  // EQ.4b: the app's own lowering for the response displays (no second lowering on the UI thread). The app (the
  // playback link, ProjectLink::attach) says it provides them (setLoweringProvided), then hands over each compile's
  // lowering with the docSerial() of the snapshot it lowered (setLowering, UI thread; notifies kResponses).
  // currentLowering(): the last one handed over while no structural change came after its snapshot, else null (the
  // displays keep the curves they have until the compile of the new structure arrives). docSerial(): counts the
  // document's changes (store events); a structural change, a reset or a new device library start a revision there.
  void setLoweringProvided(bool on) noexcept { loweringProvided_ = on; }
  bool loweringProvided() const noexcept { return loweringProvided_; }
  uint64_t docSerial() const noexcept { return docSerial_; }
  void setLowering(uint64_t serial, doc::Snapshot from, std::shared_ptr<const doc::LoweredProject> lowered);
  std::shared_ptr<const doc::LoweredProject> currentLowering(doc::Snapshot* from = nullptr) const;
  void responsesArrived() { notify(view_change::kResponses); }  // VS.53: those of a frozen track (GroupResponses::setTrackLowering)
  // WI.2 (ARCHITECTURE "Cut wires"): the wires the playback link cut from its last compile — their signal failed type
  // inference — with the compiler's message (UI thread; notifies kWireErrors). The cable views draw them Refused / Type
  // (doc::WireRefusal::Type: the error colour, the message as tooltip / readout). wireError: null when `w` is not cut.
  void setWireErrors(std::vector<std::pair<doc::WireId, std::string>> errors);
  const std::string* wireError(doc::WireId w) const noexcept;
  bool anyWireErrors() const noexcept { return !wireErrors_.empty(); }
  // ---- FZ.3: frozen tracks (docs/plans/RB.md D2, D4; model.h "Frozen tracks") ----
  // The playback link's render statuses (FreezeSource; notifies kFreeze). pollFreeze (UI thread): compares the source's
  // generation and, when it moved (or the document's frozen tracks changed), reads the frozen tracks' statuses; true
  // (and kFreeze) when one changed. One atomic read when nothing did. freezeStatus: the cached status (None for a track
  // that is not frozen). freezeBusy: a frozen track whose render is not final (Rendering, or not reported yet): the
  // arrangement polls at 10 Hz while it is (progress moves the generation). freezeSerial bumps with every change.
  void setFreezeSource(FreezeSource source);
  bool hasFreezeSource() const noexcept { return static_cast<bool>(freezeSource_.status); }
  bool pollFreeze();
  const FreezeView& freezeStatus(doc::TrackId track) const noexcept;
  bool freezeBusy() const noexcept { return freezeBusy_; }
  uint64_t freezeSerial() const noexcept { return freezeSerial_; }
  // AF.5: the tracks that play a render of themselves by themselves; its listeners also hear of every change of a freezeStatus.
  const std::shared_ptr<TrackRenders>& renders() const noexcept { return renders_; }
  // The source's slot of a frozen track (graph::kNone: live, or no source). Null when nothing is frozen or no source.
  std::function<uint32_t(doc::TrackId)> frozenSlotOf() const;
  // Freeze / Unfreeze `tracks` (groups: their MIDI / audio members; doc::SetTrackFrozen) as one undo step ("Freeze
  // Track" / "Unfreeze Track"); freezing also disarms them (recording into a frozen track is refused at commit). False
  // (status line) when nothing changed or the command was refused.
  bool setTracksFrozen(std::span<const doc::TrackId> tracks, bool frozen);
  // A view did not offer an edit of `track`'s frozen content: the status line says doc::kFrozenRefusal with an
  // "Unfreeze" action (one undo step). setStatus with a message containing kFrozenRefusal (a command apply refused)
  // offers the same action for the frozen track it can name: the selected one, or the only frozen track.
  void refuseFrozen(doc::TrackId track);
  // The app, after a compile made new taps: displays waiting for their device's feed look again (notifies kAnalysis).
  void analysisTapsChanged() { notify(view_change::kAnalysis); }
  // TU.2b: the app, after TransportPort::liveMidiNotes() changed (notifies kLiveNotes).
  void liveMidiNotesChanged() { notify(view_change::kLiveNotes); }
  // KB.3: the playback link saw engine activity after its signal sources went quiet (ProjectLink::setSignalNotify,
  // posted to the UI thread by the shell).
  void signalWaking() { notify(view_change::kSignal); }
  // T5.x-one-circuit (SPEC §15 2026-10-31: the whole project is one circuit): every "Open in Circuit View" (a device's
  // menu and title double-click, view.trackCircuit, the device editor's Track button) opens the project patch view
  // with `track`'s band opened, framed on `device` when one is given (a device inside a rack: its box in the rack's
  // frame). installProjectPatch sets the opener; `track` invalid: the device's track. False (and a status line) when
  // no opener is installed or there is nothing to open.
  using CircuitOpener = std::function<bool(doc::TrackId track, doc::DeviceId device)>;
  void setCircuitOpener(CircuitOpener f) { circuitOpener_ = std::move(f); }
  bool openProjectCircuit(doc::TrackId track, doc::DeviceId device = {});
  // BR25.E: shows a block that was added but stands beside its track's path (library_load.h showBeside): the Device view opens
  // its free rack, the block selected in it. installDeviceChain sets it; false: nobody shows it (the Device view is not on screen).
  using FreeBlockShower = std::function<bool(doc::DeviceId device)>;
  void setFreeBlockShower(FreeBlockShower f) { freeBlockShower_ = std::move(f); }
  bool showFreeBlock(doc::DeviceId device) const { return freeBlockShower_ && freeBlockShower_(device); }
  // PR.1: the floating clip editor (ViewPrefs::floatingClipEditor; pq/views/piano_roll/clip_window.h). installClipView
  // sets the opener: it shows `clip` (a note clip) in the floating window — the unpinned one retargets, else a new one
  // opens — and with `focus` gives its notes the keys. setDetailClip calls it (focus false) for every note clip set in
  // Floating mode, also the one already shown (ZW.6: not while clipWindowOpen is off). openFloatingClip: false (nothing
  // done) in Docked mode, for an audio clip or without an opener: the caller shows the clip in the detail view.
  using ClipEditorOpener = std::function<bool(const doc::ClipRef& clip, bool focus)>;
  void setClipEditorOpener(ClipEditorOpener f) { clipEditorOpener_ = std::move(f); }
  bool openFloatingClip(const doc::ClipRef& clip, bool focus);
  // ZW.6: the clip editors' window (the piano roll's or the sample window, whichever is up) as one thing to open and close:
  // floats: one of the two is chosen in the preferences; shown: one is up (a pinned piano roll does not count). setOpen:
  // ViewPrefs::clipWindowOpen. toggle (view.toggleClipWindow): closes the one that is up, else opens the one of the clip
  // selected last (nothing selected yet: the sample window, empty).
  bool clipWindowFloats() const noexcept { return viewPrefs_.floatingClipEditor || sampleZooms(); }
  bool clipWindowShown() const;
  void setClipWindowOpen(bool on);
  void toggleClipWindow();
  // The arrangement gives the sample window its target again (installed by it).
  void setSampleSync(std::function<void()> f) { sampleSync_ = std::move(f); }
  // Whether `clip` is shown by a floating editor rather than the detail view: a note clip in Floating mode, an audio
  // clip with the sample window on (ZW.1; not while the panel is docked for want of room: setSampleDocked).
  bool clipFloats(const doc::ClipRef& clip) const;
  // ZW.4: a place or a range of song time picked inside a clip's own editor (the sample display): the arrangement selects
  // it as a click or a drag on the clip's body there does (the insert marker, where Play starts; `range` empty: a click).
  // ZW.5: no `range`: the clip is selected, the marker stays. `group`: the editor goes on showing every clip of the
  // track in that stretch, whichever is selected (`clip` without a clip id: all of them are).
  // The arrangement installs the picker; false: none.
  using ClipTimePicker = std::function<void(const doc::ClipRef& clip, std::optional<TickRange> range, std::optional<TickRange> group)>;
  void setClipTimePicker(ClipTimePicker f) { clipTimePicker_ = std::move(f); }
  bool pickClipTime(const doc::ClipRef& clip, std::optional<TickRange> range, std::optional<TickRange> group = std::nullopt) {
    if (!clipTimePicker_) return false;
    clipTimePicker_(clip, range, group);
    return true;
  }
  // ZW.4: the piano roll's window and the sample window are one place on the screen: the one that opens takes the other's
  // (its rect and what its lens was joined to, device px), which closes. Each registers how it gives its place up and
  // whether it is up.
  enum class EditorSlot : uint8_t { Notes, Audio };
  struct EditorPlace {
    ui::IRect window{}, from{};
  };
  using EditorYield = std::function<std::optional<EditorPlace>()>;
  void setEditorYield(EditorSlot s, EditorYield f, std::function<bool()> shown = {}) {
    editorYield_[static_cast<size_t>(s)] = std::move(f);
    editorShown_[static_cast<size_t>(s)] = std::move(shown);
  }
  std::optional<EditorPlace> takeEditorPlace(EditorSlot from) {
    const EditorYield& f = editorYield_[static_cast<size_t>(from)];
    return f ? f() : std::nullopt;
  }
  // ZW.1: the sample window (null: none installed). sampleZooms: it is installed and chosen in the preferences.
  void setSampleZoom(SampleZoom* z) noexcept { sampleZoom_ = z; }
  SampleZoom* sampleZoom() const noexcept { return sampleZoom_; }
  bool sampleZooms() const noexcept { return viewPrefs_.sampleWindow && sampleZoom_ != nullptr; }
  // The selection fills the track area: its panel is in the detail view for as long as it is selected.
  void setSampleDocked(bool on);
  bool sampleDocked() const noexcept { return sampleDocked_; }
  // The clip the active floating window edits (the live input's clip in Floating mode: liveEditedClip); set by it.
  void setFloatingClip(const doc::ClipRef& clip) noexcept { floatingClip_ = clip; }
  // PR.1: every clip view registers itself (the docked one first); the pianoroll actions act on the ACTIVE one — the
  // one last pressed in (a floating window's, the docked one) — so keys and the clip box's buttons reach the editor
  // the user works in. Null: none.
  void addClipView(ClipView* v);
  void removeClipView(ClipView* v);
  ClipView* activeClipView() const noexcept { return activeClipView_; }
  void setActiveClipView(ClipView* v) noexcept;
  std::span<ClipView* const> clipViews() const noexcept { return clipViews_; }
  // T4.15: view preferences the app keeps in its user settings (the "views" section, pq/app/user_settings.h). A change
  // calls the listener (the app saves them); tests and scenes have none.
  const ViewPrefs& viewPrefs() const noexcept { return viewPrefs_; }
  void setViewPrefs(const ViewPrefs& p);  // T8.1: a new macroPreset is loaded (an error: the status line, the old keys stay)
  void setViewPrefsListener(std::function<void(const ViewPrefs&)> fn) { viewPrefsListener_ = std::move(fn); }
  // TH.1: the host that owns the scene textures switches the chrome theme (loads the preset, swaps PaintResources::theme,
  // invalidates the tree). setViewPrefs calls it when ViewPrefs::theme or themeParts change (BR20.E: the preset with the
  // parts over it, ui::loadThemeChoice); setThemeApplier itself does not.
  using ThemeApplier = std::function<void(std::string_view presetId, const ui::ThemeParts& parts)>;
  void setThemeApplier(ThemeApplier fn) { themeApplier_ = std::move(fn); }
  // What file.new / file.open / file.save / file.saveAs do: ask about unsaved changes, pick a path, then call the
  // explicit-path functions above. `then` runs after a successful operation (e.g. quit after "save and quit"); SS.4: `not_`
  // when it did not happen (Save As given up, an error: the status line says which).
  void requestNew();
  void requestOpen();  // AL.1: an .als picked here is imported as a new project (importAbletonSetFile)
  // AL.1: File → Import Ableton Set…: asks about unsaved changes, then a new project holding the picked set.
  void requestImportAls();
  // AL.1: the set at `pathUtf8` imported (pq/views/als_import.h): as a new project, or its tracks after `after`. The
  // status line says what came in and offers the report (FileDialogs::showReport); lastImportReport() keeps it. false:
  // not a readable set (the status line says why; nothing changed).
  bool importAbletonSetFile(const std::string& pathUtf8, bool asNewProject, doc::TrackId after = {});
  const std::vector<std::string>& lastImportReport() const noexcept { return lastImportReport_; }
  void requestSave(std::function<void()> then = {}, std::function<void()> not_ = {});
  void requestSaveAs(std::function<void()> then = {}, std::function<void()> not_ = {});
  // Before quitting: true = go ahead (saved, discarded or nothing to save). With unsaved changes in an untitled
  // project and "Save", the save-as dialog runs and `quitAfterSave` is called once it succeeds; returns false.
  bool confirmQuit(std::function<void()> quitAfterSave);
  // TB.5: confirmQuit in two steps, for a window with several projects: nothing of any of them is thrown away before the
  // last one was answered. askToLeave asks about unsaved changes and saves when told to (Stay: cancelled, not saved, or
  // the save-as dialog is open — `again` runs once that saved; Unsaved: "Don't Save"); leave() then deletes an untitled
  // project's recordings.
  enum class Leave : uint8_t { Stay, Saved, Unsaved };
  Leave askToLeave(std::function<void()> again);
  // app-8: leaving asks: there are unsaved changes, or an untitled project's folder holds takes or bounces (all may be undone,
  // or a take did not get into the document), which leaving takes away.
  bool asksToLeave() const { return dirty() || unsavedRecordings() > 0; }
  size_t unsavedRecordings() const;  // how many; reads the folder. 0 for a project with a folder of its own, and
                                     // when another tab plays from this one's (then it stays)
  void leave();
  // TB.5: an untitled project nobody has touched (New / Open take its place instead of making another tab).
  bool untouched() const { return projectDir_.empty() && !asksToLeave() && !store_.history().canUndo() && !store_.history().canRedo(); }
  // TB.5: the window's project tabs (null: the one project; tests, scenes). With them New, Open and Import make a tab
  // (and ask about nothing), and Save As refuses a folder another tab has open.
  void setProjectTabs(ProjectTabs* tabs) noexcept { tabs_ = tabs; }
  ProjectTabs* projectTabs() const noexcept { return tabs_; }
  // SS.1: the songs folder as a map, one for all tabs (null: none; tests, scenes). Before the Shell is made.
  void setSongSpace(std::shared_ptr<SongSpace> s) { songSpace_ = std::move(s); }
  SongSpace* songSpace() const noexcept { return songSpace_.get(); }

  // --- undo ---
  // VS.32: by what has the focus: a view with undo steps of its own (view_steps.h) takes back the last thing done, one of those or an
  // edit; else they are undoEdit() and redoEdit(). False: there is nothing, a gesture is running, or a drag in that view.
  bool undo();
  bool redo();
  bool canUndo() const;
  bool canRedo() const;
  std::string_view undoLabel() const;  // of what it would take back
  std::string_view redoLabel() const;
  bool undoEdit();  // store().undo(); false when there is nothing to undo or a gesture is running
  bool redoEdit();

  // --- transport ---
  TransportPort& transport() noexcept { return transport_; }
  // T6.4: the computer MIDI keyboard (action keyboard.toggleComputerMidi, the control bar's keyboard button; no default key since KB.help; the Shell makes it the tree's key
  // listener). Its state changes name themselves in the status line.
  ComputerKeyboard& computerKeyboard() noexcept { return computerKeyboard_; }
  // T8.1: macro mode (SPEC §6.2; pq/views/macro/macro_mode.h): action macro.toggle (Ctrl+CapsLock), the control bar's
  // MACRO lamp. While on it is the tree's key listener in the computer keyboard's place (the Shell swaps them on
  // kMacro); turning one on turns the other off.
  MacroMode& macro() noexcept { return *macro_; }
  const MacroMode& macro() const noexcept { return *macro_; }
  // KB.1: the track whose tuning lays out the computer keyboard: the auto-armed track, else the selected track when it
  // is an armed MIDI track, else the first armed MIDI track (document order), else the selected MIDI track; invalid:
  // none (several armed tracks in different tunings each play in their own tuning, through this one's layout).
  doc::TrackId keyboardTrack() const;
  // Its layout (ComputerKeyboard::layoutSource): the piano layout for 12 degrees per equave or a 12-TET key map, else
  // the scale layout over the degrees per equave of the tuning its live clip plays in (KB.2: liveClipOf). The built
  // tuning is cached on its definition.
  ComputerKeyboard::Layout keyboardLayout();
  // KB.2: the note clip open in the clip view — detailClip() while the detail view is shown in Clip mode — else an
  // invalid ref. A track's live input plays in the tuning of this clip when it is on that track (doc::liveClip).
  doc::ClipRef liveEditedClip() const noexcept;
  // KB.2: where a track's live clip is looked up when no edited clip is on it: the playhead while playing, else the
  // start marker (where Play starts).
  Ticks liveClipAt();
  // KB.2: track `t`'s live clip (doc::liveClip with the two above): the ProjectLink resolves the same from the same
  // state (its own playhead report while playing) for the live pitch tables.
  doc::LiveClip liveClipOf(const doc::Track& t);
  // KB.1: Live's arm on select (its default "Auto-Arm"): while no track is armed by hand, the selected MIDI track is
  // auto-armed — it listens to its input and records as if armed (TransportPort::setAutoArm), and its arm button is
  // lit; not document state, not undoable. Arming any track by hand ends it (clicking the lit button arms by hand).
  doc::TrackId autoArmTrack() const noexcept { return autoArm_; }
  // What a track's arm button shows: armed by hand, or auto-armed.
  bool armShown(const doc::Track& t) const noexcept { return t.mixer.arm || (autoArm_.valid() && t.id == autoArm_); }
  bool playing() { return transport_.playhead().playing; }
  // TU.2: an audition from a view (TransportPort::auditionHz) that displays may light (kLiveNotes; the MOS circle):
  // the clip whose note it plays and the note's absolute degree in that clip's tuning (nullopt: none / not on one).
  struct Audition {
    uint64_t serial = 0;  // 0: none yet
    double hz = 0.0;
    float durationMs = 0.0f;
    doc::ClipRef clip{};
    std::optional<int64_t> degree;
    bool released = false;  // releaseAuditions() since
  };
  void audition(float hz, float velocity, float durationMs, doc::ClipRef clip = {}, std::optional<int64_t> degree = {});
  void releaseAuditions();  // TransportPort::releaseAuditions, and lastAudition().released
  const Audition& lastAudition() const noexcept { return lastAudition_; }
  // Space: stop if playing, else play from the start marker. Shift+Space: continue from the stop position.
  void togglePlay();
  // The Play button: plays from the start marker; TL.4: while playing too (restarts there: a lane click while playing
  // moved the start marker, and the next Play starts from it).
  void play();
  void continuePlayback();
  // T6.6: the Record button. Stopped: the project's count-in, then playback from the start marker
  // (TransportPort::record); counting in: cancels it (stop). While playing it does nothing yet: capturing inputs and
  // punching in on the fly is T6.7 (the status line says so).
  void record();
  // T6.9: Capture MIDI (Ctrl+Shift+C, the control bar's button): TransportPort::captureMidi at the start marker (the
  // insert marker); the status line says when nothing was played.
  void captureMidi();
  // The stop button: stops; when already stopped, returns the start marker to the beginning (Live).
  void stopButton();
  Ticks startMarker() const noexcept { return startMarker_; }
  void setStartMarker(Ticks t);
  // bug-paused-playhead: a press that places the start marker (empty lane space, automation lanes): the marker goes to
  // `t` and, while stopped, the transport locates there too (where Shift+Space resumes and the stopped playhead is
  // drawn), before the views hear kTransport. jumpTo also locates while playing (the arrangement's locateAt).
  void placeStart(Ticks t);
  // SEL.1 (ticket 2026-12-24_09-42-32): the one way from a time range made or changed by hand (a drag either way,
  // Shift+click, Shift+arrows) to the start marker: its left edge, where a click would have put it (placeStart: playback
  // goes on). Called when the gesture ends, so nothing jumps under a drag; does nothing when the marker is there already.
  // The arrangement's commands that take the highlight elsewhere (Ctrl+D) call it as well (Editor::selectResult).
  void startAtRange(TickRange r);
  void jumpTo(Ticks t);
  // bug-roll-playhead: the scrub areas (Live's): a click or drag in a time ruler — the arrangement's, the lanes' compact
  // ones, the clip view's — plays from there: the start marker goes to `t` (clamped at 0); stopped, playback starts
  // there; playing, it jumps there.
  void playFrom(Ticks t);
  // Follow (view.toggleFollow, Ctrl+Shift+F; View > Follow): while playing, every timeline view (the arrangement, the
  // project patch view's lanes, the clip view) pages when the playhead leaves it. View state, default on, not saved;
  // a switch notifies kTransport.
  bool follow() const noexcept { return follow_; }
  void setFollow(bool on);

  // --- the visible time range (TL.1, SPEC §15 2026-11-08 "track lanes in the circuit view") ---
  // ONE time window for every timeline view: the arrangement's lanes and the project patch view's band lanes show the
  // same range, each mapping it onto its own pixel width ("the same range, endless zoom"). `start` is the tick at the
  // left edge, `span` the ticks shown (0: not set yet — the first view laid out sets it). setTimeWindow clamps (start in
  // [0, kMaxTicks / 2], span in [kMinTimeSpan, kMaxTimeSpan]) and notifies kTimeWindow when it changed. Not saved.
  struct TimeWindow {
    double start = 0.0;
    double span = 0.0;
    friend bool operator==(const TimeWindow&, const TimeWindow&) = default;
  };
  static constexpr double kMinTimeSpan = static_cast<double>(kPpq) / 64.0;          // a 1/256 note
  static constexpr double kMaxTimeSpan = static_cast<double>(kPpq) * 4.0 * 100000.0;  // 100 000 bars of 4/4
  const TimeWindow& timeWindow() const noexcept { return window_; }
  void setTimeWindow(double start, double span);
  // BR22.L: the user opened a project (File > Open, the app's start, a recovery, File > New): the window holds its content (clips, takes, locators) with a small margin; one of up to
  // kFitBars bars leaves the window not set (span 0): the arrangement's default zoom. While nobody moved the window
  // since (timeWindowFitted) a view keeps the span when its width changes, not the zoom.
  void fitTimeWindow();
  bool timeWindowFitted() const noexcept { return fittedWindow_.span > 0.0 && window_ == fittedWindow_; }
  static constexpr double kFitMargin = 1.04;
  static constexpr int64_t kFitBars = 8;

  // --- grid (shared by the arrangement and the piano roll; Ctrl+1–5 and the grid menu edit it, T3.9/T3.11) ---
  // GZ.1: setGrid keeps the choice in the view preferences (ViewPrefs::grid).
  const GridSpec& grid() const noexcept { return grid_; }
  void setGrid(const GridSpec& g);
  // The focused editor reports the division its adaptive grid resolves to at its zoom (nullopt: no editor).
  // GM.2: `trackGrid` — the focused piano roll's clip sits under a groove section of its track, whose divisions are
  // the grid there ("8 · 3L 5s"; empty: the global grid). GL.4: `reporter` names the editor that reported (gridReporter):
  // the last one keeps the chip up to date on a document change while nothing else has focus.
  void setResolvedGrid(std::optional<GridDivision> d, std::string_view trackGrid = {}, const void* reporter = nullptr);
  const std::optional<GridDivision>& resolvedGrid() const noexcept { return resolvedGrid_; }
  const void* gridReporter() const noexcept { return gridReporter_; }
  // Control-bar text: the track grid when there is one ("8 · 3L 5s"), else the division ("1/16", "1/8T"), an adaptive
  // one with its density ("1/16 Narrow"; GZ.1), or "Adaptive (Medium)" with no editor to resolve it. "Off" for an off
  // grid; " · Snap off" appended when snapping is off (in the density's place: both do not fit).
  std::string gridLabel() const;

  // --- GL.4 / GL.5 (docs/plans/BR14.md "GL.4"): the groove layer edited, per GROOVE ---
  // ONE value per groove (GL.5: tracks sharing a groove share it) that the arrangement's groove strip and rows, the
  // circuit's groove block (its circle) and the piano roll's Groove lane all read and set, so switching the layer in one
  // switches it in all. Unset: the bar layer when `section` (the section the caller shows) has only a bar layer, else
  // the beat layer. View state: not saved, not undoable. setGrooveLayer notifies view_change::kGrid (no bit is free; the
  // views that draw a groove watch kGrid) and moves grooveLayerSerial, which those views compare to tell a layer switch
  // from a grid change.
  doc::GrooveLayer grooveLayer(doc::GrooveId g, const doc::GrooveLayers* section = nullptr) const noexcept;
  void setGrooveLayer(doc::GrooveId g, doc::GrooveLayer l);
  // An editor opening on `section`: when the groove's layer is off there and the other one is on, the other one (the
  // layer the section has) becomes the groove's.
  void followGrooveLayer(doc::GrooveId g, const doc::GrooveLayers& section);
  // GL.5: the groove copied with Ctrl+C on a groove block (Ctrl+V links it, Ctrl+Shift+V pastes an independent copy).
  // The project's own groove as it is now (`here`), or, copied in another project (TB.10) or deleted since, the groove as it
  // was at the copy: doc::ops::adoptGroove. Null: nothing copied.
  const doc::GrooveSlot* grooveClipboard(bool* here = nullptr) const noexcept;
  void setGrooveClipboard(doc::GrooveId g);
  uint64_t grooveLayerSerial() const noexcept { return grooveLayerSerial_; }

  // --- editing tools (T3.11) ---
  // Draw mode (B): shared by the clip view and the arrangement, like Live's.
  bool drawMode() const noexcept { return drawMode_; }
  void setDrawMode(bool on);

  // --- VP.9: MIDI Map mode (SPEC §9.7; pq/document/model.h "Control mappings") ---
  // Ctrl+M (mapping.toggleMidiMap) toggles it (view_change::kMidiMap; TransportPort::setMidiLearn follows it). While
  // on, the Device view tints every control a controller can move (mapped ones show their source) and a click picks one
  // (setMidiMapTarget); the next controller message (midiLearned, from the app's MIDI feed) maps the picked control:
  // SetControlMapping, one undo step (a remapped control keeps its range and takeover). Off clears the pick.
  // MM.1: the target is ANY automatable param (model.h "Control mappings"): `ref`, and `param` a device param's name.
  struct MidiMapTarget {
    doc::ParamRef ref;
    std::string param;
    static MidiMapTarget device(doc::DeviceId d, std::string name) {
      return {doc::ParamRef::device(d, name), std::move(name)};
    }
    friend bool operator==(const MidiMapTarget&, const MidiMapTarget&) = default;
  };
  struct LearnedControl {
    std::string port;     // the port's name
    uint8_t channel = 1;  // 1 … 16
    doc::ControlSourceKind source = doc::ControlSourceKind::Cc;
    uint8_t number = 0;   // CC / key (0: bend, pressure)
    uint8_t value = 0;    // MM.1: the message's value (a CC's 0 … 127): a relative encoder is told by them
  };
  bool midiMapMode() const noexcept { return midiMapMode_; }
  // TW.1: what the notes do when their tuning gets another number of notes (the wheel's footer sets it; TuningEdit).
  doc::NotesRule tuningNotesRule() const noexcept { return tuningNotesRule_; }
  void setTuningNotesRule(doc::NotesRule r) noexcept { tuningNotesRule_ = r; }
  void setMidiMapMode(bool on);
  const std::optional<MidiMapTarget>& midiMapTarget() const noexcept { return midiMapTarget_; }
  void setMidiMapTarget(std::optional<MidiMapTarget> t);
  // MM.1: "MIDI Learn" from any control's menu without entering the mode: the next controller message maps `t` (one
  // undo step), then learning ends; Esc (mapping.cancel), another learn or entering the mode cancels it. learningOnce:
  // one is waiting.
  void learnOnce(MidiMapTarget t);
  bool learningOnce() const noexcept { return learnOnce_; }
  void cancelLearnOnce();
  // MM.2: Esc (mapping.cancel; the shell's key listener takes it ahead of a focused view while either is on): a pending
  // learn cancelled, else MIDI Map mode ended. False: neither was on.
  bool cancelMidiMapping();
  // MM.1: a readable name of a mapping's target ("Basic Synth: Release", "Keys: Volume", "5L 7s: Generator").
  std::string mappingTargetName(const doc::ControlMapping& m) const;
  // UI thread. False (nothing mapped): map mode off (and no learnOnce) or no control picked. MM.1: a learn onto a new
  // target keeps the source's other mappings (one controller may drive several params); a CC whose values come as a
  // relative encoder's (the same step value repeated: 1 / 127 two's complement, 63 / 65 binary offset) becomes one.
  bool midiLearned(const LearnedControl& c);
  // The picked control's mapping removed (Delete in map mode); false: none.
  bool removePickedMapping();

  // --- the clip in the clip view (T3.11) ---
  // The note clip the detail view's clip view edits (an invalid ClipRef: none). The arrangement (T3.8) sets it when
  // a clip is selected; the clip view shows "No clip selected" when it is unset or the clip no longer exists.
  const doc::ClipRef& detailClip() const noexcept { return detailClip_; }
  // Setting a clip opens the detail view the first time (it starts collapsed until a clip is opened: T3.x-fix-look,
  // the M3 review's UI §5); after the user has shown or hidden it (Ctrl+Alt+L, Shift+Tab, the status bar) their
  // choice stands.
  // BR23.A: `at` (ticks from the clip's start, 0 <= at): where the user pressed on it: the clip view comes up centred there
  // (time, and the notes around it), also when it shows the clip already. Without it a new clip is fitted whole.
  void setDetailClip(const doc::ClipRef& clip, std::optional<Ticks> at = std::nullopt);
  struct DetailFocus {
    doc::ClipRef clip{};
    Ticks at = 0;
    uint64_t serial = 0;  // counts up with every press; 0: none yet
  };
  const DetailFocus& detailFocus() const noexcept { return detailFocus_; }
  // The track that is worked on of those that are selected (invalid: none): the arrangement's first one, or the one whose block was clicked in
  // the circuit since. The control bar shows its tuning.
  doc::TrackId selectedTrack() const noexcept { return selectedTrack_; }
  void setSelectedTrack(doc::TrackId t);  // … as the only one
  // VS.33: every selected track, in the arrangement's order. Empty: none, and after another project was opened, until something is selected in
  // it. `one`: which of them (or which track in a group of them) is selectedTrack(); invalid: the first (and with no tracks it is
  // the only one). kSelection says when either changed.
  const std::vector<doc::TrackId>& selectedTracks() const noexcept { return selectedTracks_; }
  void setSelectedTracks(std::vector<doc::TrackId> tracks, doc::TrackId one = {});
  // `t` is worked on now (its chain is shown, a circuit is opened in it): selectedTrack(). Is it one of the selected ones, or in a group that
  // is, these stay selected; else it is the only one.
  void workOnTrack(doc::TrackId t);
  // MD.1 (docs/plans/MD.md; pq/views/depth_arcs.h): the MODULATION FOCUS — the cables whose depth arcs every knob they
  // reach shows (the circuit, opened panels, the Device view): the selected cable(s), or every cable out of a selected
  // block. Sorted, unique. Set by the view whose selection changed; notifies kModFocus (and bumps the serial the knobs'
  // repaint keys read).
  const std::vector<doc::WireId>& modulationFocus() const noexcept { return modFocus_; }
  uint64_t modulationFocusSerial() const noexcept { return modFocusSerial_; }
  void setModulationFocus(std::vector<doc::WireId> wires);
  // MD.3: the Depth cable whose range was last dragged or flipped: drawn on top of its control's other rings.
  doc::WireId lastDepthWire() const noexcept { return lastDepthWire_; }
  void setLastDepthWire(doc::WireId w) noexcept { lastDepthWire_ = w; }
  // MD.4: the Depth cables by driven device, of the current snapshot (built lazily; views::depthArcs reads it).
  DepthWireIndex& depthWires() const;

  // --- automation override (T3.15, SPEC §9.6) ---
  // A parameter with an automation lane that is changed by hand (a mixer drag, a type-in, the activator) is
  // overridden: its automation is off until "Re-enable Automation" (Live). The context marks it from the document's
  // Param changes; state only until T3.17 lowers it. A step that writes the lane too is an edit of the automation and
  // overrides nothing (VS.24). Cleared by reenableAutomation, newProject and openProject;
  // an override whose lane is gone is dropped. Notifies kAutomation.
  bool automationOverridden(const doc::ParamRef& p) const noexcept;
  bool anyAutomationOverridden() const noexcept { return !overrides_.empty(); }
  std::span<const doc::ParamRef> automationOverrides() const noexcept { return overrides_; }
  void overrideAutomation(const doc::ParamRef& p);
  void reenableAutomation();
  bool reenableAutomation(std::span<const doc::ParamRef> only);  // these alone; true: one of them was overridden
  // --- listening (VS.19) ---
  // A solo that is a way of listening and no edit (the S in the Visualizer's highlight card): these tracks are heard as if they, and
  // nobody else, were soloed. The document knows nothing of it: neither does a save, an export, a freeze or the history. The playback
  // link hands it to the lowering, the mixers' S buttons show it. It ends with listen(std::nullopt), when an edit, undo or redo
  // moves a solo of the project, with the last of its tracks, and with another document. Notifies kKeyboard.
  const std::vector<doc::TrackId>* listening() const noexcept { return listening_ ? &*listening_ : nullptr; }  // null: the project's solos are heard
  void listen(std::optional<std::vector<doc::TrackId>> tracks);
  bool soloHeard(const doc::Track& t) const noexcept { return doc::AudibilityOptions{.soloed = listening()}.solo(t); }
  // The S of a mixer, or the key: by what is heard. An empty edit: who is put out was but listened to, the others go on.
  doc::ops::EditResult pressSolo(std::span<const doc::TrackId> tracks, bool additive);

  // --- automation recording (AR.1, docs/plans/TU.md "AR.1") ---
  // While the transport records (TransportPort::recordingTick: not counting in; inside the punch region when punch is
  // on) and the project's Automation Arm is on (RecordSettings::automationArm), every hand-made change of an automatable
  // parameter — from any control: whatever dispatches a Param change — is a TOUCH: its values are kept at the record
  // tick. A touch inside a gesture (a knob drag) lasts until the gesture commits (released; Esc drops it); a change
  // outside one (a click, a typed value) latches. While a touch is held its lane is overridden (the hand's value plays,
  // through the engine's live-param path), and on release the lane plays again. Nothing is written to the document
  // while recording: the playback link takes the touches when the session ends (takeRecordedAutomation) and commits
  // them with the take as one undo step ("Record"; doc::ops::RecordingCommit::automation). Undo / redo never touch.
  bool recordingAutomation() const noexcept { return !autoTakes_.empty(); }
  // VS.4b: while one of these lives, a change is no touch: the knob is turned, over the whole song, and nothing of it is
  // recorded. For a tool that edits what has no moment (the Visualizer's EQ lines). UI thread.
  class NoTouch {
  public:
    explicit NoTouch(ViewContext& ctx) noexcept : ctx_(ctx) { ++ctx_.noTouch_; }
    ~NoTouch() { --ctx_.noTouch_; }
    NoTouch(const NoTouch&) = delete;
    NoTouch& operator=(const NoTouch&) = delete;

  private:
    ViewContext& ctx_;
  };
  // The touches so far (open ones end at `end`, the session's last tick, when given), each recorded parameter's override
  // lifted (its lane plays what was written); the context forgets them.
  std::vector<doc::ops::RecordedAutomation> takeRecordedAutomation(std::optional<Ticks> end = std::nullopt);
  // The thinning tolerance of a recorded parameter (its unit): 0.1 dB, pan 0.005, cents 0.05, reference 0.01 Hz, a
  // device / wire param 0.2 % of its range, 0 for the activator (exact steps).
  static double recordTolerance(const doc::Project& p, const doc::ParamRef& r) noexcept;

  // T4.18: "Show Automation" (a knob's context menu): asks the arrangement to show `p`'s lane under `track` (the
  // device's track). Notifies kShowAutomation; the arrangement takes the request (takeShowAutomation) and shows it.
  // PB.7: `reveal` false — a TOUCH (a plugin's own gesture): the track's chooser (automation mode) and its follow lane,
  // when its lanes are shown, follow `p`; hidden lanes stay hidden (ArrangementAutomation::touchParam).
  struct ShowAutomationRequest {
    doc::TrackId track;
    doc::ParamRef param;
    bool reveal = true;
  };
  void showAutomation(doc::TrackId track, const doc::ParamRef& p, bool reveal = true);
  std::optional<ShowAutomationRequest> takeShowAutomation() noexcept;

  // --- PB.7: plugin params touched, Configure (docs/plans/PB.md PB.7) ---
  // A gesture in a plugin's own editor on its param `param` (ProjectLink's pump: a VST3 beginEdit / CLAP gesture, or a
  // value without one): that param is the LAST TOUCHED one (lastTouchedParam) and its track's automation follows it
  // (showAutomation with reveal false: the chooser, the follow lane; no lane is created). While Configure is on for the
  // device (pluginConfiguring), the param joins the device's configured params, its parameter strip (one undo step,
  // SetPluginParamConfigured); off, a gesture adds nothing. Strip slider presses and in-app knobs touch through the
  // canvas (showControlAutomation) and set lastTouchedParam too.
  void pluginParamTouched(doc::DeviceId device, uint32_t param);
  struct TouchedParam {
    doc::DeviceId device;
    std::string param;  // the device param's name ("p<id>" for a plugin's)
  };
  const std::optional<TouchedParam>& lastTouchedParam() const noexcept { return lastTouched_; }
  void setLastTouchedParam(doc::DeviceId device, std::string param) { lastTouched_ = TouchedParam{device, std::move(param)}; }
  // The node editor's Configure toggle (view state, per device, not saved).
  bool pluginConfiguring(doc::DeviceId device) const noexcept;
  void setPluginConfiguring(doc::DeviceId device, bool on);

  // --- the mixer (pq/views/mixer/mixer.h) ---
  // SV.1: the controller every strip of the shell's mixer shares, wherever the strip is (track headers, mixer view, the
  // Visualizer). installMixer sets it; the shell's widgets own it. Null without a shell with a mixer.
  std::shared_ptr<MixerController> mixer() const noexcept { return mixer_.lock(); }
  void setMixer(const std::shared_ptr<MixerController>& m) noexcept { mixer_ = m; }

  // --- layout state ---
  bool detailVisible() const noexcept { return detailVisible_; }
  // FS.1: whether the window is full screen: the app reports what the window did; the View menu's check mark reads it.
  bool fullscreen() const noexcept { return fullscreen_; }
  void setFullscreen(bool on) noexcept { fullscreen_ = on; }
  void setDetailVisible(bool v);
  DetailMode detailMode() const noexcept { return detailMode_; }
  void setDetailMode(DetailMode m);  // (Device does nothing while the Device view is shelved)
  // Shift+Tab: switch clip ↔ device (and show the detail view if hidden). Nothing while the Device view is shelved.
  void toggleClipDevice();
  // SV.1 (pq/views/shelved.h): the views that are switched off. Set before Shell::create (tests, picture scenes): the
  // shell installs its views, menus and keys by it.
  const ShelvedViews& shelved() const noexcept { return shelved_; }
  void setShelved(const ShelvedViews& s) noexcept { shelved_ = s; }
  // ViewPrefs::circuitMode as it applies: "In device" needs the Device view; while that is shelved the circuit floats (the
  // setting stays as the user left it).
  CircuitMode circuitMode() const noexcept {
    return shelved_.deviceView && viewPrefs_.circuitMode == CircuitMode::DeviceStrip ? CircuitMode::Floating : viewPrefs_.circuitMode;
  }
  bool browserVisible() const noexcept { return browserVisible_; }
  void setBrowserVisible(bool v);
  // The Tunings panel (T3.19, SPEC §3.2; View > Tunings): hidden at start. Notifies kLayout.
  bool tuningsVisible() const noexcept { return tuningsVisible_; }
  void setTuningsVisible(bool v);

  // --- info view (T3.19) ---
  // A widget whose info() text changes while it stays hovered (the piano roll's pitch readout under the pointer) calls
  // this; the info view re-reads infoFor(hovered). Notifies kInfo.
  void infoChanged() { notify(view_change::kInfo); }

  // --- project samples (T5.8; pq/document/samples.h) ---
  // Samples are referenced where they are; on open (and whenever the table or the folders change) each is resolved:
  // a sample found elsewhere (moved with the project's folders, in a search folder) gets its new path without an undo
  // step, and the clips of samples that stay missing play silence; the status line then says "N samples missing —
  // Relink…" (file.relinkSamples).
  // Folders searched after the project folder (library places, the last relink folder). Re-resolves.
  void setSampleSearchFolders(std::vector<std::string> folders);
  const std::vector<std::string>& sampleSearchFolders() const noexcept { return sampleFolders_; }
  // The resolution of every table entry, in table order (absolute paths; empty = missing).
  const std::vector<doc::SampleResolution>& sampleResolutions() const noexcept { return sampleRes_; }
  // The missing samples that a clip plays.
  const std::vector<doc::SampleId>& missingSamples() const noexcept { return missing_; }
  // Whether a sample can play (resolved), and its absolute path ("" when missing or unknown).
  bool sampleAvailable(doc::SampleId id) const noexcept;
  std::string samplePath(doc::SampleId id) const;
  // BR25: the last write of a sample's file (0: missing) as the song took the file up, or read it last (sampleFilesRead); what
  // another program writes after that is not in what is heard, so it is not in here either.
  int64_t sampleTime(doc::SampleId id) const noexcept;
  // What the pictures and the analysis of a sample are of: its content hash and that time. The hash alone reads three windows
  // of a file (doc::fileIdentity) and stays what says which file it is: a copy has another time.
  uint64_t sampleVersion(doc::SampleId id) const noexcept;
  // How often a file of the song was found written again with the same hash (what is kept by the hash is out of date).
  uint64_t samplesRewritten() const noexcept { return samplesRewritten_; }
  // Searches `folder` (recursively, by name; size and hash verified) for every missing sample and relinks those found
  // (not an undo step); the folder becomes a search folder. Returns how many were relinked.
  uint32_t relinkMissingSamples(std::string_view folder);
  // File → Collect All and Save: copies every used sample from outside the project into samples/imported/, then saves
  // with the new paths (project.pqd last: a failure leaves the saved project as it was). The copy runs on a worker
  // thread when the app installed a UI poster (setUiPoster): this returns at once, progress goes to the status line,
  // and the relocation + save happen on the UI thread when the copy is done; without a poster it runs here. Fails for
  // an untitled project (Save As first) and while a collect runs.
  Status collectAllAndSave(const doc::CollectOptions& options = {});
  bool collecting() const noexcept { return collectWorker_ != nullptr; }
  // Posts a function to the UI thread (the app: an SDL user event); null: background work runs synchronously.
  using UiPoster = std::function<void(std::function<void()>)>;
  void setUiPoster(UiPoster post);  // (the one before is used no more when this returns)
  const UiPoster& uiPoster() const noexcept { return post_; }

  // --- waveform overviews (T5.5; pq/views/waveforms.h) ---
  // The overviews of the project's samples (the arrangement's audio clips, the audio clip view). Cleared on new /
  // open; entries whose file changed are dropped when the samples are resolved again.
  Waveforms& waveforms() noexcept { return *waveforms_; }
  // Waveforms calls this when an overview arrived or grew (notifies kWaveforms).
  void waveformsChanged() { notify(view_change::kWaveforms); }
  // --- sample analysis (T6.8; pq/views/sample_analysis.h): transients and tempo per project sample ---
  SampleAnalysis& sampleAnalysis() noexcept { return *sampleAnalysis_; }
  void sampleAnalysisChanged() { notify(view_change::kSampleAnalysis); }
  // SM.9: a group panel's fold section was opened or folded (ViewState::panelWindows' folds): saved view state, and the
  // hosts lay the panel out again (its shown size may change).
  void panelFoldsChanged() {
    viewStateChanged();
    notify(view_change::kPanelFolds);
  }

  // --- drops (T5.7; pq/views/file_probes.h, pq/views/sample_drop.h) ---
  // What dragged files are, probed off the UI thread while they hover.
  FileProbes& fileProbes() noexcept { return *probes_; }
  // BR25: these files have been read (the probes; the playback's loader): the song's entries for them say what is in them
  // now — length, rate, channels, content —, in the whole history and without an undo step, as a relink: what was in them
  // before is nowhere any more. A song that had nothing to save still has not. Nothing when they say so already.
  void sampleFilesRead(std::span<const ProbedFile> files);  // (pq/views/file_probes.h)
  // Called with the absolute path (doc::absoluteSamplePath form) of every audio file the probes read (a drag brings it in,
  // the first time it hovers; it is loaded in another way; something has written to it since): the app loads it into the
  // playback link's sample pool so it plays at once after the drop. Null: none.
  using SamplePreloader = std::function<void(const std::string& absPath)>;
  void setSamplePreloader(SamplePreloader fn) { preload_ = std::move(fn); }
  const SamplePreloader& samplePreloader() const noexcept { return preload_; }
  // VZ.3: the displays' tone preview (the app: AudioOutput's monitor tone; null: none). Must outlive its use.
  void setTonePort(TonePort* p) noexcept { tone_ = p; }
  TonePort* tonePort() const noexcept { return tone_; }
  // VS.2: what the Visualizer shows (null: there is no Visualizer). Set once, before the window is opened.
  void setVisualizerPort(VisualizerPort* p) noexcept { visualizer_ = p; }
  VisualizerPort* visualizerPort() const noexcept { return visualizer_; }

  // --- the browser's data (T5.10; pq/views/browser/library.h) ---
  Library& library() noexcept { return *library_; }
  // Library calls this when places, the index or tags changed (notifies kLibrary).
  void libraryChanged() { notify(view_change::kLibrary); }

  // --- status line ---
  // FZ.3: `action` (optional) is offered as a button next to the message until the next setStatus.
  void setStatus(std::string text);

  // --- BR22.L: typed texts that do not parse yet, by device (this session's; not in the document) ---
  const TextDraft* textDraft(doc::DeviceId d) const {
    if (textDrafts_.empty()) return nullptr;
    const auto it = textDrafts_.find(d.value);
    return it != textDrafts_.end() ? &it->second : nullptr;
  }
  void setTextDraft(doc::DeviceId d, TextDraft t) {  // (an empty text: none)
    if (t.text.empty()) textDrafts_.erase(d.value);
    else textDrafts_[d.value] = std::move(t);
  }
  void setStatus(std::string text, StatusAction action);
  const std::string& status() const noexcept { return status_; }
  const StatusAction& statusAction() const noexcept { return statusAction_; }
  // SW.U4: an action by id as a status-line button (runs it through the registry when pressed; nothing when unknown).
  StatusAction actionButton(std::string label, std::string_view actionId);
  // Runs the offered action (the status line's button); the action is dropped first (it may set a new status).
  void runStatusAction();

  // --- actions and keymap ---
  ui::ActionRegistry& actions() noexcept { return actions_; }
  const ui::ActionRegistry& actions() const noexcept { return actions_; }
  const ui::Keymap& keymap() const noexcept { return keymap_; }
  // A keymap scope id ("arrangement", "pianoroll", …): stable for the context's lifetime, also across applyKeymap.
  ui::ScopeId scope(std::string_view name);
  // Rebinds the keymap from `file` (every "implemented" action must be registered by now). Replaces any previous
  // bindings, so it can be called again after more views registered their actions.
  Status applyKeymap(const ui::KeymapFile& file);
  // applyKeymap(assets/keymaps/ableton.json).
  Status applyDefaultKeymap();
  // View actions (T3.11): the context registers every id in kPianoRollActions up front with a forwarding handler,
  // so the keymap binds them whether or not the view exists (a bare context or shell, tests); while no view has
  // installed a handler the action is disabled and its chord falls through (Q27). A view installs its handlers
  // when it is created and clears them when it is destroyed. Unknown ids are ignored (asserted in dev builds).
  void setViewAction(std::string_view id, std::function<void()> handler, std::function<bool()> enabled = {});
  void clearViewAction(std::string_view id);
  static constexpr std::string_view kPianoRollActions[] = {
      "pianoroll.selectAll", "pianoroll.copy",      "pianoroll.cut",       "pianoroll.paste",
      "pianoroll.duplicate", "pianoroll.delete",    "pianoroll.quantize",  "pianoroll.stepUp", "pianoroll.loopSelection",
      "pianoroll.stepDown",  "pianoroll.equaveUp",  "pianoroll.equaveDown", "pianoroll.toggleActive",
      "pianoroll.fold",      "pianoroll.toggleScale", "pianoroll.nudgeLeft", "pianoroll.nudgeRight",
      // T4.16b
      "pianoroll.nudgeFineLeft", "pianoroll.nudgeFineRight", "pianoroll.shorten", "pianoroll.lengthen",
      "pianoroll.deselect",
      // BR22.L: = / - as in the arrangement
      "pianoroll.zoomIn", "pianoroll.zoomOut",
      // T7.6
      "pianoroll.glide",
      // T7.14: Tune to JI / back (Ctrl+Shift+J), walk the active JI group (Alt+Up / Alt+Down), the proportion tool (J)
      "pianoroll.tuneToJi", "pianoroll.walkUp", "pianoroll.walkDown", "pianoroll.proportionTool",
      // AP.7: Flatten to Clip (Ctrl+Alt+F)
      "pianoroll.flattenArp",
      // BR.AK: the clip box's Legato / ×2 / ÷2 / Arp buttons (no default keys)
      "pianoroll.legato", "pianoroll.doubleTime", "pianoroll.halveTime", "pianoroll.arpeggiate",
      // TF.1: the transform menu (Ctrl+Q) and the last transform again (Ctrl+Shift+Q)
      "pianoroll.transform", "pianoroll.transformRepeat"};
  // View actions of the MOS wheel (T3.14): installMosWheel sets the handler (Ctrl+Shift+W, Q15).
  static constexpr std::string_view kMosWheelActions[] = {"tuning.openMosWheel"};
  // T3.10: the mixer view's toggle (Ctrl+Alt+M), forwarded the same way (installMixer sets the handler; none while the view
  // is shelved).
  static constexpr std::string_view kMixerActions[] = {"view.toggleMixer"};
  // T3.18: the preferences window (Ctrl+, as in Live), forwarded the same way (installPreferences sets the handler).
  static constexpr std::string_view kPrefsActions[] = {"app.preferences"};
  // SW.U1: F10 opens the menu bar's File menu from the keyboard (the shell's MenuBar sets the handler).
  static constexpr std::string_view kMenuBarActions[] = {"view.menuBar"};
  // HK.1: Help > Hotkeys (F1): the hotkey sheet (installHotkeySheet sets the handler).
  static constexpr std::string_view kHelpActions[] = {"view.hotkeys"};
  // FS.1: View > Full Screen (F11, as in Live): the app's window sets the handler (disabled without a window).
  // NV.2: the floating window used last as large as the app's window, and back (Shift+F; the shell sets the handler).
  static constexpr std::string_view kWindowActions[] = {"view.toggleFullscreen", "view.fillWindow"};
  // VS.1: View > Visualizer (Ctrl+Alt+V), forwarded the same way (installVisualizer sets the handler; disabled without
  // a VisualizerPort).
  static constexpr std::string_view kVisualizerActions[] = {"view.toggleVisualizer"};
  // EX.2: File > Export Audio… (Ctrl+Shift+R, as in Live), forwarded the same way (installExportAudio sets the handler).
  static constexpr std::string_view kExportActions[] = {"file.exportAudio"};
  // T3.19: Create > New Main Tuning (installTuningsPanel sets the handler: it shows the panel with the new tuning).
  static constexpr std::string_view kTuningsActions[] = {"tuning.newMain"};
  // T4.2: View > Open Patch in Circuit View… (installCircuitViewer sets the handler: file dialog → circuit viewer).
  static constexpr std::string_view kCircuitActions[] = {"view.openPatch"};
  // T4.1: the Device view's edits (installDeviceChain sets the handlers; scope "devices"). SV.1: while it is shelved only the
  // three add… have one (installWithoutDeviceView).
  // T4.8: device.group (Ctrl+G: the selection into a rack). T4.16c: the arrow keys (select / extend / move, chains).
  static constexpr std::string_view kDeviceChainActions[] = {
      "device.delete",     "device.copy",       "device.cut",         "device.paste",      "device.duplicate",
      "device.toggleActive", "device.group",    "device.selectPrev",  "device.selectNext", "device.extendPrev",
      "device.extendNext", "device.selectFirst", "device.selectLast", "device.moveLeft",   "device.moveRight",
      "device.chainUp",    "device.chainDown",  "device.ungroup",     "device.rename",
      "device.addInstrumentRack", "device.addAudioEffectRack", "device.addArpeggiator"};
  // T4.7: View > Cables (Show / Fade / Hide) and deleting the selected wire (installWiring sets the handlers).
  static constexpr std::string_view kWiringActions[] = {"view.cycleCables", "wire.delete"};
  // T4.13: View > Project Patch (Ctrl+W): the project patch view in the track area (installProjectPatch sets it).
  // T5.x-one-circuit: View > Track Circuit (Ctrl+Alt+C): the project patch view on the selected track's band, opened
  // (it was T5.x-circuit-chain's separate Track-level view).
  static constexpr std::string_view kPatchActions[] = {"view.togglePatch", "view.trackCircuit"};
  // T5.10: Ctrl+F: shows the browser and focuses its search field (installBrowser sets the handler).
  static constexpr std::string_view kBrowserActions[] = {"browser.search"};
  // Ids of the global actions this context registers (also in docs/HOTKEYS.md).
  static constexpr std::string_view kGlobalActions[] = {
      "transport.playStop", "transport.continue", "transport.record", "transport.captureMidi", "transport.panic", "edit.undo", "edit.redo", "file.new",
      "file.open",          "file.save",          "file.saveAs", "file.closeTab", "file.nextTab", "file.previousTab", "view.toggleClipDevice", "view.toggleClipWindow", "view.toggleDetail",
      "edit.toggleDrawMode", "grid.narrow",        "grid.widen",  "grid.toggleTriplet", "grid.toggleSnap",
      "grid.toggleFixed",   "view.toggleTunings", "file.collectAllAndSave", "file.relinkSamples",
      "view.toggleBrowser", "macro.toggle", "view.toggleFollow", "mapping.toggleMidiMap", "mapping.cancel"};

private:
  void notify(uint32_t bits);
  void onStoreEvent(const doc::StoreEvent& e);
  void syncLoop();
  void afterLoad();
  // T5.8: resolve the table, relocate what moved (no undo step; not from inside a store notification), update the
  // missing set.
  void refreshSamples(bool relocate = true);
  void samplesResolved();  // tells who keeps something by a sample's file
  void finishCollect();   // T5.8: the UI-thread end of a collect (relocate, save, status)
  // OPT H4: what a save wrote is read back (AQ.4) on a thread of its own; one save at a time, the latest wins. A fault goes
  // to the status line. Without a UI poster: here and at once.
  void checkSaved(std::string text);
  void startSaveCheck();
  void finishSaveCheck();
  void registerGlobalActions();
  void declareViewActions(std::span<const std::string_view> ids);
  // T6.7 / M6 review C1: an untitled project's recordings into the project it is first saved as. The document is not touched:
  // it names them there once that save is on disk; when it fails they go back.
  struct TakeMove {
    std::string from, to;  // UTF-8; the file has one of two states:
    bool copied = false;   // false: it is at `to` only; true: at both (the move was refused)
  };
  std::vector<TakeMove> moveUnsavedRecordings(std::string_view dirUtf8) const;
  static std::vector<TakeMove> returnUnsavedRecordings(const std::vector<TakeMove>& moved);  // those that had to stay at `to`
  Status saveFailed(std::string_view dirUtf8, Error e, const std::vector<TakeMove>& moved);
  // After a complete save: the originals of the copied ones, which the project does not name any more.
  void dropCopiedRecordings(const std::vector<TakeMove>& moved) const;
  TakeRename takeRename_;
  SaveChoice askSave();  // app-8: the question, with the takes when there are some
  void discardUnsaved(const std::string& dir, bool includeStore);  // T6.7b / C1: the checks, then unsaved_.discard
  // L13 / AS.2: moves `files` into `toDir` (renamed on a name clash; never copied); (old, new) UTF-8 per file moved.
  static std::vector<std::pair<std::string, std::string>> moveStaleTakes(const std::vector<std::string>& files,
                                                                         std::string_view toDir);
  std::function<bool(const std::string&)> usedElsewhere_;          // TB.7
  // The moved (from, to) takes no sample of this project names, back where they were; how many.
  size_t returnUnplacedTakes(const std::vector<std::pair<std::string, std::string>>& moved);
  size_t placeRecoveredTakes(const std::vector<std::string>& files);  // L13: on a new "Recovered" track; takes placed
  void dropStaleSession(const StaleRecordings& s);  // AS.2: its autosave folder, and itself when nothing else is left

  TransportPort& transport_;
  ComputerKeyboard computerKeyboard_{transport_};  // T6.4
  std::unique_ptr<MacroMode> macro_;                // T8.1
  Audition lastAudition_;                           // TU.2
  doc::DocumentStore store_;
  // SW.P1 (findDevice): the document indexed (held: its pointers stay valid), the lookups made on it before indexing.
  mutable std::weak_ptr<const doc::Project> deviceIndexOf_;
  mutable uint32_t deviceLookups_ = 0;
  mutable IdMap<std::weak_ptr<const TrackBlocks>> trackBlocks_;  // by track id
  mutable std::vector<std::pair<uint32_t, doc::DeviceLoc>> deviceIndex_;  // sorted by id (the first of an id)
  mutable doc::Snapshot wireEndsOf_;  // AQ.6 (wireEnds): the document compared last (held: the next is compared with it)
  mutable uint64_t wireEnds_ = 0, wiresIntoOf_ = 0;
  mutable uint64_t audioInsOf_ = 0;  // (audioInWire) wireEnds() of …
  mutable std::vector<std::pair<uint32_t, doc::WireId>> audioIns_;  // … by track id: its cable
  mutable std::vector<std::pair<uint32_t, std::string>> wiresInto_;  // (wireInto) sorted (device, param)
  struct Derived;  // (isInstrumentGroup, racks)
  Derived& derived() const;
  mutable std::unique_ptr<Derived> derived_;
  doc::Snapshot saved_;  // the snapshot last saved or loaded (dirty() compares pointers)
  std::string projectDir_;
  std::vector<std::string> lastImportReport_;  // AL.1: the last Ableton import's report lines
  PluginStateSaver pluginStateSaver_;  // VP.4
  PluginStatePruner pluginStatePruner_;  // AU.2
  PluginStateCapture pluginStateCapture_;  // VP.4b
  PluginProblem pluginProblem_;            // VP.4b
  std::string pluginStateFallback_;        // VP.4b: recoverAutosave's folder
  PluginCatalog pluginCatalog_;        // VP.4
  uint64_t pluginCatalogGen_ = 0;      // VP.7
  PluginStateOf pluginStateOf_;        // VP.7
  PluginStateSeed pluginStateSeed_;
  PluginEditors* pluginEditors_ = nullptr;  // VP.6
  std::string unsavedRecordingDir_;  // T6.7 / C1: the current untitled document's folder
  UnsavedRecordings unsaved_;        // T6.7b / C1
  std::vector<std::string> savedUnsavedRefs_;  // C1: absolute paths inside unsaved_.root that a save wrote
  std::optional<StaleRecordings> held_;  // AU.app H1: the recovered session, kept until this session holds its document
  uint64_t heldSerial_ = 0;
  bool lastDirty_ = false;
  bool viewStateDirty_ = false;  // ViewState edited since the last save / load
  bool pluginStateDirty_ = false;  // AU.2: a plugin's state changed since the last save / load
  uint64_t pluginStateRev_ = 0;
  doc::ListenerId storeListener_ = 0;

  FileDialogs* dialogs_ = nullptr;
  ProjectTabs* tabs_ = nullptr;  // TB.5
  AudioPrefsPort* audioPrefs_ = nullptr;
  int audioState_ = -1;  // SW.U4: the AudioStatus::State noteAudioStatus saw last (-1: none yet)
  PluginScanPort* pluginScan_ = nullptr;  // VP.7
  ExportPort* exportPort_ = nullptr;  // EX.2
  RenderEditPort* renderEdits_ = nullptr;  // FZ.4
  const doc::DeviceLibrary* devices_ = nullptr;
  std::shared_ptr<Clipboards> clipboards_ = std::make_shared<Clipboards>();  // GU.2, AQ.7, TB.9
  std::shared_ptr<SongSpace> songSpace_;  // SS.1
  Result<std::string> placeTake(const std::string& path) const;  // TB.9: a carried recording into this project's own
  RollHelpView rollHelp_;         // KB.help2
  RollHelpView hotkeySheet_;      // HK.1
  ClipEditorOpener clipEditorOpener_;    // PR.1
  ClipTimePicker clipTimePicker_;        // ZW.4
  EditorYield editorYield_[2];           // ZW.4
  std::function<bool()> editorShown_[2]; // ZW.6
  std::function<void()> sampleSync_;     // ZW.6
  SampleZoom* sampleZoom_ = nullptr;     // ZW.1
  bool sampleDocked_ = false;            // ZW.1
  doc::ClipRef floatingClip_{};          // PR.1
  std::vector<ClipView*> clipViews_;     // PR.1: the docked one first
  ClipView* activeClipView_ = nullptr;   // PR.1
  std::shared_ptr<TransformMemory> transformMemory_;  // TF.1
  ModulationSource* modulation_ = nullptr;
  std::unique_ptr<devices::AnalysisHub> analysis_;  // TX.spectrum
  double sampleRate_ = 48000.0;                       // EQ.4
  uint64_t structural_ = 1;                           // EQ.4
  uint64_t docSerial_ = 1, structuralSerial_ = 1;     // EQ.4b: store events; the one the revision started at
  bool loweringProvided_ = false;                     // EQ.4b
  uint64_t loweringSerial_ = 0;                       // EQ.4b: the app's lowering (setLowering)
  doc::Snapshot loweringFrom_;
  std::shared_ptr<const doc::LoweredProject> lowering_;
  std::vector<std::pair<doc::WireId, std::string>> wireErrors_;  // WI.2: by wire id
  // FZ.3: the freeze source and its statuses of the frozen tracks (by id), the generation they were read at.
  FreezeSource freezeSource_;
  std::vector<std::pair<uint32_t, FreezeView>> freezeStatus_;
  uint64_t freezeGen_ = 0;
  bool freezeDirty_ = true;  // the document's frozen tracks may have changed: read again at the next poll
  bool freezeBusy_ = false;
  uint64_t freezeSerial_ = 0;
  std::shared_ptr<TrackRenders> renders_ = std::make_shared<TrackRenders>();  // AF.5 (shared: a view may go after it)
  StatusAction statusAction_;
  std::unique_ptr<GroupResponses> responses_;         // EQ.4
  std::unique_ptr<LiveModulation> liveModulation_;     // bug-mod-ghost
  std::function<std::shared_ptr<TapRing>(doc::DeviceId, std::string_view)> signalTapOf_;  // GU.7
  FaceVoices faceVoices_;  // GU.7
  NoteStatusSource noteStatusOf_;  // AP.6
  ConvolverIrSource convIrOf_;      // CV.2
  CircuitOpener circuitOpener_;
  ViewPrefs viewPrefs_;
  std::function<void(const ViewPrefs&)> viewPrefsListener_;
  ThemeApplier themeApplier_;  // TH.1
  Ticks startMarker_ = 0;
  bool follow_ = true;   // bug-roll-playhead (was the arrangement's)
  TimeWindow window_{};  // TL.1
  TimeWindow fittedWindow_{};  // BR22.L
  GridSpec grid_{};
  std::optional<GridDivision> resolvedGrid_;
  std::string trackGrid_;  // GM.2
  const void* gridReporter_ = nullptr;  // GL.4
  std::vector<std::pair<uint32_t, doc::GrooveLayer>> grooveLayers_;  // GL.4: (groove id, layer), the grooves set
  uint64_t grooveLayerSerial_ = 0;
  bool fullscreen_ = false;  // FS.1
  bool detailVisible_ = false;  // T3.x-fix-look: collapsed until a clip is shown in it (Live)
  bool detailAuto_ = true;       // no explicit show / hide yet: the first detail clip opens the detail view
  doc::TrackId selectedTrack_{};
  std::vector<doc::WireId> modFocus_;  // MD.1
  uint64_t modFocusSerial_ = 0;
  doc::WireId lastDepthWire_;  // MD.3
  mutable std::unique_ptr<DepthWireIndex> depthWires_;  // MD.4
  doc::TrackId autoArm_{};  // KB.1: autoArmTrack
  void syncAutoArm();
  // KB.1: keyboardLayout's cache (the definition its tuning was built from, its degrees per equave).
  std::optional<doc::TuningDef> keyboardDef_;
  int64_t keyboardDegrees_ = 0;
  ShelvedViews shelved_;  // SV.1
  std::weak_ptr<MixerController> mixer_;
  DetailMode detailMode_ = DetailMode::Clip;
  bool browserVisible_ = false;
  bool tuningsVisible_ = false;
  bool drawMode_ = false;
  doc::NotesRule tuningNotesRule_{};                 // TW.1: KeepPitch
  bool midiMapMode_ = false;                         // VP.9
  std::optional<MidiMapTarget> midiMapTarget_;
  bool learnOnce_ = false;                           // MM.1: one learn outside the mode
  std::vector<uint8_t> learnValues_;                 // MM.1: the picked source's recent values (relative detection)
  std::string learnKey_;                             // … of this source and target
  doc::ClipRef detailClip_{};
  DetailFocus detailFocus_{};
  std::vector<doc::ParamRef> overrides_;  // sorted (T3.15)
  // AR.1: one per parameter touched while recording.
  struct AutoTake {
    doc::ops::RecordedAutomation rec;
    bool open = false;      // its last touch is held by a gesture
    bool overrode = false;  // that touch overrode the lane (lifted on release)
  };
  std::vector<AutoTake> autoTakes_;
  int noTouch_ = 0;  // NoTouch
  std::optional<Ticks> recordTick(const doc::Project& p);
  bool recordTouch(const doc::StoreEvent& e, const doc::ParamRef& r, Ticks tick);
  bool releaseTouches(bool cancel);
  std::optional<ShowAutomationRequest> showAutomation_;  // T4.18
  std::optional<TouchedParam> lastTouched_;   // PB.7
  std::vector<doc::DeviceId> configuring_;    // PB.7: devices with Configure on
  std::string status_;
  std::unordered_map<uint32_t, TextDraft> textDrafts_;  // BR22.L
  std::string undoStatus_;  // BR22.H: undo() / redo()'s message, cleared by the next edit
  TransportLoop loopSent_{};
  bool loopSentValid_ = false;

  // T5.8: project samples.
  std::vector<std::string> sampleFolders_;
  std::vector<doc::SampleResolution> sampleRes_;
  std::unordered_map<std::string, int64_t> sampleTimes_;  // BR25: sampleTime by path (also of one whose entry an undo took away) ...
  uint64_t sampleTimesOf_ = 0;                            // ... in this document (DocumentStore::serial)
  uint64_t samplesRewritten_ = 0;
  std::vector<doc::SampleId> missing_;
  std::shared_ptr<const doc::SampleList> resolvedFor_;  // the table sampleRes_ describes
  std::string resolvedDir_;                              // and the project directory it was resolved in
  UiPoster post_;
  std::unique_ptr<Waveforms> waveforms_;  // T5.5
  std::unique_ptr<SampleAnalysis> sampleAnalysis_;  // T6.8
  std::unique_ptr<FileProbes> probes_;    // T5.7
  std::unique_ptr<NotePreviews> notePreviews_;  // AP.7
  bool notePreviewOn_ = true;                   // AP.7
  std::optional<LaneTab> laneTab_;              // FD.10
  uint64_t laneTabSerial_ = 0;
  friend class ViewSteps;                       // VS.32
  void addSteps(ViewSteps& s) { viewSteps_.push_back(&s); }
  void removeSteps(ViewSteps& s) noexcept { std::erase(viewSteps_, &s); }
  void stepMade() { forgetUndoStatus(); }
  ViewSteps* stepsInFocus() const;              // null: the focus is with nobody who has some
  void forgetUndoStatus();                      // something was done since: "Undo …" is no news any more
  std::optional<LaneSpreadTool> spreadTool_;    // FD.12
  struct LaneOwners;                            // FD.12: laneOwner's estimate, per snapshot
  mutable std::shared_ptr<LaneOwners> owners_;
  const LaneOwners& laneOwners(const doc::Snapshot& s) const;
  std::unique_ptr<Library> library_;      // T5.10
  SamplePreloader preload_;
  TonePort* tone_ = nullptr;
  VisualizerPort* visualizer_ = nullptr;
  struct CollectJob;
  std::unique_ptr<CollectJob> collectWorker_;
  struct SaveCheck;
  std::unique_ptr<SaveCheck> saveCheck_;      // OPT H4: runs
  std::unique_ptr<SaveCheck> nextSaveCheck_;  // saved again meanwhile: the one that counts
  std::shared_ptr<char> life_ = std::make_shared<char>();  // posted work checks it (the context may be gone)

  ui::ActionRegistry actions_;
  ui::Keymap keymap_;
  struct ViewAction {
    std::string id;
    std::function<void()> handler;
    std::function<bool()> enabled;
  };
  std::vector<ViewAction> viewActions_;  // filled in the constructor only: indices are stable
  std::vector<std::string> scopes_;  // interned in this order (stable ScopeIds across applyKeymap)

  uint32_t nextObserver_ = 1;
  std::vector<std::pair<uint32_t, std::function<void(std::vector<doc::TrackId>&)>>> circuitsShown_;  // AF.2
  struct LiveShown {
    doc::DeviceId device;
    double since = 0.0, last = 0.0;  // MetaFace::clockNow
  };
  std::vector<LiveShown> liveShown_;  // CP.13a: those not gone
  void forgetGone(double now);
  int notifyDepth_ = 0;
  std::vector<std::pair<uint32_t, std::function<void(uint32_t)>>> observers_;
  std::optional<std::vector<doc::TrackId>> listening_;  // VS.19
  std::vector<doc::TrackId> selectedTracks_;            // VS.33
  std::vector<ViewSteps*> viewSteps_;                   // VS.32
  std::deque<std::function<void()>> waitingEdits_;      // BR25: applyFromBackground
  Subscription waitingSub_;                             // ... while some wait: the ends of gestures
  std::shared_ptr<doc::CablePlans> cablePlans_;  // VS.27: cablePlan (null: nobody asked with this library)
  bool backgroundEdits_ = false;
  std::shared_ptr<const doc::LoweredProject> viewLowering_;  // VS.27: … of viewLoweringOf_
  doc::Snapshot viewLoweringOf_;
  uint64_t viewLoweringAt_ = 0;  // structuralRevision() then
  struct KeptEqs;                           // VS.27: trackEqs, of two snapshots
  mutable std::shared_ptr<KeptEqs> eqs_;
  FreeBlockShower freeBlockShower_;                     // BR25.E
};

}  // namespace pq::views
