// The unused renders of a project's cache/freeze (pq/app/freeze_cache.h): only the app's own files of tracks nothing can
// name any more go, once they are old or too many, and only when the project is opened. Most cases are about what stays.
#include <doctest/doctest.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <thread>
#include <string>
#include <vector>

#include "playback_fixture.h"
#include "pq/app/autosave.h"
#include "pq/app/freeze_cache.h"
#include "pq/app/freeze_service.h"
#include "pq/app/project_link.h"
#include "pq/core/file_io.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/serialize.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;
namespace fs = std::filesystem;

namespace {

constexpr auto kDay = std::chrono::hours(24);

void write(const fs::path& p, const std::string& text) {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
  REQUIRE(fs::exists(p));
}
void age(const fs::path& p, std::chrono::hours by) { fs::last_write_time(p, fs::file_time_type::clock::now() - by); }

// A project on disk whose Lead and Mos were frozen once, and are not now.
struct Folder {
  playback_fixture::Fixture f;
  fs::path root, project, cache, unsaved;
  app::FreezeCacheRules rules;

  explicit Folder(const char* name) {
    root = fs::temp_directory_path() / (std::string("pq_test_freeze_cache_") + name);
    fs::remove_all(root);
    project = root / "Song";
    cache = project / "cache" / "freeze";
    unsaved = root / "Unsaved";
    fs::create_directories(cache);
    save();
    rules.unsavedRoot = unsaved;
    rules.otherInstance = [] { return false; };
  }
  ~Folder() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
  void save() const { REQUIRE(saveProject(utf8Of(project), *f.snap()).ok()); }
  static std::string wavName(uint32_t id) { return std::to_string(id) + "-48000-0123456789abcdef.wav"; }
  fs::path wav(TrackId t) const { return cache / wavName(t.value); }
  fs::path meta(TrackId t) const { return cache / (std::to_string(t.value) + ".json"); }
  void render(TrackId t, std::chrono::hours old, size_t bytes = 100) const {
    write(wav(t), std::string(bytes, 'x'));
    write(meta(t), "{\"version\": 2, \"track\": " + std::to_string(t.value) + ", \"file\": \"" + wavName(t.value) + "\"}");
    age(wav(t), old);
    age(meta(t), old);
  }
  bool there(TrackId t) const { return fs::exists(wav(t)) && fs::exists(meta(t)); }
  uint64_t trim() const {
    const std::vector<Snapshot> docs{f.snap()};
    return app::trimUnusedRenders(project, docs, rules);
  }
};

}  // namespace

TEST_CASE("freeze cache: only names the app gives belong to a track") {
  CHECK(app::freezeFileTrack("7.json") == 7);
  CHECK(app::freezeFileTrack("7.json.part") == 7);
  CHECK(app::freezeFileTrack("12-48000-0123456789abcdef.wav") == 12);
  CHECK(app::freezeFileTrack("12-48000-0123456789abcdef.wav.part") == 12);
  CHECK(app::freezeFileTrack(app::freezeFileName(TrackId{31}, app::FreezeKey{})) == 31);
  for (const char* n : {"", ".json", ".wav", "0.json", "07.json", "x7.json", "7.JSON", "7.json.bak", "7 - Copy.json", "-7.json", "7.wav",
                        "4294967296.json", "Take 1.wav", "7-48000-0123456789ABCDEF.wav", "7-48000-0123456789abcde.wav", "7-48000.wav",
                        "7--0123456789abcdef.wav", "7-48000-0123456789abcdef (2).wav", "7-48000-0123456789abcdef.flac",
                        "-48000-0123456789abcdef.wav", "7-48k00-0123456789abcdef.wav", "7-1-48000-0123456789abcdef.wav"}) {
    CAPTURE(std::string(n));
    CHECK(app::freezeFileTrack(n) == 0);
  }
}

