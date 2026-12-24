// TB.4 (project tabs): several playback links in one process. Each has its own folder for untitled recordings, and nothing
// one of them deletes or sweeps is another's; ProjectLink::park (its engine is not driven any more: the transport stops,
// tails run out unheard, nothing polls) and unpark (what waited is published, and no two threads run the engine).
#include <doctest/doctest.h>

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "../support/fake_bin.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/app/recording.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/samples.h"
#include "pq/media/sample_pool.h"
#include "pq/media/wav_file.h"

using namespace pq;
using namespace pq::app;
namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;

fs::path u8p(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

void writeFile(const fs::path& p) {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary) << "take";
}

// %LOCALAPPDATA% in a temp folder for one case: the links take their real path (<it>/pqdaw/Unsaved/<pid>-<time>).
struct LocalData {
  fs::path dir = fs::temp_directory_path() / ("pq_tb4_" + std::to_string(std::random_device{}()));
  std::wstring before;
  LocalData() {
    wchar_t b[MAX_PATH] = {};
    GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH);
    before = b;
    fs::create_directories(dir);
    SetEnvironmentVariableW(L"LOCALAPPDATA", dir.c_str());
  }
  ~LocalData() {
    SetEnvironmentVariableW(L"LOCALAPPDATA", before.c_str());
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

struct Project {
  playback_fixture::Fixture f;
  std::unique_ptr<ProjectLink> link;
  doc::ListenerId sub = 0;
  std::vector<float> l = std::vector<float>(64), r = std::vector<float>(64);

  explicit Project(bool thread, float sleepMs = 50.0f, bool jit = false, const media::PoolConfig& pool = {}) {
    LinkConfig c;
    c.pool = pool;
    c.compileThread = thread;
    c.jit = jit;
    c.sleepAfterMs = sleepMs;
    c.sampleRate = 48000.0;
    c.blockFrames = 64;
    c.recycle = test_support::FakeBin(fs::temp_directory_path() / ("pq_parking_bin_" + std::to_string(std::random_device{}())));
    auto made = ProjectLink::create(c, f.snap());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    sub = f.store.subscribe([this](const doc::StoreEvent& e) { link->onDocumentChange(e); });
  }
  ~Project() { f.store.unsubscribe(sub); }

  // The engine as a device drives it; the peak.
  float run(double seconds) {
    float p = 0;
    float* out[2] = {l.data(), r.data()};
    for (int64_t n = static_cast<int64_t>(seconds * 48000.0 / 64.0); n > 0; --n) {
      link->engine().process(engine::AudioBlock{nullptr, 0, out, 2, 64, 0});
      for (int i = 0; i < 64; ++i) p = std::max({p, std::fabs(l[i]), std::fabs(r[i])});
    }
    return p;
  }
  // A structural change: one more MIDI track, wired.
  void addTrack() {
    auto t = doc::ops::createTrack(*f.store.current(), f.store.ids(), doc::TrackKind::Midi);
    REQUIRE(t.ok());
    REQUIRE(f.store.dispatch(t->command).ok());
  }
  size_t units() { return link->lastLowering()->trackIds.size(); }
};

}  // namespace

