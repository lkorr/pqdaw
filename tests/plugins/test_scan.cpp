// pq_tests_plugins: the scanner (VP.3): child processes per file, descriptors of both formats, crash / hang
// isolation, the (path, size, mtime) cache.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <thread>
#include <vector>

#include "plugin_test_util.h"
#include "pq/plugins/instance.h"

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
  CHECK(sv->plugins[0].params.size() == 3);  // gain, latency, state; OPT I1: not the 16 hidden bend params
  CHECK(sc->plugins[0].format == PluginFormat::Clap);
  CHECK(sc->plugins[0].uid == "dev.pqdaw.tests.synth");
  CHECK(sc->plugins[0].params.size() == 3);
  CHECK(sc->plugins[0].hasEditor);
  CHECK(fv->plugins[0].sidechainIn == 2);
  CHECK(fv->plugins[0].category == PluginCategory::Effect);

  // Unchanged files come from the cache: no child, and (AQ.21) the cache is not written again.
  const fs::file_time_type stamp = fs::file_time_type::clock::now() - std::chrono::hours(2);
  fs::last_write_time(cfg.cacheFile, stamp);
  const fs::file_time_type written = fs::last_write_time(cfg.cacheFile);
  const ScanResult again = scan(cfg);
  CHECK(again.stats.files == 4);
  CHECK(again.stats.childrenLaunched == 0);
  CHECK(fs::last_write_time(cfg.cacheFile) == written);
  REQUIRE(entryEnding(again, "pq_test_synth.clap"));
  CHECK(entryEnding(again, "pq_test_synth.clap")->plugins[0].key() == sc->plugins[0].key());
  CHECK(entryEnding(again, "pq_test_synth.vst3")->plugins[0].params.size() == sv->plugins[0].params.size());

  // A changed file (new mtime) is scanned again, alone.
  fs::last_write_time(plugins / "pq_test_fx.clap", fs::file_time_type::clock::now() + std::chrono::hours(1));
  const ScanResult changed = scan(cfg);
  CHECK(changed.stats.childrenLaunched == 1);
  CHECK(changed.stats.failed == 0);
  CHECK(fs::last_write_time(cfg.cacheFile) != written);
}

TEST_CASE("OPT I1 scanner: the params that stand for a MIDI controller are left out, the others stay") {
  const PluginDescriptor d = pqt::describeOne(pqt::synthPath(PluginFormat::Vst3));
  REQUIRE(!d.uid.empty());
  auto made = PluginInstance::create(d);
  REQUIRE(made.ok());
  PluginInstance& p = **made;
  CHECK(p.paramCount() == 3 + 16);
  const std::vector<uint32_t> midi = p.midiParams();
  REQUIRE(midi.size() == 16);
  for (uint32_t ch = 0; ch < 16; ++ch) CHECK(midi[ch] == 100 + ch);
  REQUIRE(d.params.size() == 3);
  for (const ParamInfo& q : d.params) CHECK(q.id < 100);
  // State is not automatable either, but no controller is mapped to it.
  CHECK(std::any_of(d.params.begin(), d.params.end(), [](const ParamInfo& q) { return q.id == 3 && (q.flags & ParamInfo::Automatable) == 0; }));

  const PluginDescriptor c = pqt::describeOne(pqt::synthPath(PluginFormat::Clap));
  auto clap = PluginInstance::create(c);
  REQUIRE(clap.ok());
  CHECK((*clap)->midiParams().empty());
}

TEST_CASE("OPT I2 scanner: the service hands its result over, once") {
  pqt::TempDir dir("take");
  copyGoodPlugins(dir.path);
  ScanConfig cfg;
  cfg.childExe = pqt::scanExe();
  cfg.cacheFile = (dir.path / "cache.json").string();
  cfg.folders = {dir.str()};
  ScanService service;
  CHECK(service.takeResult().entries.empty());
  size_t atFinish = 0;
  REQUIRE(service.start(cfg, [&] { atFinish = service.takeResult().entries.size(); }));
  service.wait();
  CHECK(atFinish == 4);
  CHECK(service.takeResult().entries.empty());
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

// AU.2: a quit during a scan cancels it: the hanging child is terminated at once (not at its 20 s timeout), and the
// cache does not record the file as failed or timed out.
TEST_CASE("scanner: a cancelled scan ends at once and leaves its unfinished files out of the cache") {
  pqt::TempDir dir("cancel");
  ScanConfig cfg;
  cfg.childExe = pqt::scanExe();
  cfg.cacheFile = (dir.path / "cache.json").string();
  cfg.folders = {pqt::pluginsDir() + "/hang"};
  cfg.timeoutMs = 20000;
  const auto t0 = std::chrono::steady_clock::now();
  {
    ScanService service;
    REQUIRE(service.start(cfg));
    while (service.running() && service.total() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));  // the child is running (hanging) now
    CHECK(service.running());
  }  // ~ScanService: cancel + join
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  CHECK(ms < 5000);
  CHECK(loadCache(cfg.cacheFile).empty());
}

