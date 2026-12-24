// AF.4 (docs/plans/AF.md): the policy on the user's own songs. Two links play the same song in step: one whose heavy
// tracks fall asleep by themselves, by the policy's clock, one where none does. Printed: what falls asleep and when, the CPU
// of both, what the renders take, why a heavy track stays live, both kinds of wake, the difference in dB.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../user_projects.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/parallel_test.h"
#include "pq/document/serialize.h"
#include "pq/jit/compiler.h"

using namespace pq;
using namespace pq::doc;
namespace fs = std::filesystem;
using Link = app::ProjectLink;
using State = Link::TrackSleepState;

namespace {

constexpr uint32_t kBlock = 256;
constexpr double kSr = 48000.0;
double gSongClock = 0.0;  // the policy's

double dbOf(double x, double ref) { return 20.0 * std::log10(std::max(x, 1e-30) / std::max(ref, 1e-30)); }

// The bar (of the first 400) that the most active clips cover.
int64_t busiestBar(const Project& p) {
  int64_t best = 0;
  size_t most = 0;
  for (int64_t bar = 0; bar < 400; ++bar) {
    const Ticks at = p.timeline->sigMap.barToTicks(bar);
    size_t n = 0;
    forEachTrack(p, [&](const Track& t, const Track*) {
      for (const ClipSlot& s : t.clips)
        n += s.start() <= at && at < s.end() && s.active() && (s.isAudio() || s.clip->notes.size() > 0) ? 1u : 0u;
    });
    if (n > most) most = n, best = bar;
  }
  return best;
}

struct Null {
  double peak = 0.0, diff = 0.0;  // of the live link; |sleeping - live|
  void add(const float* x, const float* y) {
    for (uint32_t f = 0; f < kBlock; ++f) {
      peak = std::max(peak, std::fabs(static_cast<double>(y[f])));
      diff = std::max(diff, std::fabs(static_cast<double>(x[f]) - y[f]));
    }
  }
  double db() const { return dbOf(diff, peak); }
};

struct Watch {
  TrackId id;
  std::string name;
  Null null;
};

struct Song {
  std::unique_ptr<Link> a, b;  // a: the policy is on; b: it is off
  std::vector<Watch> tracks;
  Null master;
  double cpu[2] = {0.0, 0.0}, slowest[2] = {0.0, 0.0}, energy = 0.0, meter = 0.0, meterFrames = 0.0;  // s
  int64_t time = 0, frames = 0, paceTime = 0;
  std::chrono::steady_clock::time_point paceFrom{};
  uint32_t k = 0;

