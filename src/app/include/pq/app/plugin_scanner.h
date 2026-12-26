#pragma once

// The app's plugin scan (VP.7; docs/plans/VP.md VP.7): plugins::ScanService (a child process per new or changed file,
// the cache) behind views::PluginScanPort (Preferences → Plugins) and the views' plugin catalog (the browser's Plugins
// category, the Device view's + menu).
//
//   folders   the standard ones (plugins::defaultScanFolders) and the user's (the settings file's "plugins.folders":
//             loadPluginFolders / savePluginFolders); setFolders saves them, Rescan scans with them.
//   catalog   the Ok plugins of the last FINISHED scan (a rescan keeps listing them until it finishes), as doc refs;
//             built once per finished scan.
//   finished  Config::onFinished runs on the scan's thread when a scan finished (the shell posts it to the UI thread:
//             ViewContext::pluginCatalogChanged).
//   retry     one file again: a scan with ScanConfig::retry = {that file} (the others from the cache).
//   flags     "Always in a Window" (plugins::setWindowEditor in the cache file; kept in the shown state at once; one set
//             while a scan runs is written after it, which rewrites the cache).
//             BR.S: the flags (and whether a plugin has an editor at all) are ANSWERED FROM MEMORY (windowEditor /
//             hasEditor: the last finished scan's descriptors and the flags set since): the UI thread never parses the
//             cache file (12.6 MB on the dev machine: 0.75 – 1.6 s a query, measured, and the editor host asked twice
//             per opened editor). A flag set is written to the cache by a writer thread, not by the caller. Before the
//             first scan finished nothing is known: no plugin is "always in a window" (a node that then draws nothing
//             sets its flag again: EditorHost's probe).
//
// Main thread, except onFinished.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "pq/document/model.h"
#include "pq/plugins/scanner.h"
#include "pq/views/prefs/plugin_prefs.h"

namespace pq::app {

// The plugins of a scan as doc refs: one copy of each plugin per format (PB.2; plugins::groupCopies: the first one found).
std::vector<doc::PluginRef> catalogOf(const std::vector<plugins::PluginDescriptor>& found);
// … of the last scan, as its cache file has it ("" = plugins::defaultCacheFile()): nothing is scanned (SS.2's helper).
struct CachedPlugins {
  std::vector<doc::PluginRef> catalog;
  std::set<std::string> inNodes;  // the keys of those whose editor can be shown in a node
};
CachedPlugins cachedPlugins(const std::string& cacheFile = {});

class PluginScanner final : public views::PluginScanPort {
public:
  struct Config {
    std::string childExe;                  // pqdaw.exe (or the tests' scan child)
    std::string cacheFile;                 // "" = plugins::defaultCacheFile()
    std::string settingsFile;              // where the user's folders are kept ("" = not kept: tests)
    std::vector<std::string> defaultFolders;  // the standard folders (the app: plugins::defaultScanFolders())
    std::vector<std::string> folders;      // the user's at start (the app: loadPluginFolders)
    uint32_t timeoutMs = 20000;
    std::function<void()> onFinished;      // the scan's thread
  };
  explicit PluginScanner(Config c);
  ~PluginScanner() override;  // joins the scan

  // Starts a scan (the cache first; children for new / changed files). No-op while one runs.
  void start();
  void wait();  // until the running scan (if any) finished (tests)
  std::shared_ptr<const std::vector<doc::PluginRef>> catalog() const;

  // views::PluginScanPort
  uint64_t revision() override;
  views::PluginScanState state() override;
  bool scanning() override;
  void progress(uint32_t& done, uint32_t& total) override;
  void setFolders(std::vector<std::string> folders) override;
  void rescan() override;
  void retry(const std::string& path) override;
  void setWindowEditor(const std::string& key, bool on) override;

  // BR.S: from memory, never the cache file (header comment). `key`: "<format>:<uid>".
  bool windowEditor(const std::string& key) const;
  std::optional<bool> hasEditor(const std::string& key) const;  // nullopt: not known (no scan finished, not scanned)
  void waitWrites();  // until the flags set so far are in the cache file (tests)

private:
  void writeFlags();  // the writer thread's body: pendingFlags_ into the cache file
  void begin(std::vector<std::string> retry);
  void takeResult();  // after a scan: the shown state and the catalog (under mu_)
  Config cfg_;
  plugins::ScanService scan_;
  mutable std::mutex mu_;
  std::shared_ptr<const std::vector<doc::PluginRef>> catalog_;  // (replaced, never changed: views hold it)
  views::PluginScanState state_;
  std::vector<std::pair<std::string, bool>> pendingFlags_;  // set while a scan ran (it rewrites the cache at its end)
  struct Known {
    bool hasEditor = false, windowEditor = false;
  };
  std::map<std::string, Known> known_;          // BR.S: by key, from the last finished scan + the flags set since
  std::map<std::string, bool> flagsSet_;        // ... flags set before any scan finished (they win over its result)
  std::thread writer_;                          // BR.S: writes pendingFlags_ to the cache (no scan running)
  bool writing_ = false;                        // under mu_: the writer is draining pendingFlags_
  bool scanned_ = false;                        // under mu_: a scan finished (known_ describes the plugins)
  uint64_t rev_ = 1;
};

}  // namespace pq::app
