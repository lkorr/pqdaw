#pragma once

// Preferences → Plugins (VP.7; docs/plans/VP.md VP.7): the plain-data port between the Preferences window (views) and
// the app's plugin scan (app: pq/app/plugin_scanner.h over plugins::ScanService), like AudioPrefsPort for audio.
//
//   │ Plugins │ Folders                                                          │
//   │         │   ┌ C:\Program Files\Common Files\VST3   (default) ┐              │
//   │         │   │ D:\Plugins                                     │              │
//   │         │   └────────────────────────────────────────────────┘              │
//   │         │   [Add Folder…] [Remove]     [Rescan]  Scanning 3 / 41…           │
//   │         │ Failed                                                           │
//   │         │   pq_test_crash.clap   crashed (0xC0000005)          [Retry]      │
//   │         │ Plugins                                       Always in a Window │
//   │         │   pq_test_synth  CLAP                                 [ ]        │
//
// Folders: the standard ones (%CommonProgramFiles%\VST3, …\CLAP: shown, not removable) and the user's (saved by the
// app in its settings file; a change starts no scan — Rescan does). Rescan runs in the background (a child process per
// new or changed file; the window polls the progress at 2 Hz, nothing blocks). Failed / timed-out files list their
// reason; Retry scans that one file again (with the rest from the cache). The per-plugin "Always in a Window" flag
// (VP.6: its editor never goes into a node) is the scan cache's. When a scan finishes the app tells the views
// (ViewContext::pluginCatalogChanged: the browser's Plugins category and the + menu follow).
//
// UI thread only (the port's methods are UI-thread calls; the scan runs on its own thread).

#include <cstdint>
#include <string>
#include <vector>

namespace pq::views {

struct PluginScanFile {
  std::string path;
  bool timedOut = false;  // else it failed (crashed, refused to load, described nothing)
  std::string reason;
  bool operator==(const PluginScanFile&) const = default;
};

struct PluginScanPlugin {
  std::string key;     // "<format>:<uid>" (the scan cache's)
  std::string name, vendor;
  std::string format;  // "vst3" | "clap"
  bool hasEditor = false;
  bool windowEditor = false;  // "Always in a Window"
  bool operator==(const PluginScanPlugin&) const = default;
};

struct PluginScanState {
  std::vector<std::string> defaultFolders;  // scanned always
  std::vector<std::string> folders;         // the user's
  std::vector<PluginScanFile> failed;       // of the last finished scan, by path
  std::vector<PluginScanPlugin> plugins;    // of the last finished scan, by name
  bool operator==(const PluginScanState&) const = default;
};

class PluginScanPort {
public:
  virtual ~PluginScanPort() = default;
  // Bumps whenever state() changes (a scan finished, folders or flags changed): the window re-reads only then.
  virtual uint64_t revision() = 0;
  virtual PluginScanState state() = 0;
  virtual bool scanning() = 0;
  virtual void progress(uint32_t& done, uint32_t& total) = 0;
  virtual void setFolders(std::vector<std::string> folders) = 0;  // the user's (saved; no scan)
  virtual void rescan() = 0;                                        // no-op while one runs
  virtual void retry(const std::string& path) = 0;                  // that file again (no-op while a scan runs)
  virtual void setWindowEditor(const std::string& key, bool on) = 0;
};

// Tests and scenes: a scripted scan. rescan() / retry() finish at once unless `holdScans` (then finishScan() does).
class FakePluginScanPort final : public PluginScanPort {
public:
  PluginScanState current;
  uint64_t rev = 1;
  bool running = false, holdScans = false;
  uint32_t done = 0, total = 0;
  std::vector<std::string> rescans;  // "rescan" / the retried path, in order
  // What a finished scan reports for these files (a retry of one moves it from failed to ok when listed here).
  std::vector<std::string> fixedOnRetry;

  uint64_t revision() override { return rev; }
  PluginScanState state() override { return current; }
  bool scanning() override { return running; }
  void progress(uint32_t& d, uint32_t& t) override {
    d = done;
    t = total;
  }
  void setFolders(std::vector<std::string> f) override {
    current.folders = std::move(f);
    ++rev;
  }
  void rescan() override {
    if (running) return;
    rescans.emplace_back("rescan");
    start();
  }
  void retry(const std::string& path) override {
    if (running) return;
    rescans.push_back(path);
    for (const std::string& f : fixedOnRetry)
      if (f == path) std::erase_if(current.failed, [&](const PluginScanFile& x) { return x.path == path; });
    start();
  }
  void setWindowEditor(const std::string& key, bool on) override {
    for (PluginScanPlugin& p : current.plugins)
      if (p.key == key) p.windowEditor = on;
    ++rev;
  }
  void finishScan() {
    running = false;
    done = total;
    ++rev;
  }

private:
  void start() {
    running = true;
    done = 0;
    total = 4;
    if (!holdScans) finishScan();
  }
};

}  // namespace pq::views