TEST_CASE("freeze cache: an old render of a track that is no longer frozen goes; a frozen one's and a recent one stay") {
  Folder d("age");
  d.render(d.f.lead, 8 * kDay);
  d.render(d.f.mos, 6 * kDay);
  d.render(d.f.muted, 100 * kDay);
  REQUIRE(d.f.store.dispatch(SetTrackFrozen{d.f.muted, true}).ok());
  CHECK(d.trim() == 2);
  CHECK_FALSE(fs::exists(d.wav(d.f.lead)));
  CHECK_FALSE(fs::exists(d.meta(d.f.lead)));
  CHECK(d.there(d.f.mos));
  CHECK(d.there(d.f.muted));
}

TEST_CASE("freeze cache: over the limit the least recently used go first, never one of the last day") {
  Folder d("size");
  d.rules.limit = 1500;
  d.render(d.f.lead, 3 * kDay, 1000);
  d.render(d.f.mos, 2 * kDay, 1000);
  d.render(d.f.muted, std::chrono::hours(2), 1000);
  SUBCASE("down to the limit") {
    d.rules.limit = 2500;
    CHECK(d.trim() == 2);
    CHECK_FALSE(d.there(d.f.lead));
    CHECK(d.there(d.f.mos));
  }
  SUBCASE("the last day's stays although it is too much") {
    d.rules.limit = 10;
    CHECK(d.trim() == 4);
  }
  SUBCASE("all fit") {
    d.rules.limit = 1 << 20;
    CHECK(d.trim() == 0);
    CHECK(d.there(d.f.lead));
  }
  CHECK(d.there(d.f.muted));
}

TEST_CASE("freeze cache: whatever may still name a render, or cannot be told, keeps it") {
  Folder d("stays");
  const TrackId t = d.f.lead;
  d.render(t, 100 * kDay);
  const auto session = [&](const std::string& meta) {
    const fs::path a = d.unsaved / "4242-1700000000" / "autosave";
    write(a / "project.pqd", "{}");
    if (!meta.empty()) write(a / "autosave.json", meta);
  };
  const auto metaOf = [&](const fs::path& origin) {
    return "{\"originDir\": \"" + genericUtf8Of(origin) + "\", \"recordingsDir\": \"\", \"name\": \"Song\", \"savedAt\": 1, \"originMtime\": 1}";
  };
  const auto addSample = [&](const std::string& path) {
    SampleRef s;
    s.id = d.f.store.ids().sample();
    s.path = path;
    s.size = 100;
    s.frames = 100;
    s.channels = 1;
    REQUIRE(d.f.store.dispatch(AddSample{s}).ok());
  };
  bool goes = false;
  SUBCASE("nothing does (the control)") { goes = true; }
  SUBCASE("the opened document has it frozen, the saved one not") { REQUIRE(d.f.store.dispatch(SetTrackFrozen{t, true}).ok()); }
  SUBCASE("the saved project has it frozen, the opened document (a recovered one, a New) not") {
    REQUIRE(d.f.store.dispatch(SetTrackFrozen{t, true}).ok());
    d.save();
    REQUIRE(d.f.store.dispatch(SetTrackFrozen{t, false}).ok());
  }
  SUBCASE("a frozen track that is switched off") {
    REQUIRE(d.f.store.dispatch(SetTrackFrozen{t, true}).ok());
    REQUIRE(d.f.store.dispatch(SetTrackActive{t, false}).ok());
  }
  SUBCASE("a clip's sample is the file") { addSample("cache/freeze/" + Folder::wavName(t.value)); }
  SUBCASE("... in the saved project, by its whole path in capitals") {
    std::string p = genericUtf8Of(d.wav(t));
    for (char& c : p) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    addSample(p);
    d.save();
    REQUIRE(d.f.store.undo());
  }
  SUBCASE("an autosave of the project") { session(metaOf(d.project)); }
  SUBCASE("an autosave nobody can read") { session("{"); }
  SUBCASE("an autosave without its description") { session({}); }
  SUBCASE("an autosave of another project keeps nothing here") {
    fs::create_directories(d.root / "Other");
    session(metaOf(d.root / "Other"));
    goes = true;
  }
  SUBCASE("where the autosaves are is not known") { d.rules.unsavedRoot.clear(); }
  SUBCASE("the file as it was before a repair") { write(d.project / "project.before-repair.pqd", "{}"); }
  SUBCASE("a copy of the project file") { write(d.project / "project - Copy.PQD", "{}"); }
  SUBCASE("a project file that does not read") { write(d.project / "project.pqd", "{"); }
  SUBCASE("no project file") { fs::remove(d.project / "project.pqd"); }
  SUBCASE("another pqdaw runs") {
    d.rules.otherInstance = [] { return true; };
  }
  SUBCASE("frozen again since") {
    d.rules.inUse = [&](uint32_t id) { return id == t.value; };
  }
  SUBCASE("a .json of somebody else") { write(d.meta(t), "{\"track\": \"mine\"}"), age(d.meta(t), 100 * kDay); }
  SUBCASE("a .json of another track") {
    write(d.meta(t), "{\"track\": 99999, \"file\": \"" + Folder::wavName(99999) + "\"}");
    age(d.meta(t), 100 * kDay);
  }
  SUBCASE("a time in the future") { age(d.meta(t), -kDay); }
  (void)d.trim();
  CHECK(d.there(t) == !goes);
}

