// HK.1: the hotkey sheet's table and its opening (hotkey_sheet.h). An entry's gesture names actions, `{action.id}`, and the
// window shows the key each has in the loaded keymap; a test fails when a key of the default keymap (outside the piano
// roll, whose own help lists its keys) is missing here. Mouse gestures are in the piano roll's help and docs/HOTKEYS.md.

#include "hotkey_sheet.h"

#include <algorithm>
#include <vector>

#include "pq/ui/overlay.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

namespace pq::views::shell {

namespace {

using roll::HelpEntry;
using roll::HelpSection;

constexpr HelpEntry kWindows[] = {
    {"{view.togglePatch}", "Circuit", ""},
    {"{view.trackCircuit}", "The selected track's circuit", ""},
    {"{tuning.openMosWheel}", "MOS wheel", "Edits the tuning of the open clip, or the project's when no clip is open."},
    {"{view.toggleTunings}", "Tunings panel", "The list of the project's main tunings."},
    {"{view.toggleVisualizer}", "Visualizer", ""},
    {"{view.toggleClipWindow}", "Clip editor window", "While an editor is set to Floating in Preferences."},
    {"{view.toggleDetail}", "Detail view", "The panel at the bottom."},
    {"{view.toggleClipDevice}", "Clip / Device", "Which of the two the detail view shows."},
    {"{view.toggleBrowser}", "Browser", ""},
    {"{browser.search}", "Search the browser", ""},
    {"{view.toggleMixer}", "Mixer", ""},
    {"{arrangement.openGroove}", "Groove", "In the arrangement."},
    {"{view.fillWindow}", "A window as large as the app, and back", "The window you clicked last: the circuit, a clip editor, the visualizer. A double click on its title does the same."},
    {"{view.toggleFullscreen}", "Full screen", ""},
    {"{view.menuBar}", "Menu bar", "Opens the File menu; the arrow keys go on from there."},
    {"{app.preferences}", "Preferences", ""},
    {"{view.hotkeys}", "This sheet", ""},
    {"[F12]", "Report a bug", ""},
};

constexpr HelpEntry kTransport[] = {
    {"{transport.playStop}", "Play / stop", ""},
    {"{transport.continue}", "Continue from where it stopped", ""},
    {"{transport.record}", "Record", ""},
    {"{transport.captureMidi}", "Capture MIDI", "Makes a clip of what you just played without recording."},
    {"{transport.panic}", "Panic", "Stops every sounding note."},
    {"{view.toggleFollow}", "Follow the playhead", ""},
};

constexpr HelpEntry kFile[] = {
    {"{file.new}", "New set", ""},
    {"{file.open}", "Open", ""},
    {"{file.save} / {file.saveAs}", "Save / save as", ""},
    {"{file.exportAudio}", "Export audio", ""},
    {"{file.nextTab} / {file.previousTab}", "Next / previous project tab", ""},
    {"{file.closeTab}", "Close the tab", ""},
    {"{edit.undo} / {edit.redo}", "Undo / redo", ""},
};

constexpr HelpEntry kClips[] = {
    {"{arrangement.transform}", "Transform menu", "For the notes of the selected MIDI clips."},
    {"{arrangement.transformRepeat}", "Last transform again", ""},
    {"{arrangement.clipMenu}", "Clip popup", "Shows or hides the selected audio clip's popup."},
    {"{arrangement.split}", "Split", ""},
    {"{arrangement.consolidate}", "Consolidate", ""},
    {"{arrangement.duplicate}", "Duplicate", ""},
    {"{arrangement.cut} / {arrangement.copy} / {arrangement.paste}", "Cut / copy / paste", ""},
    {"{arrangement.delete}", "Delete", ""},
    {"{arrangement.selectAll}", "Select all", ""},
    {"{arrangement.deselect}", "Deselect", ""},
    {"{arrangement.insertMidiClip}", "Insert MIDI clip", ""},
    {"{arrangement.loopSelection}", "Loop the selection", ""},
    {"{arrangement.reverse}", "Reverse", "The selected audio clips."},
    {"Ctrl+U / Ctrl+Shift+U", "Quantize audio / its settings", "In the sample window, after a click on the waveform."},
    {"{arrangement.toggleActive}", "Activate / deactivate", "The selected clips or tracks."},
    {"{arrangement.nudgeFineLeft} / {arrangement.nudgeFineRight}", "Nudge finely", ""},
    {"{arrangement.insertTime}", "Insert time", ""},
    {"{arrangement.duplicateTime}", "Duplicate time", ""},
    {"{arrangement.deleteTime}", "Delete time", ""},
};

constexpr HelpEntry kMoving[] = {
    {"{arrangement.zoomIn} / {arrangement.zoomOut}", "Zoom in / out", ""},
    {"{arrangement.zoomToSelection}", "Zoom to the selection", ""},
    {"{arrangement.zoomBack}", "Zoom back", ""},
    {"{arrangement.markerLeft} / {arrangement.markerRight}", "Move the insert marker", ""},
    {"{arrangement.extendLeft} / {arrangement.extendRight}", "Extend the selection", ""},
    {"{arrangement.markerHome} / {arrangement.markerEnd}", "To the start / end", ""},
    {"{arrangement.trackUp} / {arrangement.trackDown}", "Track above / below", "With automation points selected: moves their value."},
    {"{arrangement.pointsUpFine} / {arrangement.pointsDownFine}", "Move automation points finely", ""},
};

constexpr HelpEntry kCircuit[] = {
    {"[Q]", "One layer out", "Islands: from a track to its group, in the end to the whole song. A click on an island goes in."},
    {"[F]", "The whole song", ""},
    {"[Tab]", "Add a module at the pointer", ""},
};

constexpr HelpEntry kTracks[] = {
    {"{track.newMidi}", "New MIDI track", ""},
    {"{track.newAudio}", "New audio track", ""},
    {"{track.newReturn}", "New return track", ""},
    {"{track.solo}", "Solo the selected tracks", ""},
    {"{track.group} / {track.ungroup}", "Group / ungroup", ""},
    {"{arrangement.rename}", "Rename", ""},
    {"{arrangement.toggleAutomationMode}", "Automation mode", ""},
};

constexpr HelpEntry kGrid[] = {
    {"{edit.toggleDrawMode}", "Draw mode", ""},
    {"{grid.narrow} / {grid.widen}", "Finer / coarser grid", ""},
    {"{grid.toggleTriplet}", "Triplet grid", ""},
    {"{grid.toggleSnap}", "Snap to grid", ""},
    {"{grid.toggleFixed}", "Fixed grid", ""},
};

constexpr HelpEntry kRoll[] = {
    {"{pianoroll.transform}", "Transform menu", ""},
    {"{pianoroll.transformRepeat}", "Last transform again", ""},
    {"{pianoroll.stepUp} / {pianoroll.stepDown}", "Move the notes by a step", ""},
    {"{pianoroll.equaveUp} / {pianoroll.equaveDown}", "Move the notes by an octave (equave)", ""},
    {"{pianoroll.nudgeLeft} / {pianoroll.nudgeRight}", "Move the notes in time", ""},
    {"{pianoroll.shorten} / {pianoroll.lengthen}", "Shorten / lengthen", ""},
    {"{pianoroll.quantize}", "Quantize", ""},
    {"{pianoroll.duplicate}", "Duplicate", ""},
    {"{pianoroll.loopSelection}", "Loop the selection", ""},
    {"{pianoroll.toggleActive}", "Mute / unmute the notes", ""},
    {"{pianoroll.glide}", "Glide", ""},
    {"{pianoroll.tuneToJi}", "Tune to just intonation", "Again: back to the tuning."},
};

constexpr HelpEntry kDevices[] = {
    {"{device.selectPrev} / {device.selectNext}", "Previous / next device", ""},
    {"{device.extendPrev} / {device.extendNext}", "Extend the selection", ""},
    {"{device.selectFirst} / {device.selectLast}", "First / last device", ""},
    {"{device.chainUp} / {device.chainDown}", "Chain above / below", ""},
    {"{device.moveLeft} / {device.moveRight}", "Move the device", ""},
    {"{device.cut} / {device.copy} / {device.paste}", "Cut / copy / paste", ""},
    {"{device.duplicate}", "Duplicate", ""},
    {"{device.delete}", "Delete", ""},
    {"{device.toggleActive}", "Switch on / off", ""},
    {"{device.rename}", "Rename", ""},
    {"{device.group} / {device.ungroup}", "Group / ungroup", ""},
};

constexpr HelpEntry kMidiMap[] = {
    {"{mapping.toggleMidiMap}", "MIDI map", "Works everywhere."},
    {"{mapping.cancel}", "Leave MIDI map or learn", ""},
};

constexpr HelpSection kSections[] = {
    {"Windows", "While you type in a text field, Shift and a letter types the letter.", kWindows},
    {"Playing and recording", "", kTransport},
    {"File and undo", "", kFile},
    {"Arrangement: clips", "", kClips},
    {"Arrangement: moving", "", kMoving},
    {"Circuit", "While the pointer is over the circuit.", kCircuit},
    {"Tracks", "", kTracks},
    {"Grid and drawing", "", kGrid},
    {"Piano roll", "The most used ones. The ? button in the piano roll explains all of them, and its mouse gestures.", kRoll},
    {"MIDI map", "", kMidiMap},
    {"Devices", "While the Device view has the focus.", kDevices},
};

// SV.1 (pq/views/shelved.h): the table without what a shelved view's keys did.
struct Sheet {
  std::vector<HelpEntry> windows;
  std::vector<HelpSection> sections;
  roll::HelpDoc doc;