// AU.2: a plugin name that is not UTF-8 (a CP1252 vendor, a char[256] name cut inside a character) is written with
// U+FFFD instead of throwing (in the child that turned a good plugin into "crashed while scanning").
TEST_CASE("scanner: a non-UTF-8 plugin name is written with a replacement character") {
  pqt::TempDir dir("badutf8");
  ScanEntry e;
  e.path = (dir.path / "x.clap").string();
  PluginDescriptor d;
  d.format = PluginFormat::Clap;
  d.uid = "dev.pqdaw.tests.bad";
  d.name = "Caf\xE9";  // CP1252 e-acute
  d.vendor = "\xE2\x82";  // a cut 3-byte sequence
  e.plugins.push_back(d);
  const std::string file = (dir.path / "cache.json").string();
  REQUIRE(saveCache(file, {e}).ok());
  const std::vector<ScanEntry> back = loadCache(file);
  REQUIRE(back.size() == 1);
  REQUIRE(back[0].plugins.size() == 1);
  CHECK(back[0].plugins[0].name == "Caf\xEF\xBF\xBD");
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

// ---- PB.1: only Windows x64 builds reach a child; nested and empty bundles; one plugin's copies ---------------------

namespace {

void writeBytes(const fs::path& p, const std::vector<uint8_t>& b) {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
}

// A Linux shared object's header (what st4b's linux-x64 .clap is).
std::vector<uint8_t> elfHeader() {
  std::vector<uint8_t> b(256, 0);
  const uint8_t id[] = {0x7F, 'E', 'L', 'F', 2, 1, 1, 0};
  std::copy(std::begin(id), std::end(id), b.begin());
  b[0x12] = 0x3E;  // e_machine x86-64
  return b;
}

// A PE header with the given machine (0x14C: a 32-bit build).
std::vector<uint8_t> peHeader(uint16_t machine) {
  std::vector<uint8_t> b(512, 0);
  b[0] = 'M';
  b[1] = 'Z';
  b[0x3C] = 0x80;  // e_lfanew
  b[0x80] = 'P';
  b[0x81] = 'E';
  b[0x84] = uint8_t(machine & 0xFF);
  b[0x85] = uint8_t(machine >> 8);
  return b;
}

}  // namespace

TEST_CASE("scanner: Linux / macOS / 32-bit / ARM builds are skipped without a child, an empty bundle fails") {
  pqt::TempDir dir("skip");
  const fs::path plugs = dir.path / "plugins";
  writeBytes(plugs / "linux-x64" / "st4b.clap", elfHeader());
  writeBytes(plugs / "linux-x64" / "st4b.vst3" / "Contents" / "x86_64-linux" / "st4b.so", elfHeader());
  writeBytes(plugs / "32 bit" / "Meter.vst3", peHeader(0x014C));
  writeBytes(plugs / "Old.vst3" / "Contents" / "x86-win" / "Old.vst3", peHeader(0x014C));
  writeBytes(plugs / "Arm.clap", peHeader(0xAA64));
  writeBytes(plugs / "Mac.vst3" / "Contents" / "MacOS" / "Mac", {0xCF, 0xFA, 0xED, 0xFE, 7, 0, 0, 1});
  fs::create_directories(plugs / "Broken.vst3" / "Contents" / "x86_64-win");  // Blackhole Immersive's install

  ScanConfig cfg;
  // A child that cannot start: if any file reached it, its reason would say "could not start the scanner".
  cfg.childExe = (dir.path / "no-scanner.exe").string();
  cfg.cacheFile = (dir.path / "cache.json").string();
  cfg.folders = {plugs.string()};
  const ScanResult r = scan(cfg);
  CHECK(r.stats.files == 7);
  CHECK(r.stats.childrenLaunched == 0);
  CHECK(r.stats.skipped == 6);
  CHECK(r.stats.failed == 1);
  const auto expect = [&](const char* tail, ScanStatus st, const char* reason) {
    const ScanEntry* e = entryEnding(r, tail);
    REQUIRE_MESSAGE(e, tail);
    CAPTURE(e->path);
    CHECK(e->status == st);
    CHECK(e->reason == reason);
    CHECK(e->plugins.empty());
  };
  expect("st4b.clap", ScanStatus::Skipped, "not a Windows build (Linux)");
  expect("st4b.vst3", ScanStatus::Skipped, "not a Windows build (Linux)");
  expect("Meter.vst3", ScanStatus::Skipped, "32-bit build");
  expect("Old.vst3", ScanStatus::Skipped, "32-bit build");
  expect("Arm.clap", ScanStatus::Skipped, "ARM build");
  expect("Mac.vst3", ScanStatus::Skipped, "not a Windows build (macOS)");
  expect("Broken.vst3", ScanStatus::Failed, "empty bundle: nothing in Contents\\x86_64-win (a broken install)");

  // Cached as skipped; a Rescan of failed files still starts no child for them.
  const std::vector<ScanEntry> cached = loadCache(cfg.cacheFile);
  REQUIRE(cached.size() == 7);
  CHECK(std::count_if(cached.begin(), cached.end(),
                      [](const ScanEntry& e) { return e.status == ScanStatus::Skipped; }) == 6);
  cfg.rescanFailed = true;
  const ScanResult again = scan(cfg);
  CHECK(again.stats.childrenLaunched == 0);
  CHECK(again.stats.skipped == 6);
}

TEST_CASE("scanner: a file cached as failed before the header check is skipped on the next scan") {
  pqt::TempDir dir("oldcache");
  const fs::path plugs = dir.path / "plugins";
  writeBytes(plugs / "linux-arm64" / "st1b.clap", elfHeader());
  ScanEntry old;
  old.path = (plugs / "linux-arm64" / "st1b.clap").string();
  old.status = ScanStatus::Failed;
  old.reason = "CLAP: cannot load …";
  ScanConfig cfg;
  cfg.childExe = (dir.path / "no-scanner.exe").string();
  cfg.cacheFile = (dir.path / "cache.json").string();
  cfg.folders = {plugs.string()};
  const ScanResult first = scan(cfg);  // records size / mtime
  REQUIRE(first.entries.size() == 1);
  old.size = first.entries[0].size;
  old.mtime = first.entries[0].mtime;
  REQUIRE(saveCache(cfg.cacheFile, {old}).ok());
  const ScanResult r = scan(cfg);
  REQUIRE(r.entries.size() == 1);
  CHECK(r.entries[0].status == ScanStatus::Skipped);
  CHECK(r.stats.childrenLaunched == 0);
}

TEST_CASE("scanner: a .vst3 folder holding a nested bundle is entered (dearVR MICRO's layout)") {
  pqt::TempDir dir("nested");
  const fs::path plugs = dir.path / "plugins";
  const fs::path outer = plugs / "pq_test_synth.vst3";
  fs::create_directories(outer);
  fs::copy(fs::path(pqt::pluginsDir()) / "pq_test_synth.vst3", outer / "pq_test_synth.vst3", fs::copy_options::recursive);
  const auto files = findPluginFiles({plugs.string()});
  REQUIRE(files.size() == 1);
  CHECK(fs::path(files[0]) == outer / "pq_test_synth.vst3");

  ScanConfig cfg;
  cfg.childExe = pqt::scanExe();
  cfg.cacheFile = (dir.path / "cache.json").string();
  cfg.folders = {plugs.string()};
  const ScanResult r = scan(cfg);
  REQUIRE(r.entries.size() == 1);
  CAPTURE(r.entries[0].reason);
  CHECK(r.entries[0].status == ScanStatus::Ok);
  REQUIRE(r.entries[0].plugins.size() == 1);
  CHECK(r.entries[0].plugins[0].path == files[0]);
  CHECK(r.entries[0].size > 0);
}

TEST_CASE("scanner: the child names an empty bundle in plain words") {
  pqt::TempDir dir("emptychild");
  fs::create_directories(dir.path / "Empty.vst3" / "Contents");
  const ScanEntry e = scanFileInChild(pqt::scanExe(), (dir.path / "Empty.vst3").string(), 10000);
  CHECK(e.status == ScanStatus::Failed);
  CHECK(e.reason == "empty bundle: no Contents\\x86_64-win\\Empty.vst3");
}

TEST_CASE("scanner: groupCopies joins one plugin's copies across folders and formats") {
  const auto desc = [](PluginFormat f, const char* uid, const char* vendor, const char* name, const char* path) {
    PluginDescriptor d;
    d.format = f;
    d.uid = uid;
    d.vendor = vendor;
    d.name = name;
    d.path = path;
    return d;
  };
  const std::vector<PluginDescriptor> ds = {
      desc(PluginFormat::Vst3, "AA", "LHI", "st4b", "C:/VST3/st4b.vst3"),
      desc(PluginFormat::Vst3, "BB", "Other", "Comp", "C:/VST3/comp.vst3"),
      desc(PluginFormat::Clap, "com.lhi.st4b", "lhi", "ST4B", "C:/CLAP/st4b.clap"),          // same vendor + name
      desc(PluginFormat::Vst3, "AA", "LHI", "st4b (renamed)", "E:/VSTs/win64/st4b.vst3"),    // same uid
      desc(PluginFormat::Clap, "com.lhi.st1b", "LHI", "st1b", "C:/CLAP/st1b.clap"),
      desc(PluginFormat::Vst3, "CC", "", "", "C:/VST3/noname.vst3"),
      desc(PluginFormat::Vst3, "DD", "", "", "C:/VST3/noname2.vst3"),                        // empty names don't match
  };
  const std::vector<uint32_t> g = groupCopies(ds);
  CHECK(g == std::vector<uint32_t>{0, 1, 0, 0, 4, 5, 6});
  CHECK(groupCopies({}).empty());
}