TEST_CASE("freeze cache: takes, bounces, other caches and files the app did not name are never touched") {
  Folder d("others");
  d.render(d.f.lead, 100 * kDay);
  std::vector<fs::path> keep;
  for (const char* n : {"samples/recorded/7-48000-0123456789abcdef.wav", "samples/frozen/7-48000-0123456789abcdef.wav",
                        "samples/bounced/Lead.wav", "samples/consolidated/Lead.wav", "cache/7-48000-0123456789abcdef.wav",
                        "cache/waveforms/7.json", "cache/freeze/My Take.wav", "cache/freeze/7-48000-0123456789abcdef.flac",
                        "cache/freeze/notes.txt", "cache/freeze/kept/7-48000-0123456789abcdef.wav", "7-48000-0123456789abcdef.wav"})
    keep.push_back(d.project / n);
  for (const fs::path& p : keep) {
    write(p, "x");
    age(p, 100 * kDay);
  }
  fs::create_directories(d.cache / "9.json");  // a folder with such a name
  CHECK(d.trim() == 2);
  for (const fs::path& p : keep) {
    CAPTURE(utf8Of(p));
    CHECK(fs::exists(p));
  }
  CHECK(fs::exists(d.cache / "9.json"));
}

TEST_CASE("freeze cache: nothing is deleted through a link") {
  Folder d("link");
  const auto junction = [](const fs::path& link, const fs::path& to) {
    const std::string cmd = "cmd /c mklink /J \"" + fs::path(link).make_preferred().string() + "\" \"" + fs::path(to).make_preferred().string() + "\" >nul";
    return std::system(cmd.c_str()) == 0;
  };
  const fs::path real = d.root / "elsewhere";
  d.render(d.f.lead, 100 * kDay);
  fs::path link;
  SUBCASE("cache/freeze is one") {
    fs::rename(d.cache, real);
    link = d.cache;
  }
  SUBCASE("cache is one") {
    fs::rename(d.project / "cache", real);
    link = d.project / "cache";
  }
  REQUIRE(junction(link, real));
  REQUIRE(d.there(d.f.lead));
  CHECK(d.trim() == 0);
  CHECK(d.there(d.f.lead));
  fs::remove(link);  // (the link itself)
  CHECK(fs::exists(real));
}

TEST_CASE("freeze cache: a render somebody reads without sharing it stays, with its .json") {
  Folder d("open");
  d.render(d.f.lead, 100 * kDay);
  {
    std::ifstream in(d.wav(d.f.lead), std::ios::binary);  // (the CRT does not share deletion)
    REQUIRE(in.good());
    CHECK(d.trim() == 0);
    CHECK(d.there(d.f.lead));
  }
  CHECK(d.trim() == 2);
}

