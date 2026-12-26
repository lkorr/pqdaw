#pragma once

// Plugin scanning (VP.3, docs/plans/VP.md D3 "Scanner"). Each plugin file is opened in a child process
// (`pqdaw --scan-plugin <path> --out <file>`), so a plugin that crashes or hangs while loading marks its file failed
// and never takes the app down. Results are cached keyed by (path, size, mtime): a rescan only starts children for
// new or changed files. Not RT-safe; the app runs scan() on a background thread (ScanService).
// PB.1: before a child is started the parent reads the binary's header: only a Windows x64 PE reaches a child; Linux /
// macOS / 32-bit / ARM builds are Skipped (not failures), a bundle without its binary fails as "empty bundle" — no child
// for either. A .vst3 folder holding a nested .vst3 bundle instead of Contents (dearVR) is entered.

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "pq/core/result.h"
#include "pq/plugins/descriptor.h"

namespace pq::plugins {

// ---- the child side ------------------------------------------------------------------------------------------------

// Opens `path` (a .vst3 bundle / file or a .clap file) in this process and describes every plugin class in it
// (instantiates each to read its buses, params, editor, note-expression support, latency and tail). Only ever called
// in the scanner child: the plugin may crash.
Result<std::vector<PluginDescriptor>> describeFile(const std::string& path);

// The child's whole job: silent crash handling (no WER dialog, no abort message), describeFile, write the result
// JSON ({"ok":true,"plugins":[…]} or {"ok":false,"error":"…"}) to `outFile`. Returns the process exit code:
// 0 described, 1 the file could not be loaded (the JSON says why). A crash ends the process with its exception code.
int scanChildMain(const std::string& path, const std::string& outFile);

// ---- the parent side -----------------------------------------------------------------------------------------------

// Skipped (PB.1): not a Windows x64 build (Linux / macOS / 32-bit / ARM), never loaded; not shown as an error.
enum class ScanStatus : uint8_t { Ok, Failed, TimedOut, Skipped };

struct ScanEntry {
  std::string path;   // the file or .vst3 bundle, UTF-8
  uint64_t size = 0;  // of the binary (a bundle's Contents/x86_64-win/<name>.vst3)
  uint64_t mtime = 0; // FILETIME of the binary
  ScanStatus status = ScanStatus::Ok;
  std::string reason; // why it failed / was skipped, in plain words ("32-bit build", "missing DLL …", "empty bundle …")
  std::vector<PluginDescriptor> plugins;
};

struct ScanConfig {
  std::string childExe;          // pqdaw.exe (the app passes its own path)
  std::string cacheFile;         // "" = defaultCacheFile()
  std::vector<std::string> folders;  // "" = defaultScanFolders() + the user's folders
  uint32_t timeoutMs = 20000;    // per file
  uint32_t maxParallel = 4;      // children at once
  bool rescanFailed = false;     // Rescan: retry files cached as failed / timed out
  std::vector<std::string> retry;  // VP.7: files scanned again even when cached (Preferences → Plugins "Retry")
  // AU.2: set (any thread) to end the scan early: no further file is started, running children are terminated, and the
  // files not finished are neither in the result nor in the cache (they are scanned at the next start). Null: none.
  const std::atomic<bool>* cancel = nullptr;
};

struct ScanStats {
  uint32_t files = 0;             // plugin files found
  uint32_t childrenLaunched = 0;  // child processes started (the rest came from the cache or the header check)
  uint32_t failed = 0;            // Failed + TimedOut
  uint32_t skipped = 0;           // PB.1: Skipped
};

struct ScanResult {
  std::vector<ScanEntry> entries;  // sorted by path
  ScanStats stats;
  std::string cacheError;          // the cache could not be written (the scan itself is still valid)
};

// %LOCALAPPDATA%\pqdaw\plugins\cache.json
std::string defaultCacheFile();
// %CommonProgramFiles%\VST3, %CommonProgramFiles%\CLAP, %LOCALAPPDATA%\Programs\Common\CLAP (existing ones only).
std::vector<std::string> defaultScanFolders();

// Every .vst3 bundle / file and .clap file under the folders (recursive; a bundle is not entered, except a .vst3 folder
// without Contents/x86_64-win/<name>.vst3 that holds a nested .vst3 bundle: the inner one is listed), sorted, unique.
std::vector<std::string> findPluginFiles(const std::vector<std::string>& folders);

// Scans the folders (cache first, children for the rest), writes the cache and returns everything. Blocking.
// `progress` (optional) is called after each file with (done, total), from the calling thread.
ScanResult scan(const ScanConfig& cfg, const std::function<void(uint32_t, uint32_t)>& progress = {});

// Scans one file in a child process now (no cache, no header check: scan() does that first). `cancel` (AU.2, optional):
// when it is set the child is terminated and the entry comes back Failed ("scan cancelled").
ScanEntry scanFileInChild(const std::string& childExe, const std::string& path, uint32_t timeoutMs,
                          const std::atomic<bool>* cancel = nullptr);

// Cache file I/O (the parent; also for tests).
std::vector<ScanEntry> loadCache(const std::string& file);
Status saveCache(const std::string& file, const std::vector<ScanEntry>& entries);
// VP.6: the per-plugin "always in a window" flag (PluginDescriptor::windowEditor) in the cache ("" = the default
// file), by descriptor key ("<format>:<uid>"). Not RT-safe (reads / writes the file).
Status setWindowEditor(const std::string& cacheFile, const std::string& key, bool on);
bool windowEditorFlag(const std::string& cacheFile, const std::string& key);

// scan() on a background thread (the app starts one at startup and on Rescan). Main thread API.
class ScanService {
public:
  ScanService() = default;
  ~ScanService();  // cancels the running scan (AU.2: a quit does not wait for it) and joins
  ScanService(const ScanService&) = delete;
  ScanService& operator=(const ScanService&) = delete;

  // No-op while one runs (false). VP.7: `finished` (optional) is called on the scan's thread once takeResult() has it.
  bool start(ScanConfig cfg, std::function<void()> finished = {});
  bool running() const noexcept { return running_.load(std::memory_order_acquire); }
  void wait();
  // AU.2: ends the running scan early (ScanConfig::cancel); `finished` is still called. Any thread.
  void cancel() noexcept { cancel_.store(true, std::memory_order_release); }
  // The last finished result, handed over: with some hundred plugins it is tens of MB, wanted once. Empty before the
  // first and once taken.
  ScanResult takeResult();
  uint32_t done() const noexcept { return done_.load(std::memory_order_relaxed); }
  uint32_t total() const noexcept { return total_.load(std::memory_order_relaxed); }

private:
  std::thread thread_;
  std::atomic<bool> running_{false};
  std::atomic<bool> cancel_{false};
  std::atomic<uint32_t> done_{0}, total_{0};
  std::mutex mutex_;
  ScanResult result_;
};

}  // namespace pq::plugins
