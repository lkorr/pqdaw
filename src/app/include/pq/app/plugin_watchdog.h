#pragma once

// PB.6: the app can always be closed, whatever a plugin's editor does on the UI thread. A thread of its own watches
// the editor call running there (plugins::PluginInstance::editorCallBusy: the guard publishes which plugin holds the
// UI thread and since when) and whether the UI thread still takes messages meanwhile (SendMessageTimeout WM_NULL to
// `window`: a plugin's own modal dialog or menu pumps them, a slow call that finishes is short). The UI thread stuck
// inside the call for `limit` seconds (× the call's patience, BR.S: openEditor 4 ×, a plugin's load 6 ×) is a hang: the
// watchdog asks the user, from its own thread (the UI thread is the one stuck), whether to quit now (`ask`; default: a
// message box "<plugin> is not responding … Quit pqdaw now?", closed by itself when the call returns). Quitting ends the
// process (`quit`; default TerminateProcess: the UI thread cannot run a clean shutdown; the autosave is what is kept);
// the call is marked first (its editor abandoned if it returns after all with the process still there: the guard,
// EditorHost detaches it). While the app is quitting (setQuitting: the user already asked to quit) a hang ends the
// process without asking. BR.S (audit finding 6): a call the user chose to wait for that then returns is a slow
// success: nothing is marked, its editor stays (asked again every kAskAgainSeconds while it lasts).
//
// The thread wakes every `pollSeconds` (a WaitForSingleObject with a timeout; nothing on the audio threads).

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

namespace pq::app {

class PluginWatchdog {
public:
  struct Hang {
    std::string plugin;  // its name
    std::string what;    // the call ("setEditorSize", "input", …)
    double seconds = 0;  // how long it has been running
  };
  struct Config {
    double limit = 5.0;         // seconds the UI thread is stuck inside one editor call (Windows' own "not responding": 5 s)
    double pollSeconds = 0.25;
    void* window = nullptr;     // HWND of the UI thread, probed (null: the call's age alone decides)
    // On the watchdog thread while the hang lasts: true = quit now. Unset: the message box. `stillBusy` tells whether
    // the call is still running (a dialog closes itself when it returns).
    std::function<bool(const Hang&, const std::function<bool()>& stillBusy)> ask;
    std::function<void()> quit;  // unset: TerminateProcess(GetCurrentProcess(), 0x50Bu)
  };
  explicit PluginWatchdog(Config c);
  ~PluginWatchdog();
  PluginWatchdog(const PluginWatchdog&) = delete;
  PluginWatchdog& operator=(const PluginWatchdog&) = delete;

  // Any thread: the app is shutting down (a hang now ends the process without asking).
  void setQuitting(bool on) noexcept { quitting_.store(on, std::memory_order_release); }
  uint64_t hangsSeen() const noexcept { return hangs_.load(std::memory_order_acquire); }
  static constexpr double kAskAgainSeconds = 10.0;
  static constexpr unsigned kProbeMs = 100;  // a probe unanswered this long: the UI thread is not taking messages  // the user chose to wait: asked again this much later

private:
  void run();
  Config cfg_;
  std::atomic<bool> quitting_{false};
  std::atomic<bool> stop_{false};
  std::atomic<uint64_t> hangs_{0};
  void* wake_ = nullptr;  // an event (stop)
  std::thread thread_;
};

}  // namespace pq::app