TEST_CASE("freeze cache: freeze, unfreeze: the render stays for an undo; the project opened again: it goes, a frozen track's plays on") {
  Folder d("service");
  playback_fixture::Fixture& f = d.f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const std::string dir = utf8Of(d.project);
  app::FreezeService::Options o;
  o.jit = false;
  o.unused = d.rules;
  o.unused.oldest = o.unused.newest = std::chrono::seconds(0);
  o.sleepUsers = std::make_shared<app::SleepFolderUsers>();
  const auto count = [&] { return std::distance(fs::directory_iterator(d.cache), fs::directory_iterator{}); };
  {
    app::FreezeService s(o);
    REQUIRE(f.store.dispatch(SetTrackFrozen{f.mos, true}).ok());
    REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, true}).ok());
    (void)s.sync(f.snap(), dir, dir, true);
    REQUIRE(s.waitIdle(120.0));
    CHECK(s.takeResults());
    REQUIRE(s.renders().size() == 2);
    CHECK(count() == 4);
    REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, false}).ok());
    (void)s.sync(f.snap(), dir, dir, false);
    REQUIRE(s.waitIdle(120.0));
    CHECK(count() == 4);
    REQUIRE(f.store.undo());  // the same file, not rendered again
    (void)s.sync(f.snap(), dir, dir, false);
    REQUIRE(s.waitIdle(120.0));
    CHECK(s.stats().started == 2);
    CHECK(s.stats().unused == 0);
    REQUIRE(f.store.redo());
    d.save();
  }
  app::FreezeService s(o);
  bool other = false;
  SUBCASE("opened alone") {}
  SUBCASE("another open project is in the folder") { other = true; }
  std::unique_ptr<app::FreezeService> second;
  if (other) {
    second = std::make_unique<app::FreezeService>(o);
    (void)second->sync(f.snap(), genericUtf8Of(d.project) + "/", dir, true);
    REQUIRE(second->waitIdle(120.0));
  }
  (void)s.sync(f.snap(), dir, dir, true);
  s.trimUnused(dir);
  REQUIRE(s.waitIdle(120.0));
  CHECK(s.takeResults());
  REQUIRE(s.renders().size() == 1);
  CHECK(fs::exists(pathFromUtf8(s.renders()[0].path)));
  CHECK(s.stats().started == 0);  // found
  CHECK(s.stats().unused == (other ? 0ull : 2ull));
  CHECK(count() == (other ? 4 : 2));
}

TEST_CASE("freeze cache: a render found when its project opens counts as used now") {
  Folder d("used");
  playback_fixture::Fixture& f = d.f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, true}).ok());
  const std::string dir = utf8Of(d.project);
  app::FreezeService::Options o;
  o.jit = false;
  for (const uint64_t hits : {0ull, 1ull}) {
    app::FreezeService s(o);
    (void)s.sync(f.snap(), dir, dir, true);
    REQUIRE(s.waitIdle(120.0));
    CHECK(s.stats().cacheHits == hits);
    CHECK(fs::file_time_type::clock::now() - fs::last_write_time(d.meta(f.lead)) < std::chrono::hours(1));
    age(d.meta(f.lead), 100 * kDay);
  }
}

