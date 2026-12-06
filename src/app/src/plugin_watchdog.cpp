#include "pq/app/plugin_watchdog.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string_view>

#include "pq/plugins/instance.h"

namespace pq::app {

namespace {

thread_local const std::function<bool()>* tStillBusy = nullptr;  // lint-static-ok: the watchdog thread's dialog

BOOL CALLBACK endBox(HWND h, LPARAM) {
  wchar_t cls[16] = {};
  GetClassNameW(h, cls, 16);
  if (std::wstring_view(cls) == L"#32770") EndDialog(h, IDNO);
  return TRUE;
}

VOID CALLBACK checkBusy(HWND, UINT, UINT_PTR, DWORD) {
  if (tStillBusy != nullptr && !(*tStillBusy)()) EnumThreadWindows(GetCurrentThreadId(), &endBox, 0);
}

std::wstring wide(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

// The default question: a message box on this (the watchdog's) thread, closed by itself when the call returns.
bool askBox(const PluginWatchdog::Hang& h, const std::function<bool()>& stillBusy) {
  const std::string text = h.plugin + " is not responding: it has held pqdaw for " + std::to_string(static_cast<int>(h.seconds)) +
                           " s (" + h.what + ").\n\nQuit pqdaw now? Changes since the last autosave are lost.\n\nNo: keep waiting (this "
                           "closes by itself when the plugin answers).";
  tStillBusy = &stillBusy;
  const UINT_PTR timer = SetTimer(nullptr, 0, 250, &checkBusy);
  const int r = MessageBoxW(nullptr, wide(text).c_str(), L"pqdaw: a plugin is not responding",
                            MB_YESNO | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND | MB_DEFBUTTON2);
  KillTimer(nullptr, timer);
  tStillBusy = nullptr;
  return r == IDYES;
}

}  // namespace

PluginWatchdog::PluginWatchdog(Config c) : cfg_(std::move(c)) {
  wake_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  thread_ = std::thread([this] { run(); });
}

PluginWatchdog::~PluginWatchdog() {
  stop_.store(true, std::memory_order_release);
  if (wake_ != nullptr) SetEvent(static_cast<HANDLE>(wake_));
  if (thread_.joinable()) thread_.join();
  if (wake_ != nullptr) CloseHandle(static_cast<HANDLE>(wake_));
}

void PluginWatchdog::run() {
  uint64_t asked = 0;          // the call (its start) asked about
  double askAgainAt = 0.0;     // ... again when the UI thread has been stuck this long (the user chose to wait)
  uint64_t stuckCall = 0;      // the call during which the UI thread was last found not taking messages
  uint64_t stuckSince = 0;     // ... since then (steady ns; 0: it answered the last probe)
  const DWORD pollMs = static_cast<DWORD>(std::max(1.0, cfg_.pollSeconds * 1000.0));
  while (!stop_.load(std::memory_order_acquire)) {
    WaitForSingleObject(static_cast<HANDLE>(wake_), pollMs);
    if (stop_.load(std::memory_order_acquire)) break;
    const plugins::PluginInstance::BusyCall b = plugins::PluginInstance::editorCallBusy();
    if (b.startedNs == 0) {
      stuckSince = 0;
      continue;
    }
    // Does the UI thread take messages (a plugin's own modal loop does: not a hang)? Without a window: the call's age.
    const uint64_t now = plugins::PluginInstance::steadyNowNs();
    if (b.startedNs != stuckCall) {
      stuckCall = b.startedNs;
      stuckSince = 0;
    }
    if (cfg_.window != nullptr) {
      DWORD_PTR r = 0;
      const bool answered = SendMessageTimeoutW(static_cast<HWND>(cfg_.window), WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT,
                                                kProbeMs, &r) != 0;
      if (answered) {
        stuckSince = 0;
        continue;
      }
      if (stuckSince == 0) stuckSince = std::max(b.startedNs, now - static_cast<uint64_t>(kProbeMs) * 1'000'000ull);
    } else {
      stuckSince = b.startedNs;
    }
    const double secs = static_cast<double>(plugins::PluginInstance::steadyNowNs() - stuckSince) * 1e-9;
    // BR.S: a call known to be slow (openEditor, a plugin's load) gets its patience times the limit.
    if (secs < (b.startedNs == asked ? askAgainAt : cfg_.limit * static_cast<double>(std::max<uint8_t>(b.patience, 1)))) continue;
    if (b.startedNs != asked) hangs_.fetch_add(1, std::memory_order_acq_rel);
    asked = b.startedNs;
    askAgainAt = secs + kAskAgainSeconds;
    const uint64_t start = b.startedNs;
    std::fprintf(stderr, "pqdaw: %s is not responding (%s, the UI thread stuck for %.1f s)\n", b.plugin, b.what, secs);
    const std::function<bool()> stillBusy = [start] { return plugins::PluginInstance::editorCallBusy().startedNs == start; };
    bool quit = quitting_.load(std::memory_order_acquire);
    if (!quit) {
      const Hang h{b.plugin, b.what, secs};
      quit = cfg_.ask ? cfg_.ask(h, stillBusy) : askBox(h, stillBusy);
      askAgainAt = static_cast<double>(plugins::PluginInstance::steadyNowNs() - stuckSince) * 1e-9 + kAskAgainSeconds;
    }
    if (quit) {
      // BR.S (audit finding 6): only now is the call a hang (its editor abandoned if it ever returns and the process is
      // still there: tests). A call the user waits for that then finishes is a slow success: nothing is abandoned.
      plugins::PluginInstance::markEditorCallHung(start);
      std::fflush(stderr);
      if (cfg_.quit) cfg_.quit();
      else TerminateProcess(GetCurrentProcess(), 0x50Bu);
    }
  }
}

}  // namespace pq::app
