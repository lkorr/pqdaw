// The content installed into the shell's slots. Each view adds one line here (and registers its actions in
// ctx.actions() from its installer, before the shell applies the keymap):
//   T3.8  installArrangement(shell);   → ShellSlot::TrackArea
//   T3.10 installMixer(shell);         → ShellSlot::Mixer
//   T3.11 installClipView(shell);      → ShellSlot::ClipDetail
//   T5.6  installAudioClipView(shell); → ShellSlot::ClipDetail (shown instead of the piano roll for audio clips)
//   T3.14 installMosWheel(shell);      → shell.overlay() (popover), the tuning.openMosWheel action
//   T3.18 installPreferences(shell);   → shell.overlay() (the preferences window), the app.preferences action
//   EX.2  installExportAudio(shell);   → shell.overlay() (the Export Audio window), the file.exportAudio action
//   T3.19 installTuningsPanel(shell);  → ShellSlot::Tunings (View > Tunings), the tuning.newMain action
//   T4.2  circuit::installCircuitViewer(shell); → shell.overlay() (the circuit viewer), the view.openPatch action
//   T4.1  installDeviceChain(shell);   → ShellSlot::DeviceDetail (the Device view), the device.* actions
//   T4.7  installWiring(shell);        → ShellSlot::Cables (the cables over the UI), view.cycleCables, wire.delete
//         both only while the Device view is not SHELVED (SV.1, pq/views/shelved.h); else installWithoutDeviceView
//   T4.13 installProjectPatch(shell);  → ShellSlot::Patch (the project patch view), view.togglePatch
//   T5.10 installBrowser(shell);       → ShellSlot::Browser (the browser panel), browser.search
//   VS.1  installVisualizer(shell);    → shell.overlay() (the Visualizer window), view.toggleVisualizer
//   HK.1  installHotkeySheet(shell);   → shell.overlay() (the hotkey sheet), view.hotkeys
// Until a view is installed its slot shows a placeholder: a background and, for the detail view, an empty-state line.

#include "pq/views/arrangement/arrangement.h"
#include "pq/views/audio_clip/audio_clip_view.h"
#include "pq/views/browser/browser_panel.h"
#include "pq/views/circuit/circuit_viewer.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/device_chain/wiring.h"
#include "pq/views/export/export_window.h"
#include "pq/views/mos_wheel/mos_wheel.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/piano_roll/clip_view.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/tunings/tunings_panel.h"
#include "pq/views/visualizer.h"
#include "shell_widgets.h"

namespace pq::views {

void installHotkeySheet(Shell& shell);  // hotkey_sheet.cpp

void installDefaultContent(Shell& shell) {
  installArrangement(shell);
  installMixer(shell);
  static_cast<shell::SlotHost&>(shell.slot(ShellSlot::ClipDetail)).setHint("No clip selected");
  installClipView(shell);
  installAudioClipView(shell);
  installMosWheel(shell);
  installPreferences(shell);
  installExportAudio(shell);  // EX.2
  installTuningsPanel(shell);
  circuit::installCircuitViewer(shell);
  if (shell.context().shelved().deviceView) {  // SV.1
    installWithoutDeviceView(shell);
  } else {
    installDeviceChain(shell);        // the selected track's chain
    installWiring(shell);             // the cables between its jacks and knobs
  }
  installProjectPatch(shell);         // after the mixer: each one's toggle hides the other
  installBrowser(shell);
  installMidiMapList(shell);  // MM.1
  installVisualizer(shell);   // VS.1
  installHotkeySheet(shell);  // HK.1
}

}  // namespace pq::views