TEST_CASE("TB.4 sessions: every open project has its own folder of untitled recordings; no other project of the run lists, "
          "sweeps or deletes it") {
  LocalData local;
  Project a(false), b(false), c(false);
  const fs::path da = u8p(a.link->freshUnsavedDir()), db = u8p(b.link->freshUnsavedDir()), dc = u8p(c.link->freshUnsavedDir());
  const fs::path sa = da.parent_path(), sb = db.parent_path(), sc = dc.parent_path();
  CHECK(sa.parent_path() == local.dir / "pqdaw" / "Unsaved");
  CHECK(sa != sb);
  CHECK(sb != sc);
  CHECK(sa != sc);
  for (const fs::path& s : {sa, sb, sc}) {  // the form an earlier or later run recognises, and as a running one's
    unsigned long pid = 0;
    long long started = 0;
    char tail = 0;
    REQUIRE(std::sscanf(s.filename().string().c_str(), "%lu-%lld%c", &pid, &started, &tail) == 2);
    CHECK(pid == GetCurrentProcessId());
    CHECK(processAlive(static_cast<uint32_t>(pid), started));
  }
  CHECK(u8p(a.link->freshUnsavedDir()).parent_path() == sa);  // New in the same tab: the next folder of its session
  writeFile(da / "Vox 1.wav");
  writeFile(db / "Vox 1.wav");
  writeFile(sc / "cache" / "render.wav");  // a session holding only a cache: what a sweep deletes of a dead run
  // A dead run's, for comparison (no process has this id).
  const fs::path dead = sa.parent_path() / "4294967291-1000", deadCache = sa.parent_path() / "4294967291-2000";
  writeFile(dead / "1" / "Old.wav");
  writeFile(deadCache / "cache" / "render.wav");

  const auto stale = a.link->staleRecordings();
  REQUIRE(stale.size() == 1);
  CHECK(u8p(stale[0].dir) == dead);
  CHECK_FALSE(fs::exists(deadCache));
  CHECK(fs::exists(sc / "cache" / "render.wav"));
  CHECK_FALSE(a.link->discardStaleRecordings(sb.generic_string()));  // the run still goes
  CHECK_FALSE(a.link->discardStaleRecordings(sa.generic_string()));
  CHECK(a.link->discardUnsavedRecordings(db.generic_string()) == 0);  // not under its own base
  CHECK(fs::exists(db / "Vox 1.wav"));
  CHECK(a.link->discardUnsavedRecordings(da.generic_string()) > 0);
  CHECK_FALSE(fs::exists(da));
  CHECK(fs::exists(db / "Vox 1.wav"));
  a.link.reset();  // the tab closes: the others' stay
  CHECK(fs::exists(db / "Vox 1.wav"));
  CHECK(b.link->staleRecordings().size() == 1);  // still only the dead run's
}

TEST_CASE("TB.4 park: the transport stops, the tail runs out unheard once the device has let go; back again: silence, then "
          "it plays as before") {
  for (const bool thread : {false, true}) {
    CAPTURE(thread);
    Project p(thread);
    p.link->flush();
    p.link->play(0);
    REQUIRE(p.run(0.25) > 0.01f);  // in the middle of a note
    CHECK(p.link->playhead().playing);
    int released = 0;
    p.link->park([&] {
      ++released;
      p.link->engine().audioOffline();  // (what the swap does)
    });
    CHECK(p.link->parked());
    REQUIRE(p.link->waitSettled(20.0));
    CHECK(released == 1);
    CHECK(p.link->engine().asleep());
    CHECK(p.link->engine().audioStopped());
    CHECK_FALSE(p.link->playhead().playing);
    p.link->unpark();
    CHECK_FALSE(p.link->parked());
    p.link->engine().audioOnline();
    CHECK(p.run(0.5) == 0.0f);
    p.link->play(0);
    CHECK(p.run(1.0) > 0.01f);
  }
}

TEST_CASE("TB.4 unpark: a return before the device has let go waits for that, and the tail run does not start") {
  Project p(true);
  p.link->flush();
  p.link->play(0);
  REQUIRE(p.run(0.25) > 0.01f);
  std::atomic<bool> inside{false}, go{false}, returned{false};
  p.link->park([&] {
    inside = true;
    while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  });
  while (!inside) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const int64_t t = p.link->engine().time();
  std::thread device([&] {  // the output lets go a little later
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    CHECK_FALSE(returned);
    go = true;
  });
  p.link->unpark();
  returned = true;
  device.join();
  CHECK(p.link->engine().time() == t);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(p.link->engine().time() == t);  // nobody but the device runs it from here on
  CHECK(p.link->waitSettled(0.0));
  // Switched to and fro without a pause: every tail run ends before the next drive, whatever it was doing.
  for (int k = 0; k < 30; ++k) {
    p.link->engine().audioOnline();
    p.link->play(0);
    (void)p.run(0.05);
    p.link->park([&] { p.link->engine().audioOffline(); });
    if (k % 3 != 0) std::this_thread::sleep_for(std::chrono::microseconds(k * 150));
    p.link->unpark();
    const int64_t at = p.link->engine().time();
    (void)p.run(0.01);
    CHECK(p.link->engine().time() == at + 7 * 64);
  }
}

