// Shared main for every test executable. Installs an allocation-trap handler (pq/core/alloc_trap.h) that
// turns a heap allocation/free inside an RtScope into a failure of the running test case, instead of the
// app's default abort, so the rest of the suite still runs and reports.
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <map>
#include <string>
#include <system_error>

#include <windows.h>

#include "pq/core/alloc_fill.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/parallel_test.h"

namespace {

void failRunningTest(const pq::alloc_trap::Violation& v) noexcept {
  char msg[1024];
  pq::alloc_trap::describe(v, msg, sizeof msg);
  FAIL_CHECK(msg);
}

// --pq-shard=<k>/<n> (cmake/PqModule.cmake, T0.x-buildspeed2): keep only this process's share of the registered
// test cases, so CTest can run n processes of one executable in parallel. Within each doctest test suite, the
// cases are taken in doctest's registration order (a std::set, the same in every process of one binary) and dealt
// out round-robin: case i of a suite runs in shard i % n. Every case runs in exactly one shard of each entry, and
// the suite filters on the command line (--test-suite=slow, --test-suite-exclude=...) still apply afterwards.
void keepShard(int argc, char** argv) {
  int k = 0, n = 1;
  for (int i = 1; i < argc; ++i)
    if (std::strncmp(argv[i], "--pq-shard=", 11) == 0 && std::sscanf(argv[i] + 11, "%d/%d", &k, &n) != 2) n = 1;
  if (n <= 1 || k < 0 || k >= n) return;
  auto& tests = doctest::detail::getRegisteredTests();
  std::map<std::string, int> seen;
  for (auto it = tests.begin(); it != tests.end();) {
    const int i = seen[it->m_test_suite ? it->m_test_suite : ""]++;
    it = (i % n == k) ? std::next(it) : tests.erase(it);
  }
}

// One temporary directory per test process (%TEMP%\pq_test_<pid>), set as TMP/TEMP before any test runs and
// removed afterwards: many tests use fixed names under the temp directory, and CTest runs the shards of one
// executable (and other worktrees' suites) at the same time.
// With it %LOCALAPPDATA% and %APPDATA%: the user's folders of unsaved songs, caches and settings are not the tests' to
// read, write or sweep (2026-12-24: playback tests left sessions in the user's pqdaw/Unsaved). Empty: it failed, and main
// runs no test.
std::filesystem::path isolateTempDir() {
  wchar_t base[MAX_PATH + 1];
  const DWORD len = GetTempPathW(MAX_PATH + 1, base);
  if (len == 0 || len > MAX_PATH) return {};
  std::filesystem::path dir = std::filesystem::path(base) / (L"pq_test_" + std::to_wstring(GetCurrentProcessId()));
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  if (!std::filesystem::create_directories(dir, ec) || ec) return {};
  SetEnvironmentVariableW(L"TMP", dir.c_str());
  SetEnvironmentVariableW(L"TEMP", dir.c_str());
  _wputenv_s(L"TMP", dir.c_str());
  _wputenv_s(L"TEMP", dir.c_str());
  for (const wchar_t* name : {L"LOCALAPPDATA", L"APPDATA"}) {
    const std::filesystem::path own = dir / L"appdata" / name;
    std::filesystem::create_directories(own, ec);
    if (ec) return {};
    SetEnvironmentVariableW(name, own.c_str());
    _wputenv_s(name, own.c_str());
  }
  return dir;
}

}  // namespace

TEST_CASE("the user's app data is out of reach of this test executable") {
  const std::filesystem::path temp = std::filesystem::temp_directory_path();
  for (const wchar_t* name : {L"LOCALAPPDATA", L"APPDATA"}) {
    wchar_t dir[MAX_PATH] = {};
    REQUIRE(GetEnvironmentVariableW(name, dir, MAX_PATH) > 0);
    const std::filesystem::path in = std::filesystem::path(dir).lexically_relative(temp);
    CHECK_FALSE(in.empty());
    CHECK(in.begin()->native() != L"..");
  }
}

TEST_CASE("alloc trap is linked into this test executable") {
  CHECK(pq::alloc_trap::installed());
  CHECK(pq::alloc_trap::callsTrapped());  // SW.B4: the lock / wait / syscall hooks (pq_sys_trap)
}

int main(int argc, char** argv) {
  pq::alloc_trap::setHandler(&failRunningTest);
  // AQ.22: a use after free fails where it happens, in every run (pq/core/alloc_fill.h).
  const auto env = [](const char* name, bool byDefault) {
    const char* v = std::getenv(name);
    return v == nullptr || *v == '\0' ? byDefault : *v != '0';
  };
  pq::alloc_trap::fillFreed(env("PQ_FILL_FREED", true));
  pq::alloc_trap::fillNew(env("PQ_FILL_NEW", false));
  // MT.5 (ARCHITECTURE "2. Threads", the integration contract 6): every engine render of every test runs on a
  // 2-thread chaos pool at parallel threshold 0, so each test's own checks are an oracle of the parallel path.
  // MT.6: the random ready order everywhere; the injected delays (which widen race windows, and cost wall time: views
  // 14 → 78 s) only in the executables whose tests render the engine itself (PQ_TEST_CHAOS_DELAY_US,
  // tests/CMakeLists.txt: engine, project, timeline, playback).
#ifndef PQ_TEST_CHAOS_DELAY_US
#define PQ_TEST_CHAOS_DELAY_US 0
#endif
  // PQ_TEST_CHAOS_DELAY_US in the environment replaces it for one run (0: none; to hunt a race, more).
  const char* delay = std::getenv("PQ_TEST_CHAOS_DELAY_US");
  static const pq::ParallelTestDefault kParallel{
      2u, delay != nullptr && *delay != '\0' ? static_cast<uint32_t>(std::strtoul(delay, nullptr, 10)) : static_cast<uint32_t>(PQ_TEST_CHAOS_DELAY_US)};
  pq::setParallelTestDefault(&kParallel);
  const std::filesystem::path tempDir = isolateTempDir();
  if (tempDir.empty()) {
    std::fprintf(stderr, "no temporary folder for this test process: nothing was run (the tests would use the user's app data)\n");
    return 1;
  }
  // The pictures of one process share a Vulkan device (pq/ui/gpu.h, GpuContext::create). PQ_VK_SHARE_DEVICE=0 in the
  // environment gives each its own again, as in the app.
  if (std::getenv("PQ_VK_SHARE_DEVICE") == nullptr) _putenv_s("PQ_VK_SHARE_DEVICE", "1");
  keepShard(argc, argv);
  doctest::Context context;
  // File names without directories in reports: with the shared compiler cache (cmake/PqCompilerCache.cmake)
  // an object may come from another worktree, and its __FILE__ would name that worktree's copy.
  context.setOption("no-path-filenames", true);
  context.applyCommandLine(argc, argv);
  const int result = context.run();
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  return result;
}
