#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "pq/app/cli.h"
#include "pq/app/commands.h"
#include "pq/app/song_picture_maker.h"
#include "pq/app/jit_cache.h"
#include "pq/app/startup.h"
#include "pq/engine/callback_stats.h"
#include "pq/plugins/scanner.h"

// PX.2 (X15): a stamp at the first C++ dynamic initializer (".CRT$XCC", before the libraries' and LLVM's ".CRT$XCU"
// ones), so the startup log splits "exe + DLL load, CRT start" from "static initialization" (up to main()).
#pragma warning(push)
#pragma warning(disable : 4074)  // initializers put in the compiler-reserved area: intended
#pragma init_seg(compiler)
#pragma warning(pop)

namespace {
struct FirstInitializer {
  double ms;
  FirstInitializer() noexcept : ms(pq::app::msSinceProcessCreation()) {}
};
const FirstInitializer gFirstInitializer;  // lint-static-ok: written once before main(), read once in main()

std::string utf8(const wchar_t* w) {
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  std::string s(size_t(n > 0 ? n - 1 : 0), '\0');
  if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  return s;
}
}  // namespace

int main(int argc, char** argv) {
  // VP.3: `pqdaw --scan-plugin <path> --out <file>` is the plugin scanner's child process (pq/plugins/scanner.h): it
  // loads one plugin file, which may crash or hang it, and nothing else of the app runs. Paths from the wide command
  // line (UTF-8), not argv's code page.
  if (argc == 5 && std::string_view(argv[1]) == "--scan-plugin" && std::string_view(argv[3]) == "--out") {
    int wargc = 0;
    wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv || wargc != 5) return 2;
    const int rc = pq::plugins::scanChildMain(utf8(wargv[2]), utf8(wargv[4]));
    LocalFree(wargv);
    return rc;
  }
  // SS.2: `pqdaw --song-pictures <look> <scale>` draws the songs of the songs folder for another pqdaw (song_picture_child.cpp).
  if (argc == 4 && std::string_view(argv[1]) == "--song-pictures") return pq::app::songPictureChildMain(argv[2], argv[3]);
  pq::app::markProcessStart();  // first-frame timing (T3.7)
  pq::app::markStartupPhaseAt("first static initializer (exe + DLLs loaded, CRT start)", gFirstInitializer.ms);
  pq::app::markStartupPhase("main() entered (static initialization done)");
  const std::vector<std::string_view> args(argv + 1, argv + argc);
  auto opts = pq::app::parseCli(args);
  pq::app::markStartupPhase("command line parsed");
  if (!opts) {
    std::fprintf(stderr, "pqdaw: %s\n\n%s", opts.error().message.c_str(), pq::app::usage().c_str());
    return 2;
  }
  // T1b.4: the modes that JIT-compile use the user's compile cache and the AOT seed next to the executable.
  using pq::app::Mode;
  if (opts->mode == Mode::Window || opts->mode == Mode::WindowSelfTest || opts->mode == Mode::Play || opts->mode == Mode::Render) {
    pq::engine::startTscCalibration();  // PX.2 (X4): its ≈ 31 ms sleep off the UI thread, done long before a stream opens
    pq::app::configureJitCache();
  }
  switch (opts->mode) {
    case Mode::Help: std::fputs(pq::app::usage().c_str(), stdout); return 0;
    case Mode::Screenshot: return pq::app::runScreenshot(*opts);
    case Mode::WindowSelfTest: return pq::app::runWindow(*opts, true);
    case Mode::Window: return pq::app::runWindow(*opts, false);
    case Mode::ListDevices: return pq::app::runListDevices(*opts);
    case Mode::Sine: return pq::app::runSine(*opts);
    case Mode::LatencyTest: return pq::app::runLatencyTest(*opts);
    case Mode::Play: return pq::app::runPlay(*opts);
    case Mode::AsioPanel: return pq::app::runAsioPanel(*opts);
    case Mode::Render: return pq::app::runRender(*opts);
    case Mode::JitAot: return pq::app::runJitAot(opts->outPath);
  }
  return 1;
}
