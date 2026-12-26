#pragma once

// SHELVED VIEWS (SV.1, 2026-12-24, the user's decision; OPT K, 2026-12-26: the last two). They are switched off in the app; their
// code stays because the user may want them back:
//
//   deviceView   the Device view: the selected track's device chain at the bottom of the window (DeviceChainView in
//                ShellSlot::DeviceDetail, the free-device rack over it, the cable layer between its jacks and knobs, the
//                status bar's Device button, Shift+Tab, the circuit mode "In device"). The circuit view replaces it.
//   mixerView    the mixer that covers the arrangement (MixerView in ShellSlot::Mixer: Shift+X, Ctrl+Alt+M). Its strips are
//                NOT shelved: the track headers and the Visualizer's mixer are made of them, on the shell's one
//                MixerController (ViewContext::mixer), which reads their meters with or without the view.
//   drumMachine  the module Drum Machine and the note device Drum Sequencer: in no menu, picker, search or browser list
//                (doc::moduleInfos and doc::noteDeviceTypes leave them out, doc::shelvedModuleInfos and
//                doc::shelvedNoteDeviceTypes have them). A song that has one opens, shows and plays it as ever. The Drum
//                Sampler is NOT shelved (the Live import makes it of a Drum Rack).
//   classicLayout  the circuit's Classic layout (the selected tracks as strips): the switch Classic | Islands and its menu
//                are gone and the settings file cannot ask for it (loadViewPrefs), so the app shows Islands. A view made
//                without settings, as most tests have it, still lays out strips.
//
// While a view is shelved nothing opens it: no key, no menu entry, no button, no row of the hotkey sheet, no action.
//
// For agents: leave all four out of new features, tests, goldens, audits and tickets. Keep their code compiling. What
// they SHARE with the rest (panels, racks, groups, faces, wires, strips) counts as before; a test that needs one of the
// views to reach shared code says ctx.setShelved(kNothingShelved) before Shell::create. Tests of the views themselves
// are in the suite "shelved", which no tier runs (by hand: pq_tests_views --test-suite=shelved; the Drum Sequencer's are in
// pq_tests_note_stage and pq_tests_playback too).
//
// To bring one back: its default below to false (drumMachine: also kShelvedModules in modules.cpp and kShelvedNoteDevices in
// note_devices.cpp to 0); then its tests out of the suite "shelved" (or the suite into the default tier,
// cmake/PqModule.cmake) and the notes in CLAUDE.md, docs/ARCHITECTURE.md and docs/HOTKEYS.md.

#include <string_view>

namespace pq::views {

struct ShelvedViews {
  bool deviceView = true;
  bool mixerView = true;
  bool drumMachine = true;
  bool classicLayout = true;
  friend bool operator==(const ShelvedViews&, const ShelvedViews&) = default;
};

inline constexpr ShelvedViews kNothingShelved{false, false, false, false};

// The action does nothing but show a view that is shelved: it gets no key (ViewContext::applyKeymap) and no row in the hotkey
// sheet. (The device.* actions act inside the Device view, by the scope "devices" that only it has.)
constexpr bool opensShelvedView(const ShelvedViews& s, std::string_view action) noexcept {
  return (s.deviceView && action == "view.toggleClipDevice") || (s.mixerView && action == "view.toggleMixer");
}

}  // namespace pq::views
