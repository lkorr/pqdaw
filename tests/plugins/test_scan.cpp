// pq_tests_plugins: the scanner (VP.3): child processes per file, descriptors of both formats, crash / hang
// isolation, the (path, size, mtime) cache.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <fstream>

#include "plugin_test_util.h"

using namespace pq::plugins;
namespace fs = std::filesystem;

namespace {

// Copies the good test plugins (not crash / hang) into `dir`, so a test can touch them.
void copyGoodPlugins(const fs::path& dir) {
  for (const char* name : {"pq_test_synth.vst3", "pq_test_synth.clap", "pq_test_fx.vst3", "pq_test_fx.clap"})
    fs::copy(fs::path(pqt::pluginsDir()) / name, dir / name, fs::copy_options::recursive);
}

const ScanEntry* entryEnding(const ScanResult& r, const std::string& tail) {
  for (const auto& e : r.entries)
    if (e.path.size() >= tail.size() && e.path.compare(e.path.size() - tail.size(), tail.size(), tail) == 0) return &e;
  return nullptr;
}

}  // namespace

TEST_CASE("scanner: finds bundles and files, without entering a bundle") {
  pqt::TempDir dir("find");
  copyGoodPlugins(dir.path);
  const auto files = findPluginFiles({dir.str()});
  REQUIRE(files.size() == 4);
  for (const auto& f : files) CHECK(f.find("x86_64-win") == std::string::npos);
}

TEST_CASE("scanner: both formats scanned in child processes, then served from the cache") {
  pqt::TempDir dir("scan");
  const fs::path plugins = dir.path / "plugins";
  fs::create_directories(plugins);
  copyGoodPlugins(plugins);
  ScanConfig cfg;
  cfg.childExe = pqt::scanExe();
  cfg.cacheFile = (dir.path / "cache.json").string();
  cfg.folders = {plugins.string()};
  cfg.timeoutMs = 20000;

  const ScanResult r = scan(cfg);
  CHECK(r.cacheError.empty());
  CHECK(r.stats.files == 4);
  CHECK(r.stats.childrenLaunched == 4);
  CHECK(r.stats.failed == 0);
  for (const auto& e : r.entries) {
    CAPTURE(e.path);
    CAPTURE(e.reason);
    CHECK(e.status == ScanStatus::Ok);
    REQUIRE(e.plugins.size() == 1);
    CHECK(e.size > 0);
    CHECK(e.mtime > 0);
  }
  const ScanEntry* sv = entryEnding(r, "pq_test_synth.vst3");
  const ScanEntry* sc = entryEnding(r, "pq_test_synth.clap");
  const ScanEntry* fv = entryEnding(r, "pq_test_fx.vst3");
  REQUIRE(sv);
  REQUIRE(sc);
  REQUIRE(fv);
  CHECK(sv->plugins[0].format == PluginFormat::Vst3);
  CHECK(sv->plugins[0].uid.size() == 32);
  CHECK(sv->plugins[0].category == PluginCategory::Instrument);
  CHECK(sv->plugins[0].noteExpressionTuning);
  CHECK(sv->plugins[0].params.size() == 3 + 16);  // gain, latency, state + 16 hidden bend params
  CHECK(sc->plugins[0].format == PluginFormat::Clap);
  CHECK(sc->plugins[0].uid == "dev.pqdaw.tests.synth");
  CHECK(sc->plugins[0].params.size() == 3);
  CHECK(sc->plugins[0].hasEditor);
  CHECK(fv->plugins[0].sidechainIn == 2);
  CHECK(fv->plugins[0].category == PluginCategory::Effect);

  // Unchanged files come from the cache: no child.
  const ScanResult again = scan(cfg);
  CHECK(again.stats.files == 4);
  CHECK(again.stats.childrenLaunched == 0);
  REQUIRE(entryEnding(again, "pq_test_synth.clap"));
  CHECK(entryEnding(again, "pq_test_synth.clap")->plugins[0].key() == sc->plugins[0].key());
  CHECK(entryEnding(again, "pq_test_synth.vst3")->plugins[0].params.size() == sv->plugins[0].params.size());

  // A changed file (new mtime) is scanned again, alone.
  fs::last_write_time(plugins / "pq_test_fx.clap", fs::file_time_type::clock::now() + std::chrono::hours(1));
  const ScanResult changed = scan(cfg);
  CHECK(changed.stats.childrenLaunched == 1);
  CHECK(changed.stats.failed == 0);
}