  void reset() {
    for (Watch& w : tracks) w.null = {};
    master = {};
    cpu[0] = cpu[1] = slowest[0] = slowest[1] = energy = 0.0;
    frames = 0;
  }
  void one(Link& x, int i, std::vector<float>& l, std::vector<float>& r) {
    float* out[2] = {l.data(), r.data()};
    engine::AudioBlock ab;
    ab.out = out;
    ab.numOut = 2;
    ab.frames = kBlock;
    ab.frameTime = time;
    const auto t0 = std::chrono::steady_clock::now();
    {
      const DenormalGuard dg;  // as on an audio thread
      x.engine().process(ab);
    }
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    cpu[i] += s;
    slowest[i] = std::max(slowest[i], s);
    if (i == 0) meter += s, meterFrames += kBlock;
  }
  void run(double seconds) {
    static std::vector<float> la(kBlock), ra(kBlock), lb(kBlock), rb(kBlock);
    for (uint32_t n = static_cast<uint32_t>(seconds * kSr / kBlock) + 1; n > 0; --n, ++k) {
      if (k % 2 == 0) one(*a, 0, la, ra);  // (in turns: the second finds what both read in the cache)
      one(*b, 1, lb, rb);
      if (k % 2 != 0) one(*a, 0, la, ra);
      time += kBlock, frames += kBlock;
      gSongClock += kBlock / kSr;
      master.add(la.data(), lb.data());
      master.add(ra.data(), rb.data());
      for (const float x : lb) energy += static_cast<double>(x) * x;
      for (Watch& w : tracks)
        for (uint16_t c = 0; c < 2; ++c)
          w.null.add(a->engine().program()->bus(a->trackOutBus(w.id), c), b->engine().program()->bus(b->trackOutBus(w.id), c));
      if (k % 4 == 0) {
        (void)a->playhead();
        (void)b->playhead();
        (void)b->readTrackCosts();
        if (busy()) {
          wait();
          paceFrom = {};
        }
        // Twice as fast as it sounds, no faster: streamed samples must keep up, and costs are smoothed in wall time.
        const auto now = std::chrono::steady_clock::now();
        if (paceFrom == std::chrono::steady_clock::time_point{}) paceFrom = now, paceTime = time;
        else std::this_thread::sleep_until(paceFrom + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                                          std::chrono::duration<double>(static_cast<double>(time - paceTime) / kSr / 2.0)));
      }
    }
  }
  bool busy() const {
    return std::any_of(tracks.begin(), tracks.end(), [&](const Watch& w) { return a->trackSleep(w.id).state == State::Rendering; });
  }
  // A render runs in wall time, the song does not.
  void wait() { REQUIRE(a->waitForFreeze(900.0)); }
  double load(int i) const { return 100.0 * cpu[i] * kSr / static_cast<double>(std::max<int64_t>(frames, 1)); }
  double rms() const { return std::sqrt(energy / static_cast<double>(std::max<int64_t>(frames, 1))); }
  State state(TrackId t) const { return a->trackSleep(t).state; }
};

float number(const char* name, float other) {
  const char* s = std::getenv(name);
  return s != nullptr ? static_cast<float>(std::atof(s)) : other;
}

// The end of the last bar with content, at most 8 bars from `bar`: a loop over empty bars would measure silence.
Ticks lastBarEnd(const Project& p, int64_t bar) {
  Ticks last = 0;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const ClipSlot& s : t.clips)
      if (s.isAudio() || !s.clip->notes.empty()) last = std::max(last, s.start() + s.length());
  });
  int64_t to = bar + 1;
  while (to < bar + 8 && p.timeline->sigMap.barToTicks(to) < last) ++to;
  return p.timeline->sigMap.barToTicks(to);
}

}  // namespace

