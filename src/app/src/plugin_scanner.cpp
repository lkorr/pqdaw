// VP.7: the app's plugin scan (pq/app/plugin_scanner.h).

#include "pq/app/plugin_scanner.h"

#include <algorithm>
#include <cstdio>

#include "pq/app/plugin_pool.h"
#include "pq/app/user_settings.h"
#include "pq/library/index.h"

namespace pq::app {

namespace {

bool lessFolded(const std::string& a, const std::string& b) { return library::compareFolded(a, b) < 0; }

}  // namespace

PluginScanner::PluginScanner(Config c) : cfg_(std::move(c)) {
  state_.defaultFolders = cfg_.defaultFolders;
  state_.folders = cfg_.folders;
}

PluginScanner::~PluginScanner() {
  scan_.cancel();  // AU.2: a quit during a (first, long) scan does not wait for it
  scan_.wait();
  if (writer_.joinable()) writer_.join();
}

void PluginScanner::start() { begin({}); }

void PluginScanner::wait() { scan_.wait(); }

void PluginScanner::begin(std::vector<std::string> retry) {
  if (writer_.joinable()) writer_.join();  // (the scan rewrites the cache file: never two writers)
  plugins::ScanConfig sc;
  sc.childExe = cfg_.childExe;
  sc.cacheFile = cfg_.cacheFile;
  sc.timeoutMs = cfg_.timeoutMs;
  sc.retry = std::move(retry);
  {
    std::lock_guard lock(mu_);
    sc.folders = state_.defaultFolders;
    for (const std::string& f : state_.folders) sc.folders.push_back(f);
    ++rev_;
  }
  if (sc.folders.empty()) {  // nothing to scan (plugins::scan would take the standard folders instead)
    std::lock_guard lock(mu_);
    catalog_ = std::make_shared<const std::vector<doc::PluginRef>>();
    state_.failed.clear();
    state_.plugins.clear();
    ++rev_;
    if (cfg_.onFinished) cfg_.onFinished();
    return;
  }
  (void)scan_.start(std::move(sc), [this] {
    takeResult();
    if (cfg_.onFinished) cfg_.onFinished();
  });
}

std::vector<doc::PluginRef> catalogOf(const std::vector<plugins::PluginDescriptor>& found) {
  // PB.2: the browser and the node menu then pair a plugin's VST3 and CLAP into one row (library::buildPluginList).
  const std::vector<uint32_t> group = plugins::groupCopies(found);
  std::vector<std::pair<uint32_t, plugins::PluginFormat>> kept;
  std::vector<doc::PluginRef> cat;
  for (uint32_t i = 0; i < static_cast<uint32_t>(found.size()); ++i) {
    const std::pair<uint32_t, plugins::PluginFormat> k{group[i], found[i].format};
    if (std::find(kept.begin(), kept.end(), k) != kept.end()) continue;
    kept.push_back(k);
    cat.push_back(pluginRefOf(found[i]));
  }
  return cat;
}

CachedPlugins cachedPlugins(const std::string& cacheFile) {
  std::vector<plugins::PluginDescriptor> found;
  for (const plugins::ScanEntry& e : plugins::loadCache(cacheFile.empty() ? plugins::defaultCacheFile() : cacheFile))
    if (e.status == plugins::ScanStatus::Ok) found.insert(found.end(), e.plugins.begin(), e.plugins.end());
  CachedPlugins out;
  out.catalog = catalogOf(found);
  for (const plugins::PluginDescriptor& d : found)
    if (d.hasEditor && !d.windowEditor) out.inNodes.insert(d.key());
  return out;
}

void PluginScanner::takeResult() {
  std::vector<std::pair<std::string, bool>> flags;
  {
    std::lock_guard lock(mu_);
    flags.swap(pendingFlags_);
  }
  for (const auto& [key, on] : flags)  // the scan's cache is written: the flags set meanwhile go in now
    if (Status s = plugins::setWindowEditor(cfg_.cacheFile, key, on); !s)
      std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
  plugins::ScanResult r = scan_.takeResult();
  for (plugins::ScanEntry& e : r.entries)
    for (plugins::PluginDescriptor& d : e.plugins)
      for (const auto& [key, on] : flags)
        if (d.key() == key) d.windowEditor = on;
  std::vector<views::PluginScanFile> failed;
  std::vector<views::PluginScanPlugin> shown;
  std::vector<plugins::PluginDescriptor> found;
  for (plugins::ScanEntry& e : r.entries) {
    if (e.status == plugins::ScanStatus::Skipped) continue;  // PB.1: not a Windows x64 build: not an error
    if (e.status != plugins::ScanStatus::Ok) {
      failed.push_back({e.path, e.status == plugins::ScanStatus::TimedOut, e.reason});
      continue;
    }
    for (plugins::PluginDescriptor& d : e.plugins) {
      shown.push_back({d.key(), d.name, d.vendor, std::string(plugins::formatName(d.format)), d.hasEditor, d.windowEditor});
      found.push_back(std::move(d));  // (its params: the bulk of it)
    }
  }
  std::vector<doc::PluginRef> cat = catalogOf(found);
  std::stable_sort(shown.begin(), shown.end(), [](const auto& a, const auto& b) { return lessFolded(a.name, b.name); });
  if (!r.cacheError.empty()) std::fprintf(stderr, "pqdaw: plugin scan cache: %s\n", r.cacheError.c_str());
  std::lock_guard lock(mu_);
  known_.clear();  // BR.S: what the editor host asks, from memory
  for (const plugins::PluginDescriptor& d : found) known_[d.key()] = Known{d.hasEditor, d.windowEditor};
  for (const auto& [key, on] : flagsSet_) known_[key].windowEditor = on;  // (set since: they win)
  scanned_ = true;
  catalog_ = std::make_shared<const std::vector<doc::PluginRef>>(std::move(cat));
  state_.failed = std::move(failed);
  state_.plugins = std::move(shown);
  ++rev_;
}

std::shared_ptr<const std::vector<doc::PluginRef>> PluginScanner::catalog() const {
  std::lock_guard lock(mu_);
  return catalog_;
}

uint64_t PluginScanner::revision() {
  std::lock_guard lock(mu_);
  return rev_;
}

views::PluginScanState PluginScanner::state() {
  std::lock_guard lock(mu_);
  return state_;
}

bool PluginScanner::scanning() { return scan_.running(); }

void PluginScanner::progress(uint32_t& done, uint32_t& total) {
  done = scan_.done();
  total = scan_.total();
}

void PluginScanner::setFolders(std::vector<std::string> folders) {
  {
    std::lock_guard lock(mu_);
    state_.folders = folders;
    ++rev_;
  }
  if (!cfg_.settingsFile.empty())
    if (Status s = savePluginFolders(cfg_.settingsFile, folders); !s)
      std::fprintf(stderr, "pqdaw: cannot save the plugin folders: %s\n", s.error().message.c_str());
}

void PluginScanner::rescan() {
  if (!scan_.running()) begin({});
}

void PluginScanner::retry(const std::string& path) {
  if (!scan_.running()) begin({path});
}

void PluginScanner::setWindowEditor(const std::string& key, bool on) {
  bool start = false;
  {
    std::lock_guard lock(mu_);
    pendingFlags_.emplace_back(key, on);  // (a running scan writes it at its end: takeResult)
    // BR.S: no scan running: a writer thread puts it into the cache file (that parses and rewrites the whole file: not
    // on the caller's thread, the UI's).
    if (!scan_.running() && !writing_) start = writing_ = true;
    known_[key].windowEditor = on;
    flagsSet_[key] = on;
    for (views::PluginScanPlugin& p : state_.plugins)
      if (p.key == key) p.windowEditor = on;
    ++rev_;
  }
  if (start) {
    if (writer_.joinable()) writer_.join();  // (it finished: writing_ was false)
    writer_ = std::thread([this] { writeFlags(); });
  }
}

void PluginScanner::writeFlags() {
  for (;;) {
    std::vector<std::pair<std::string, bool>> flags;
    {
      std::lock_guard lock(mu_);
      flags.swap(pendingFlags_);
      if (flags.empty()) {
        writing_ = false;
        return;
      }
    }
    for (const auto& [key, on] : flags)
      if (Status s = plugins::setWindowEditor(cfg_.cacheFile, key, on); !s) std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
  }
}

void PluginScanner::waitWrites() {
  scan_.wait();
  if (writer_.joinable()) writer_.join();
}

bool PluginScanner::windowEditor(const std::string& key) const {
  std::lock_guard lock(mu_);
  const auto it = known_.find(key);
  return it != known_.end() && it->second.windowEditor;
}

std::optional<bool> PluginScanner::hasEditor(const std::string& key) const {
  std::lock_guard lock(mu_);
  if (!scanned_) return std::nullopt;  // (a flag set before any scan finished says nothing about the editor)
  const auto it = known_.find(key);
  if (it == known_.end()) return std::nullopt;
  return it->second.hasEditor;
}

}  // namespace pq::app