  explicit Sheet(const ShelvedViews& s) {
    for (const HelpEntry& e : kWindows)
      if (!opensShelvedView(s, e.gesture.substr(1, e.gesture.size() - 2))) windows.push_back(e);  // (these name one action each)
    for (const HelpSection& sec : kSections)
      if (!s.deviceView || sec.entries.data() != kDevices) sections.push_back(sec);
    sections[0].entries = windows;
    doc = {"hotkeys", "Hotkeys", "Close the sheet (Esc in it closes it too)",
           "The app's keys, as they are bound now. Click a section on the left to jump to it; the mouse wheel scrolls. The app "
           "works as usual while it is open. Drag the title to move it, an edge or corner to resize it.",
           sections};
  }
};

}  // namespace

const roll::HelpDoc& hotkeySheetDoc(const ShelvedViews& s) {
  static const Sheet kSheets[4] = {Sheet({false, false}), Sheet({false, true}), Sheet({true, false}), Sheet({true, true})};
  return kSheets[(s.deviceView ? 2 : 0) + (s.mixerView ? 1 : 0)].doc;
}

void toggleHotkeySheet(ui::Widget& from, ViewContext& ctx) {
  RollHelpView& v = ctx.hotkeySheetView();
  const ui::OverlayLayer* layer = ui::OverlayLayer::of(from);
  if (layer != nullptr && (v.w <= 0.0f || v.h <= 0.0f)) {  // the first time
    const float sc = layer->tree() != nullptr ? layer->tree()->scale() : 1.0f;
    const float w = static_cast<float>(layer->rect().w) / sc, h = static_cast<float>(layer->rect().h) / sc;
    constexpr float kMargin = 40.0f;
    v.w = std::max(roll::RollHelpWindow::kMinW, std::min(720.0f, w - 2.0f * kMargin));
    v.h = std::max(roll::RollHelpWindow::kMinH, std::min(640.0f, h - 2.0f * kMargin));
    v.x = std::max(0.0f, 0.5f * (w - v.w));
    v.y = std::max(0.0f, 0.5f * (h - v.h));
  }
  (void)roll::toggleRollHelp(from, ctx, from.rect(), {}, hotkeySheetDoc(ctx.shelved()), v);
}

}  // namespace pq::views::shell

namespace pq::views {

void installHotkeySheet(Shell& shell) {
  ViewContext& ctx = shell.context();
  // NV.2: any floating window, so the shell's.
  const auto window = [&shell] { return ui::FloatingWindow::current(shell.overlay()); };
  ctx.setViewAction("view.fillWindow", [window] {
    if (ui::FloatingWindow* w = window()) w->setFilled(!w->filled());
  }, [window] { return window() != nullptr; });
  ctx.setViewAction("view.hotkeys", [&shell, &ctx] { shell::toggleHotkeySheet(shell.overlay(), ctx); });
}

}  // namespace pq::views