TEST_CASE("freeze cache: File > Open looks through the project's folder; an edit, an undo and a save never do") {
  Folder d("open_project");
  d.render(d.f.lead, 100 * kDay);
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.freeze = true;
  c.unsavedDir = utf8Of(d.unsaved);
  c.otherInstance = [] { return false; };
  IdSource ids;
  auto made = app::ProjectLink::create(c, makeDefaultProject(ids));
  REQUIRE(made.ok());
  app::ProjectLink& link = **made;
  {
    views::ViewContext ctx(link);
    link.attach(ctx);
    REQUIRE(ctx.openProject(utf8Of(d.project)).ok());
    REQUIRE(link.freezeService()->waitIdle(120.0));
    CHECK_FALSE(d.there(d.f.lead));
    d.render(d.f.lead, 100 * kDay);
    REQUIRE(ctx.store().dispatch(SetTrackActive{d.f.mos, false}).ok());
    REQUIRE(ctx.store().undo());
    REQUIRE(ctx.saveProject().ok());
    link.flush();
    REQUIRE(link.freezeService()->waitIdle(120.0));
    CHECK(d.there(d.f.lead));
    link.detach();
  }
}

TEST_CASE("freeze cache: a stray has the name of a render or of an interrupted write") {
  const std::string wav = "12-48000-0123456789abcdef.wav";
  for (const std::string& n : {wav, wav + ".part", wav + ".a.part", wav + ".b.part", std::string("12.json.part"),
                               std::string("12-48000-0123456789abcdef.json.part")}) {
    CAPTURE(n);
    CHECK(app::strayFileTrack(n) == 12);
  }
  for (const std::string& n : {std::string("12.json"), std::string("12-48000-0123456789abcdef.json"), std::string("Take 1.wav"), std::string("Take 1.wav.part"),
                               std::string("12.part"), std::string(".part"), wav + ".c.part", wav + ".a", wav + ".part.part", std::string("12.json.a.part")}) {
    CAPTURE(n);
    CHECK(app::strayFileTrack(n) == 0);
  }
}

