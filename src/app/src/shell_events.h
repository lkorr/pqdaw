#pragma once

// The window's own SDL user event (T3.7; TB.3: shared by ShellApp and ProjectTab): one event type, registered once, with
// a code. Since TB.3 what a project's services post carries the id of its tab in data2 (0: the app's own), so an event
// or a posted function that arrives after its tab was closed is dropped instead of reaching a project that is gone.

#include <SDL3/SDL.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace pq::app {

// SDL_UserEvent::code. (tab): carries a tab's id.
enum : int32_t {
  kDialogResult = 1, kIdleStart = 2, kIdleEnd = 3, kAudioChanged = 4,
  kRunOnUi = 5,      // (tab) data1: a std::function<void()>*
  kOsDrag = 6, kBugScript = 7,
  kSignalWake = 8,   // (tab) KB.3: ProjectLink::setSignalNotify (any thread) → ViewContext::signalWaking
  kMidiNotes = 9,    // (tab) TU.2b: ProjectLink::setMidiNoteNotify (the MIDI callback) → ProjectLink::drainMidiNotes
  kAutosave = 10,    // (tab) AS.1: the autosave policy's wake timer
  kPluginPump = 11,  // (tab) VP.4: a plugin's request (HostRequests waker) → ProjectLink::pumpPlugins
  kPluginPoll = 12,  // (tab) VP.4: the poll (50 ms while plugins exist, else 1 s): what an audio-thread request raised
  kEditorPump = 13,  // (tab) VP.6: the editor host's wake (a captured frame, a mode change: any thread) → EditorHost::pump
  kEditorTick = 14,  // (tab) VP.6: its short timer while a press is followed / a PrintWindow capture is shown
  kSleepPoll = 15,   // (tab) AF.5: a track waits for its render, is rendered or wakes → ProjectLink::pollSleep
  kCloseGone = 16    // SS.4: the view has come to rest on the song that was gone to → ShellApp::closeGone
};

inline void* tabTag(uint32_t tab) noexcept { return reinterpret_cast<void*>(static_cast<uintptr_t>(tab)); }
inline uint32_t tabOf(const SDL_UserEvent& e) noexcept { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(e.data2)); }

// Any thread. A payload that cannot be queued is freed here.
inline void pushUser(uint32_t type, int32_t code, void* data1 = nullptr, void* data2 = nullptr) {
  SDL_Event ev{};
  ev.type = type;
  ev.user.code = code;
  ev.user.data1 = data1;
  ev.user.data2 = data2;
  ev.user.timestamp = SDL_GetTicksNS();
  if (!SDL_PushEvent(&ev)) {
    if (code == kDialogResult) delete static_cast<std::string*>(data1);
    if (code == kRunOnUi) delete static_cast<std::function<void()>*>(data1);
  }
}

// Any thread: `fn` runs on the UI thread, unless tab `tab` (0: none) was closed before.
inline void postToUi(uint32_t type, uint32_t tab, std::function<void()> fn) {
  pushUser(type, kRunOnUi, new std::function<void()>(std::move(fn)), tabTag(tab));
}

// One shot: event `code` for tab `tab` after `seconds` (an SDL timer; its user pointer packs code, type and tab).
inline void startTimer(uint32_t type, int32_t code, double seconds, uint32_t tab = 0) {
  static_assert(sizeof(uintptr_t) == 8);
  const auto fire = [](void* user, SDL_TimerID, Uint32) -> Uint32 {
    const auto p = reinterpret_cast<uintptr_t>(user);
    pushUser(static_cast<uint32_t>(p >> 8), static_cast<int32_t>(p & 0xFF), nullptr, tabTag(static_cast<uint32_t>(p >> 40)));
    return 0;
  };
  // SDL's event types end at 0xFFFF (SDL_EVENT_LAST): bits 8 … 39 hold one, 24 bits are left for the tab.
  const uintptr_t packed = (static_cast<uintptr_t>(tab) << 40) | (static_cast<uintptr_t>(type) << 8) | static_cast<uintptr_t>(code);
  SDL_AddTimer(static_cast<Uint32>(seconds * 1000.0 + 0.5), fire, reinterpret_cast<void*>(packed));
}

}  // namespace pq::app