TEST_CASE("TB.4 park: compile results wait without a single wakeup, and are published at the return") {
  Project p(true, 50.0f, true);
  REQUIRE(p.link->waitForJit(60.0));
  (void)p.run(0.05);
  const size_t before = p.units();
  p.link->park([&] { p.link->engine().audioOffline(); });
  REQUIRE(p.link->waitSettled(20.0));
  for (int i = 0; i < 3; ++i) {  // each a new topology: the first one waits for the audio thread, the others for the first
    p.addTrack();
    const auto start = Clock::now();
    p.link->flush();
    CHECK(std::chrono::duration<double>(Clock::now() - start).count() < 5.0);
  }
  CHECK(p.units() == before + 3);
  REQUIRE(p.link->waitForJit(60.0));  // their JIT images wait too
  std::this_thread::sleep_for(std::chrono::milliseconds(400));  // the last collect
  auto waiting = [&] {
    const std::string s = p.link->jitStateText();
    REQUIRE(s.find("deferred results ") != std::string::npos);
    return s.find("deferred results 0") == std::string::npos || s.find("topology taken") == std::string::npos;
  };
  REQUIRE(waiting());
  const uint64_t wakeups = p.link->workerWakeups();
  std::this_thread::sleep_for(std::chrono::milliseconds(1000));
  CHECK(p.link->workerWakeups() == wakeups);

  p.link->unpark();
  p.link->engine().audioOnline();
  const auto end = Clock::now() + std::chrono::seconds(10);
  while (waiting() && Clock::now() < end) {
    (void)p.run(0.005);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  (void)p.run(0.05);
  CHECK_FALSE(waiting());
  CHECK(p.link->lastError() == "");
  p.link->play(0);
  CHECK(p.run(0.5) > 0.01f);
}

TEST_CASE("TB.8 unpark: a sample the shown project took from memory comes back while there is room, and its copies with it") {
  LocalData local;
  auto wav = [&](const char* name) {  // 6 s of stereo at 44.1 kHz: 2.1 MB
    const fs::path p = local.dir / name;
    std::vector<std::vector<float>> w(2, std::vector<float>(6 * 44100));
    for (size_t i = 0; i < w[0].size(); ++i) w[0][i] = w[1][i] = 0.5f * std::sin(0.03f * static_cast<float>(i % 44100));
    REQUIRE(media::writeWav(p, w, 44100).ok());
    return p;
  };
  media::PoolConfig pc;
  pc.budget = std::make_shared<media::PoolBudget>(9u << 20);
  pc.headFrames = 4096;
  pc.decodedCacheDir = local.dir / "cache";
  Project p(false, 50.0f, false, pc);
  auto& ids = p.f.store.ids();
  const doc::SampleProbeFn probe = [](std::string_view) -> Result<doc::SampleProbe> { return doc::SampleProbe{6 * 44100, 44100.0, 2}; };
  const std::u8string file = wav("a.wav").u8string();
  auto ref = doc::makeSampleRef(ids, std::string(file.begin(), file.end()), {}, probe);  // (the link has no project folder: an absolute path)
  REQUIRE(ref.ok());
  auto tr = doc::ops::createTrack(*p.f.snap(), ids, doc::TrackKind::Audio, p.f.lead, "Loop");
  REQUIRE(tr.ok());
  REQUIRE(p.f.store.dispatch(tr->command).ok());
  const doc::ops::NewAudioClip clip[] = {{tr->tracks.at(0), 0, ref->id, {}}};
  auto add = doc::ops::addAudioClips(*p.f.snap(), ids, std::span<const doc::SampleRef>(&*ref, 1), clip);
  REQUIRE(add.ok());
  REQUIRE(p.f.store.dispatch(add->command).ok());
  REQUIRE(p.link->waitForSamples(30.0));
  REQUIRE(p.link->audioImage() != nullptr);
  REQUIRE(p.link->audioImage()->numSamples() == 1);
  const media::SampleRef s = p.link->audioImage()->sample(0).pooled;
  REQUIRE(s != nullptr);
  REQUIRE_FALSE(s->view().streamed());
  REQUIRE(s->atRate() != nullptr);  // (the engine runs at 48 kHz)
  p.link->park({});
  {
    EpochReclaimer reclaimer(1);
    pc.reclaimer = &reclaimer;
    media::SamplePool shown(pc);  // the other project's
    std::vector<media::SampleRef> loaded;
    for (const char* name : {"b.wav", "c.wav", "d.wav", "e.wav"}) {
      auto l = shown.load(wav(name));
      REQUIRE(l.ok());
      loaded.push_back(*l);
    }
    CHECK(s->view().streamed());
    CHECK(s->atRate() == nullptr);
  }  // (closed)
  p.link->unpark();
  REQUIRE(p.link->waitForSamples(30.0));
  CHECK_FALSE(s->view().streamed());
  CHECK(s->atRate() != nullptr);
  CHECK(p.link->samplePool().stats().streamedSamples == 0);
}

TEST_CASE("TB.4 perf: what a parked project costs" * doctest::test_suite("perf")) {
  auto privateMb = [] {
    PROCESS_MEMORY_COUNTERS_EX m{};
    m.cb = sizeof m;
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof m);
    return static_cast<double>(m.PrivateUsage) / (1024.0 * 1024.0);
  };
  auto cpuMs = [] {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    auto t = [](FILETIME f) { return static_cast<double>((uint64_t{f.dwHighDateTime} << 32) | f.dwLowDateTime) / 1e4; };
    return t(k) + t(u);
  };
  std::vector<std::unique_ptr<Project>> all;
  all.push_back(std::make_unique<Project>(true, 50.0f, true));  // (what the first one loads once stays out of it)
  REQUIRE(all[0]->link->waitForJit(60.0));
  double mb0 = privateMb();
  for (int i = 0; i < 2; ++i) {  // of it: the link alone, before any unit is compiled by the JIT
    LinkConfig c;
    c.jit = false;
    c.compileThread = false;
    const double m = privateMb();
    auto l = ProjectLink::create(c, doc::DocumentStore{playback_fixture::unwiredDefaultProject()}.current());
    REQUIRE(l.ok());
    MESSAGE("an empty link without the JIT: " << privateMb() - m << " MB private");
  }
  mb0 = privateMb();
  for (int i = 0; i < 4; ++i) {
    all.push_back(std::make_unique<Project>(true, 50.0f, true));
    REQUIRE(all.back()->link->waitForJit(60.0));
  }
  for (auto& p : all) {
    (void)p->run(0.05);
    p->link->park([&] { p->link->engine().audioOffline(); });
    REQUIRE(p->link->waitSettled(20.0));
  }
  const double mb = (privateMb() - mb0) / 4.0;
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  const double t0 = cpuMs();
  std::this_thread::sleep_for(std::chrono::seconds(3));
  const double cpu = (cpuMs() - t0) / 3000.0 / 5.0;
  MESSAGE("a parked project (5 tracks): " << mb << " MB private, " << cpu * 100.0 << " % of a core");
  CHECK(cpu < 0.002);
}