TEST_CASE("freeze cache: the sweep takes the app's own old strays only; a foreign file, a fresh one, one being written, a named one stay") {
  Folder d("sweep");
  const auto put = [&](const char* name, std::chrono::hours old) {
    write(d.cache / name, "x");
    age(d.cache / name, old);
    return d.cache / name;
  };
  const auto sweep = [&](const std::function<bool(const fs::path&)>& remove = [](const fs::path& p) {
    std::error_code ec;
    return fs::remove(p, ec) && !ec;
  }) {
    const std::vector<Snapshot> docs{d.f.snap()};
    return app::sweepStrayRenders(d.cache, d.project, docs, d.rules, remove);
  };
  const fs::path stray = put("99-48000-0123456789abcdef.wav", 2 * std::chrono::hours(1));
  SUBCASE("which files") {
    const fs::path half = put("98-48000-0123456789abcdef.wav.part", std::chrono::hours(2));
    d.render(d.f.lead, 100 * kDay);  // its .json names it
    const std::vector<fs::path> keep = {put("Take 1.wav", 100 * kDay), put("Take 1.wav.part", 100 * kDay), put("notes.part", 100 * kDay),
                                        put("97-48000-0123456789abcdef.wav", std::chrono::hours(0)),
                                        put("97-48000-0123456789abcdef.wav.part", std::chrono::hours(0))};
    const fs::path held = put("96-48000-0123456789abcdef.wav.part", std::chrono::hours(2));  // old, but its writer lives
    const HANDLE h = CreateFileW(held.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    const fs::path unsaid = put("95-48000-0123456789abcdef.wav", std::chrono::hours(2));
    put("95.json", std::chrono::hours(2));  // damaged: it may name that one
    CHECK(sweep() == 2);
    CHECK_FALSE(fs::exists(stray));
    CHECK_FALSE(fs::exists(half));
    CHECK(d.there(d.f.lead));
    for (const fs::path& p : keep) {
      CAPTURE(utf8Of(p));
      CHECK(fs::exists(p));
    }
    CHECK(fs::exists(held));
    CHECK(fs::exists(unsaid));
    CloseHandle(h);
  }
  SUBCASE("which folders") {
    bool goes = false;
    SUBCASE("the control") { goes = true; }
    SUBCASE("another pqdaw runs") {
      d.rules.otherInstance = [] { return true; };
    }
    SUBCASE("a second project file") { write(d.project / "project.before-repair.pqd", "{}"); }
    SUBCASE("no saved project") { fs::remove(d.project / "project.pqd"); }
    SUBCASE("the document plays the file as a sample") {
      SampleRef s;
      s.id = d.f.store.ids().sample();
      s.path = "cache/freeze/99-48000-0123456789abcdef.wav";
      s.size = 1;
      s.frames = 1;
      s.channels = 1;
      REQUIRE(d.f.store.dispatch(AddSample{s}).ok());
    }
    CHECK(sweep() == (goes ? 1u : 0u));
    CHECK(fs::exists(stray) == !goes);
  }
  SUBCASE("one somebody uses") {
    CHECK(sweep([](const fs::path&) { return false; }) == 0);
    CHECK(fs::exists(stray));
  }
}

TEST_CASE("freeze cache: the service sweeps no other's files; its own cancelled and replaced renders go at once") {
  Folder d("service_sweep");
  playback_fixture::Fixture& f = d.f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const std::string dir = utf8Of(d.project);
  const std::vector<fs::path> others = {d.cache / "Take 1.wav", d.cache / "99-48000-0123456789abcdef.wav", d.cache / "98-48000-0123456789abcdef.wav.part"};
  for (const fs::path& p : others) write(p, "x");
  age(others[0], 100 * kDay);  // (the other two are fresh: a render and a write of another pqdaw)
  app::FreezeService::Options o;
  o.jit = false;
  o.unused = d.rules;
  const auto rendersOf = [&](TrackId t) {
    std::vector<std::string> v;
    for (const auto& e : fs::directory_iterator(d.cache))
      if (const std::string n = utf8Of(e.path().filename()); app::strayFileTrack(n) == t.value) v.push_back(n);
    return v;
  };
  {
    app::FreezeService s(o);
    REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, true}).ok());
    (void)s.sync(f.snap(), dir, dir, true);
    for (int k = 0; k < 60000 && s.stats().started == 0; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(s.stats().started == 1);
    REQUIRE(f.store.undo());  // cancels it (or it has just ended: the same)
    (void)s.sync(f.snap(), dir, dir, false);
    REQUIRE(s.waitIdle(120.0));
    (void)s.takeResults();
    CHECK(rendersOf(f.lead).empty());

    REQUIRE(f.store.redo());
    (void)s.sync(f.snap(), dir, dir, false);
    REQUIRE(s.waitIdle(120.0));
    CHECK(s.takeResults());
    const std::vector<std::string> first = rendersOf(f.lead);
    REQUIRE(first.size() == 1);
    s.setRate(44100.0);  // the first is stale
    (void)s.sync(f.snap(), dir, dir, false);
    REQUIRE(s.waitIdle(120.0));
    CHECK(s.takeResults());
    const std::vector<std::string> second = rendersOf(f.lead);
    REQUIRE(second.size() == 1);
    CHECK(second != first);
    CHECK(s.stats().swept == 0);
  }
  for (const fs::path& p : others) {
    CAPTURE(utf8Of(p));
    CHECK(fs::exists(p));
  }
  // An hour later they are strays, the foreign one never; not while another open project is in the folder.
  for (const fs::path& p : others) age(p, 100 * kDay);
  app::FreezeService::Options shared = o;
  shared.sleepUsers = std::make_shared<app::SleepFolderUsers>();
  const Snapshot none = playback_fixture::Fixture().snap();
  auto tab = std::make_unique<app::FreezeService>(shared);
  (void)tab->sync(none, dir, dir, true);
  for (const bool alone : {false, true}) {
    if (alone) tab.reset();
    app::FreezeService s(shared);
    (void)s.sync(f.snap(), dir, dir, true);
    REQUIRE(s.waitIdle(120.0));
    CHECK(s.stats().swept == (alone ? 2u : 0u));
    CHECK(fs::exists(others[1]) == !alone);
    CHECK(fs::exists(others[2]) == !alone);
    CHECK(fs::exists(others[0]));
  }
}
