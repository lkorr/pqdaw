// pq_test_crash / pq_test_hang (VP.3): plugins that take their loader down — the scanner's child must die (or be
// killed) instead of the app. PQ_CRASH_VST3: GetPluginFactory writes through a null pointer. PQ_CRASH_CLAP:
// clap_entry.init does. PQ_HANG_CLAP: clap_entry.init never returns.

#include <windows.h>

#include <cstdint>

namespace {
void crashNow() {
  volatile int* p = nullptr;
  *p = 1;
}
}  // namespace

#ifdef PQ_CRASH_VST3
extern "C" __declspec(dllexport) void* __stdcall GetPluginFactory() {
  crashNow();
  return nullptr;
}
#endif

#if defined(PQ_CRASH_CLAP) || defined(PQ_HANG_CLAP)
#include <clap/clap.h>
extern "C" __declspec(dllexport) const clap_plugin_entry_t clap_entry = {
    CLAP_VERSION_INIT,
    [](const char*) -> bool {
#ifdef PQ_HANG_CLAP
      for (;;) Sleep(1000);
#else
      crashNow();
      return false;
#endif
    },
    [] {}, [](const char*) -> const void* { return nullptr; }};
#endif
