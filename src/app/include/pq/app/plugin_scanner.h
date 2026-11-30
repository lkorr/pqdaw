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
//
// Main thread, except onFinished.

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "pq/document/model.h"
#include "pq/plugins/scanner.h"
#include "pq/views/prefs/plugin_prefs.h"

namespace pq::app {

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
  std::vector<doc::PluginRef> catalog() const;

  // views::PluginScanPort
  uint64_t revision() override;
  views::PluginScanState state() override;
  bool scanning() override;
  void progress(uint32_t& done, uint32_t& total) override;
  void setFolders(std::vector<std::string> folders) override;
  void rescan() override;
  void retry(const std::string& path) override;
  void setWindowEditor(const std::string& key, bool on) override;

private:
  void begin(std::vector<std::string> retry);
  void takeResult();  // after a scan: the shown state and the catalog (under mu_)
  Config cfg_;
  plugins::ScanService scan_;
  mutable std::mutex mu_;
  std::vector<doc::PluginRef> catalog_;
  views::PluginScanState state_;
  std::vector<std::pair<std::string, bool>> pendingFlags_;  // set while a scan ran (it rewrites the cache at its end)
  uint64_t rev_ = 1;
};

}  // namespace pq::app
