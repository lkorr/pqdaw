#pragma once

// SHELVED VIEWS (SV.1, 2026-12-24, the user's decision). Two views are switched off in the app; their code stays because
// the user may want them back:
//
//   deviceView   the Device view: the selected track's device chain at the bottom of the window (DeviceChainView in
//                ShellSlot::DeviceDetail, the free-device rack over it, the cable layer between its jacks and knobs, the
//                status bar's Device button, Shift+Tab, the circuit mode "In device"). The circuit view replaces it.
//   mixerView    the mixer that covers the arrangement (MixerView in ShellSlot::Mixer: Shift+X, Ctrl+Alt+M). Its strips are
//                NOT shelved: the track headers and the Visualizer's mixer are made of them, on the shell's one
//                MixerController (ViewContext::mixer), which reads their meters with or without the view.
//
// While a view is shelved nothing opens it: no key, no menu entry, no button, no row of the hotkey sheet, no action.
//
// For agents: leave the two views out of new features, tests, goldens, audits and tickets. Keep their code compiling. What
// they SHARE with the rest (panels, racks, groups, faces, wires, strips) counts as before; a test that needs one of the
// views to reach shared code says ctx.setShelved(kNothingShelved) before Shell::create. Tests of the views themselves
// are in the suite "shelved", which no tier runs (by hand: pq_tests_views --test-suite=shelved).
//
// To bring one back: its default below to false; then the suite "shelved" into the default tier again
// (cmake/PqModule.cmake) and the notes in CLAUDE.md, docs/ARCHITECTURE.md and docs/HOTKEYS.md.

#include <string_view>

namespace pq::views {

struct ShelvedViews {
  bool deviceView = true;
  bool mixerView = true;
  friend bool operator==(const ShelvedViews&, const ShelvedViews&) = default;
};

inline constexpr ShelvedViews kNothingShelved{false, false};

// The action does nothing but show a view that is shelved: it gets no key (ViewContext::applyKeymap) and no row in the hotkey
// sheet. (The device.* actions act inside the Device view, by the scope "devices" that only it has.)
constexpr bool opensShelvedView(const ShelvedViews& s, std::string_view action) noexcept {
  return (s.deviceView && action == "view.toggleClipDevice") || (s.mixerView && action == "view.toggleMixer");
}

}  // namespace pq::views