TEST_CASE("scanner: a plugin that crashes while loading fails its file, not the scanner") {
  pqt::TempDir dir("crash");
  ScanConfig cfg;
  cfg.childExe = pqt::scanExe();
  cfg.cacheFile = (dir.path / "cache.json").string();
  cfg.folders = {pqt::pluginsDir() + "/crash"};
  const ScanResult r = scan(cfg);
  REQUIRE(r.entries.size() == 2);  // pq_test_crash.vst3, pq_test_crash.clap
  for (const auto& e : r.entries) {
    CAPTURE(e.path);
    CHECK(e.status == ScanStatus::Failed);
    CHECK(e.reason.find("crashed") != std::string::npos);
    CHECK(e.plugins.empty());
  }
  CHECK(r.stats.failed == 2);
  // Failed files stay failed from the cache until a Rescan asks again.
  CHECK(scan(cfg).stats.childrenLaunched == 0);
  cfg.rescanFailed = true;
  CHECK(scan(cfg).stats.childrenLaunched == 2);
}

TEST_CASE("scanner: a plugin that hangs is killed at the timeout") {
  const auto t0 = std::chrono::steady_clock::now();
  const ScanEntry e = scanFileInChild(pqt::scanExe(), pqt::pluginsDir() + "/hang/pq_test_hang.clap", 500);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  CHECK(e.status == ScanStatus::TimedOut);
  CHECK(e.plugins.empty());
  CHECK(ms < 10000);
}

TEST_CASE("scanner: a missing scanner executable or a non-plugin file fails cleanly") {
  const ScanEntry noExe = scanFileInChild("C:/nonexistent/pqdaw-none.exe", pqt::synthPath(PluginFormat::Clap), 2000);
  CHECK(noExe.status == ScanStatus::Failed);
  pqt::TempDir dir("junk");
  const fs::path junk = dir.path / "junk.clap";
  { std::ofstream(junk) << "not a dll"; }
  const ScanEntry e = scanFileInChild(pqt::scanExe(), junk.string(), 10000);
  CHECK(e.status == ScanStatus::Failed);
  CHECK(e.reason.find("cannot load") != std::string::npos);
}

TEST_CASE("scanner: descriptor JSON round trip") {
  PluginDescriptor d;
  d.format = PluginFormat::Clap;
  d.uid = "a.b";
  d.name = "N \"quoted\" ü";
  d.path = "C:\\x\\y.clap";
  d.category = PluginCategory::Instrument;
  d.mainOut = 2;
  d.noteIn = 1;
  d.latency = 12;
  d.tail = kInfiniteTail;
  d.params.push_back({7, "P", 0.25, -1, 3, 4, ParamInfo::Automatable});
  auto back = descriptorsFromJson(toJson({d}));
  REQUIRE(back.ok());
  REQUIRE(back->size() == 1);
  const PluginDescriptor& b = back->front();
  CHECK(b.key() == "clap:a.b");
  CHECK(b.name == d.name);
  CHECK(b.path == d.path);
  CHECK(b.category == PluginCategory::Instrument);
  CHECK(b.tail == kInfiniteTail);
  REQUIRE(b.params.size() == 1);
  CHECK(b.params[0].minValue == -1);
  CHECK(b.params[0].steps == 4);
  CHECK_FALSE(descriptorsFromJson("{").ok());
}

TEST_CASE("scanner: the window-editor flag (VP.6) is kept in the cache and survives a rescan of the file") {
  pqt::TempDir dir("winflag");
  const fs::path plugs = dir.path / "plugins";
  fs::create_directories(plugs);
  copyGoodPlugins(plugs);
  ScanConfig cfg;
  cfg.childExe = pqt::scanExe();
  cfg.cacheFile = (dir.path / "cache.json").string();
  cfg.folders = {plugs.string()};
  const ScanResult r = scan(cfg);
  const ScanEntry* synth = entryEnding(r, "pq_test_synth.clap");
  REQUIRE(synth != nullptr);
  REQUIRE(!synth->plugins.empty());
  const std::string key = synth->plugins.front().key();
  CHECK_FALSE(windowEditorFlag(cfg.cacheFile, key));
  REQUIRE(setWindowEditor(cfg.cacheFile, key, true).ok());
  CHECK(windowEditorFlag(cfg.cacheFile, key));
  CHECK_FALSE(setWindowEditor(cfg.cacheFile, "clap:no.such.plugin", true).ok());
  // The file changes (a newer build): scanned again, the flag kept.
  {
    std::ofstream touch(pqt::binaryPath((plugs / "pq_test_synth.clap").string()), std::ios::binary | std::ios::app);
    touch << '\0';
  }
  const ScanResult again = scan(cfg);
  CHECK(again.stats.childrenLaunched >= 1);
  CHECK(windowEditorFlag(cfg.cacheFile, key));
  REQUIRE(setWindowEditor(cfg.cacheFile, key, false).ok());
  CHECK_FALSE(windowEditorFlag(cfg.cacheFile, key));
}