// The song with the Delay Tap network; PQ_AF_SONGS=1: the newest state of every song; PQ_AF_ONLY=<part of a folder's name>.
// PQ_AF_TRACK / PQ_AF_PROJECT: other thresholds (%); PQ_AF_LOOP=0: the song plays on instead of up to 8 bars in a loop.
// A copy of the project is played, the renders go to a folder of the test's own.
TEST_CASE("AF.4 songs: the policy on the user's songs, against the same song live" * doctest::test_suite("slow")) {
  const ScopedParallelTestDefault serial(nullptr);  // costs of one thread, as the meter counts them
  const char* only = std::getenv("PQ_AF_ONLY");
  const bool every = std::getenv("PQ_AF_SONGS") != nullptr;
  const bool looped = number("PQ_AF_LOOP", 1.0f) != 0.0f;
  const Link::AutoSleep on{.on = true, .trackPercent = number("PQ_AF_TRACK", 0.3f), .projectPercent = number("PQ_AF_PROJECT", 40.0f)};
  auto folder = [](const std::string& d) { return fs::path(d).filename().string(); };
  std::vector<std::string> dirs = pq::test::userProjectDirs();
  std::stable_sort(dirs.begin(), dirs.end(), [&](const std::string& a, const std::string& b) { return folder(a) > folder(b); });
  auto made = jit::Compiler::create({});
  REQUIRE(made.ok());
  const fs::path root = fs::temp_directory_path() / "pq_test_af4";
  std::vector<std::vector<std::string>> known;
  size_t played = 0;
  for (const std::string& from : dirs) {
    if (from.find(only != nullptr ? only : every ? "" : "2026-12-16_17-10-24") == std::string::npos) continue;
    auto first = loadProject(from);
    if (!first.ok()) continue;
    std::vector<std::string> clips;
    forEachTrack(*first->project, [&](const Track& t, const Track*) {
      for (const ClipSlot& s : t.clips)
        clips.push_back(std::to_string(t.id.value) + "/" + std::to_string(s.start()) + "/" + std::to_string(s.length()) + "/" +
                        std::to_string(s.isAudio() ? 0 : s.clip->notes.size()) + s.name());
    });
    if (clips.empty()) continue;
    std::sort(clips.begin(), clips.end());
    if (std::any_of(known.begin(), known.end(), [&](const std::vector<std::string>& s) {
          std::vector<std::string> both;
          std::set_intersection(s.begin(), s.end(), clips.begin(), clips.end(), std::back_inserter(both));
          return 2 * both.size() >= std::max(s.size(), clips.size());
        }))
      continue;
    known.push_back(std::move(clips));

    const std::string name = folder(from);
    CAPTURE(name);
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    fs::copy(from, root / "song", fs::copy_options::recursive);
    auto loaded = loadProject((root / "song").string());
    REQUIRE(loaded.ok());
    DocumentStore store(loaded->project);
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    const Project& p = *loaded->project;
    const int64_t bar = busiestBar(p);
    const Ticks at = p.timeline->sigMap.barToTicks(bar), end = lastBarEnd(p, bar);
    const double lap = static_cast<double>(p.timeline->tempoMap.ticksToSamples(end, kSr) - p.timeline->tempoMap.ticksToSamples(at, kSr)) / kSr;
    gSongClock = 0.0;
    Song s;
    for (std::unique_ptr<Link>* l : {&s.a, &s.b}) {
      app::LinkConfig c;
      c.compileThread = false;
      c.sleepAfterMs = 0.0f;
      c.freeze = true;
      c.jitBackend = compile::jitUnitBackend(made->get(), true);
      c.jitThreads = 2;
      c.blockFrames = kBlock;
      c.projectDir = (root / "song").string();
      c.sleepDir = (root / "renders").string();
      c.policyClock = [] { return gSongClock; };
      auto link = Link::create(c, loaded->project);
      REQUIRE_MESSAGE(link.ok(), (link.ok() ? std::string() : link.error().message));
      *l = std::move(link.value());
      REQUIRE((*l)->waitForJit(300.0));
      if (looped) (*l)->setLoop({at, end, true});
    }
    const ListenerId sub = store.subscribe([&](const StoreEvent& e) {
      s.a->onDocumentChange(e);
      s.b->onDocumentChange(e);
    });
    s.a->setEngineLoad([&s] {
      const double x = s.meterFrames > 0.0 ? 100.0 * s.meter * kSr / s.meterFrames : -1.0;
      s.meter = s.meterFrames = 0.0;
      return x;
    });
    s.a->play(at);
    s.b->play(at);
    s.run(6.0);  // the costs settle
    for (const auto& w : s.a->readTrackAwake()) s.tracks.push_back({w.track, findTrackPtr(p, w.track)->name, {}});
    s.reset();
    if (on.trackPercent < 1000.0f) s.a->setAutoSleep(on);  // (1000: the policy is off, what is left is the links' own difference)
    std::map<uint32_t, double> slept;
    std::map<uint32_t, Link::TrackSleep> how;
    double heavyClock = 0.0, falling = -400.0;
    std::string apart;  // where the two links played something else before anything slept
    // 0.25 s of song and 0.75 s of nothing for every second of the policy: 260 s of it (without the loop 4.75 s: a short song
    // would be over; and 15 min: a song is asked for after one and a half times its length).
    for (const double start = gSongClock; gSongClock - start < (looped ? 260.0 : 900.0);) {
      s.run(0.25);
      gSongClock += looped ? 0.75 : 4.75;
      heavyClock = gSongClock - start;
      if (s.master.peak > 1e-3) falling = std::max(falling, s.master.db());
      if (s.master.peak > 1e-3 && s.master.db() > -55.0 && slept.empty()) {
        char text[80];
        std::snprintf(text, sizeof text, " %.0f s: %.1f dB", heavyClock, s.master.db());
        apart += text;
        for (const Watch& w : s.tracks)
          if (w.null.db() > -55.0 && w.null.peak > 1e-3) apart += " " + w.name + (s.a->trackSleep(w.id).why.empty() ? "" : " (" + s.a->trackSleep(w.id).why + ")");
        apart += ";";
      }
      s.reset();
      for (const Watch& w : s.tracks) {
        const auto x = s.a->trackSleep(w.id);
        if (x.state == State::Asleep && slept.try_emplace(w.id.value, heavyClock).second) how[w.id.value] = x;
      }
    }
    if (!apart.empty()) std::printf("AF4 %s: the links differ with nothing asleep:%s\n", name.c_str(), apart.c_str());
    s.reset();
    s.run(looped ? lap * std::max(1.0, std::ceil(8.0 / lap)) : 8.0);  // whole laps: every note, and what follows the last
    std::map<uint32_t, float> cost;  // of the live link
    for (const auto& c : s.b->readTrackCosts()) cost[c.track.value] = c.percent;
    if (!(s.rms() > 1e-4)) {
      std::printf("AF4 %s: silent at bar %lld, left out\n", name.c_str(), static_cast<long long>(bar + 1));
      store.unsubscribe(sub);
      continue;
    }
    ++played;
    const uint64_t disk = s.a->sleepDiskBytes().value_or(0);
    std::printf("AF4 %s: bar %lld, a loop of %.1f s, rms %.1f dB, CPU live %.2f %%, with sleepers %.2f %%; %zu asleep, %.1f MB; master differs %.1f dB (while falling asleep %.1f dB)\n",
                name.c_str(), static_cast<long long>(bar + 1), looped ? lap : 0.0, dbOf(s.rms(), 1.0), s.load(1), s.load(0), slept.size(),
                static_cast<double>(disk) / 1e6, s.master.db(), falling);
    if (!slept.empty()) CHECK(s.master.db() <= -55.0);
    std::map<uint32_t, uint32_t> why;
    for (const auto& w : s.a->readTrackAwake()) why[w.track.value] = w.why;
    std::vector<TrackId> asleep;
    for (const Watch& w : s.tracks) {
      const auto x = s.a->trackSleep(w.id);
      if (x.state == State::Asleep) {
        asleep.push_back(w.id);
        const auto& h = how[w.id.value];
        std::printf("AF4   ASLEEP %5.2f %% %s: after %.0f s; %.1f s of song in %.2f s, %u laps; build %.1f ms, clear %.1f ms; bus %.1f dB (peak %.3f)\n",
                    cost[w.id.value], w.name.c_str(), slept[w.id.value], h.stats.seconds, h.renderSeconds, h.stats.laps, h.buildMs, h.clearMs,
                    w.null.db(), w.null.peak);
      } else if (cost[w.id.value] >= app::SleepPolicy::kMutedShare * on.trackPercent) {
        std::string t;
        for (uint32_t k = 0; k < static_cast<uint32_t>(app::StayLive::Count); ++k)
          if ((why[w.id.value] >> k & 1u) != 0) t += (t.empty() ? "" : ", ") + std::string(app::toText(static_cast<app::StayLive>(k)));
        std::printf("AF4   LIVE   %5.2f %% %s: %s%s%s%s\n", cost[w.id.value], w.name.c_str(), t.empty() ? "under the threshold" : t.c_str(),
                    x.why.empty() ? "" : " (asked: ", x.why.c_str(), x.why.empty() ? "" : ")");
      }
    }
    std::fflush(stdout);
    if (!asleep.empty()) {
      // A calm wake (it is selected, opened, armed): the longest of the song's.
      s.a->setAutoSleep({});
      s.reset();
      std::map<uint32_t, double> took;
      double t = 0.0;
      for (; t < 90.0 && took.size() < asleep.size(); t += 0.05) {
        s.run(0.05);
        for (const TrackId x : asleep)
          if (s.state(x) == State::Live) took.try_emplace(x.value, t + 0.05);
      }
      double most = 0.0;
      for (const auto& [id, x] : took) most = std::max(most, x);
      std::printf("AF4   WAKE calm: %zu of %zu, the longest %.2f s; master %.1f dB; slowest block %.2f ms (live %.2f ms)\n", took.size(), asleep.size(),
                  most, s.master.db(), 1e3 * s.slowest[0], 1e3 * s.slowest[1]);
      CHECK(took.size() == asleep.size());
      // Asleep again (the renders are found), then an edit of the dearest one, which nobody selected.
      std::sort(asleep.begin(), asleep.end(), [&](TrackId x, TrackId y) { return cost[x.value] > cost[y.value]; });
      const TrackId dear = asleep.front();
      const bool ready = s.a->requestSleep(dear);
      for (double w = 0.0; ready && w < 120.0 && s.state(dear) != State::Asleep; w += 0.1) s.run(0.1);
      if (s.state(dear) == State::Asleep && findTrackPtr(p, dear)->kind == TrackKind::Midi) {
        const bool cached = s.a->trackSleep(dear).cached;
        const Watch* w = &*std::find_if(s.tracks.begin(), s.tracks.end(), [&](const Watch& x) { return x.id == dear; });
        s.reset();
        s.run(4.0);
        const double level = w->null.peak;  // against that, not the level of 50 ms: a rest is no difference
        const auto t0 = std::chrono::steady_clock::now();
        // (a clip far away: the track is edited, what it plays here is not)
        REQUIRE(store.dispatch(AddClip{dear, playback_fixture::clip(store.ids(), p.timeline->sigMap.barToTicks(2000), kTicksPerWhole,
                                                                    {playback_fixture::note(store.ids(), 0, kPpq, 0)}, "far")}).ok());
        s.a->flush();
        s.b->flush();
        const double flushMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        double live = -1.0, close = 0.0, near = 0.0, worst = -400.0;
        s.reset();
        double slowest = 0.0;
        for (double x = 0.05; x < 20.0; x += 0.05) {
          s.run(0.05);
          slowest = std::max(slowest, s.slowest[0]);
          if (live < 0.0 && s.state(dear) == State::Live) live = x;
          const double db = dbOf(w->null.diff, level);
          if (x < 1.0) worst = std::max(worst, db);
          if (db > -60.0) close = x;
          if (db > -30.0) near = x;
          if (std::getenv("PQ_AF_TRACE") != nullptr && db > -60.0)
            std::printf("AF4     %.2f s: %.1f dB (live %.1f dB)\n", x, db, dbOf(w->null.peak, level));
          s.reset();
        }
        std::printf("AF4   EDIT %s (render %s): live again after %.2f s, flush of both links %.1f ms; first second worst %.1f dB, under -30 dB after %.2f s, under -60 dB after %.2f s; slowest block %.2f ms\n",
                    w->name.c_str(), cached ? "found" : "made again", live, flushMs, worst, near, close, 1e3 * slowest);
        CHECK(live >= 0.0);
        CHECK(live < 1.0);
      } else {
        std::printf("AF4   EDIT not tried: %s\n", ready ? "an audio track, or not asleep again" : s.a->trackSleep(dear).why.c_str());
      }
    }
    if (s.a->diskUnderruns() + s.b->diskUnderruns() > 0)
      std::printf("AF4   streams too late for this pace: %llu / %llu\n", static_cast<unsigned long long>(s.a->diskUnderruns()),
                  static_cast<unsigned long long>(s.b->diskUnderruns()));
    std::fflush(stdout);
    store.unsubscribe(sub);
  }
  std::error_code ec;
  fs::remove_all(root, ec);
  if (played == 0) MESSAGE("no user projects (bug_reports/*/project.pqd): skipped");
}
