// VS.26: the playhead between two reports (pq/app/playhead_clock.h), against the engine's own timeline. A made-up device
// calls it (blocks of 256 to 2048 frames, on time or late, two at once, with gaps), a made-up display asks for the place at
// 60 or 144 Hz, and what is shown is compared with what the timeline played: at every frame of the display less than 2 ms
// beside it, whatever happens to the transport, and while it plays on as far on from the frame before as time went by.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "pq/app/playhead_clock.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/time.h"
#include "pq/engine/host_clock.h"
#include "pq/engine/timeline.h"
#include "pq/ui/frame_pacer.h"

namespace {

namespace e = pq::engine;
using pq::app::PlayheadClock;
using pq::kPpq;
using pq::TempoMap;
using pq::Ticks;
using Kind = e::TransportCommandKind;

constexpr Ticks kBar = 4 * kPpq;
constexpr double kStart = 5.0e4;  // seconds: the host's clock when the stream starts (a PC that is on for half a day)

struct Rig {
  // --- the device ---
  double sampleRate = 48000.0;
  uint32_t device = 512, block = 256;             // frames of a callback, of an engine block
  std::function<double(uint64_t)> late;           // seconds the n-th callback comes after its time
  double mean = 0.0;                              // ... on average: the line the playhead can follow
  double drift = 0.0;                             // of the device's clock against the host's
  // --- the engine ---
  std::unique_ptr<e::Timeline> tl;
  e::HostClock host;
  uint64_t calls = 0;
  int64_t frames = 0;    // rendered
  double gaps = 0.0;     // seconds the stream stood still so far
  struct Run {           // what the timeline played
    int64_t frame;
    uint32_t len;
    double song;         // seconds into the song under `map`
    std::shared_ptr<const TempoMap> map;
    bool counting;
    double time;         // host time of its first frame, on the line
  };
  std::vector<Run> runs;
  std::shared_ptr<const TempoMap> played = std::make_shared<TempoMap>();  // the engine's map
  // --- the port ---
  PlayheadClock clock;
  std::shared_ptr<const TempoMap> map = played;   // the document's
  uint64_t posted = 0;
  e::TransportReport report;
  PlayheadClock::Real optimistic;
  struct Jump {
    std::optional<Ticks> to;                      // (none: a stop)
    double plays = 1e300, heard = 1e300;          // when the first block that knows of it plays, and when it was made (host time)
  };
  std::vector<Jump> jumps{{0, 0.0, 0.0}};
  std::vector<double> stalls;                     // when the stream stood still, and when it went on

  void begin() {
    e::TimelineConfig c;
    c.sampleRate = sampleRate;
    c.maxBlockFrames = block;
    c.reportEveryFrames = block;
    c.reportCapacity = 1024;
    tl = std::make_unique<e::Timeline>(c);
    host.prepare(1e7, sampleRate);
  }
  double rate() const { return sampleRate * (1.0 + drift); }
  double timeOf(int64_t frame) const { return kStart + gaps + static_cast<double>(frame) / rate(); }
  double nextCall() const { return timeOf(frames) + (late ? late(calls) : 0.0); }

  void callback() {
    if (jumps.back().heard > 1e299) jumps.back().heard = nextCall(), jumps.back().plays = timeOf(frames) + mean;
    const auto stamp = static_cast<int64_t>(std::llround(nextCall() * 1e7));
    const int64_t first = frames;
    for (uint32_t off = 0; off < device; off += block) {
      const uint32_t n = std::min(block, device - off);
      {
        pq::RtScope rt;
        host.update(stamp, first);
        tl->setHostTime(host.hostAt(frames), host.lateFrames());
        tl->process(frames, n);
      }
      for (const e::TransportRun& r : tl->runs())
        runs.push_back({frames + r.frame, r.len, r.kind == e::TransportRun::CountIn ? 0.0 : static_cast<double>(r.pos) / sampleRate, played,
                        r.kind == e::TransportRun::CountIn, timeOf(frames + r.frame) + mean});
      frames += n;
    }
    ++calls;
  }

  PlayheadClock::Real real() {
    e::TransportReport r;
    while (tl->poll(r)) {
      report = r;
      clock.report(r);
    }
    if (report.commands >= posted) return {report.tick, report.playing || report.countingIn};
    return optimistic;
  }

  void post(e::TransportCommand c, std::optional<PlayheadClock::Real> then, bool holds = false) {
    const PlayheadClock::Real now = real();
    REQUIRE(tl->post(c));
    ++posted;
    clock.posted(posted, then.has_value(), holds);
    optimistic = then.value_or(now);
    if (then) jumps.push_back({holds ? std::nullopt : std::optional<Ticks>(then->tick)});
  }
  void play(Ticks from, uint8_t countIn = 0) {
    e::TransportCommand c;
    c.kind = Kind::Play, c.tick = from, c.countInBars = countIn;
    post(c, PlayheadClock::Real{from, true});
  }
  void locate(Ticks to) {
    e::TransportCommand c;
    c.kind = Kind::Locate, c.tick = to;
    post(c, PlayheadClock::Real{to, real().running});
  }
  void stop() {
    e::TransportCommand c;
    c.kind = Kind::Stop;
    post(c, PlayheadClock::Real{real().tick, false}, true);
  }
  void loop(Ticks from, Ticks to, bool on = true) {
    e::TransportCommand c;
    c.kind = Kind::SetLoop, c.loopEnabled = on, c.loopStart = from, c.loopEnd = to;
    post(c, std::nullopt);
  }
  void tempo(std::vector<pq::TempoPoint> points) {
    auto t = e::TempoImage::create(points, {});
    REQUIRE(t.ok());
    map = std::make_shared<TempoMap>((*t)->tempo());
    REQUIRE(tl->publishTempo(std::move(*t)));
    nextMap = map;
  }
  std::shared_ptr<const TempoMap> nextMap;

  // Renders what the device has asked for by then.
  void until(double t) {
    while (nextCall() <= t) {
      if (nextMap) played = std::exchange(nextMap, nullptr);
      callback();
    }
  }
  // The device hears nothing from the PC for a while (the n callbacks it asked for never come).
  void stall(double t, uint32_t n) {
    stalls.push_back(t);
    gaps += static_cast<double>(n) * static_cast<double>(device) / rate();
    stalls.push_back(timeOf(frames));
  }
  // What plays at host time t: a tick (none: nothing does). While it counts in: where it will start.
  std::optional<double> at(double t, const Jump& j) const {
    const auto it = std::upper_bound(runs.begin(), runs.end(), t, [](double x, const Run& r) { return x < r.time; });
    if (it == runs.begin()) return std::nullopt;
    const Run& r = *std::prev(it);
    if (r.counting) return static_cast<double>(*j.to);
    return r.map->secondsToTicks(r.song + std::min((t - r.time) * (1.0 + drift), static_cast<double>(r.len) / sampleRate));
  }
};

// The display: its passes, the loop's wake-ups after them, and what it is shown.
struct Seen {
  double time;     // the frame's time (host, seconds)
  double asked;    // when it was drawn
  Ticks tick;
  double song;     // the same in seconds, under the document's map
  double jumpsIn;
  std::shared_ptr<const TempoMap> map;
  size_t jump;     // the last one posted by then
  bool running;
  double rendered;  // seconds into the song: how far the engine was
};
struct Display {
  Rig& r;
  double hz = 144.0, wake = 0.0003;  // how late the loop wakes up after a pass, at most
  std::mt19937 rng{5};
  pq::ui::FrameClock grid;
  int64_t frame = 0;
  std::vector<Seen> seen;

  double period() const { return 1.0 / hz; }
  template <class F>
  void run(double seconds, F&& before) {
    const auto n = static_cast<int64_t>(std::llround(seconds * hz));
    for (int64_t k = 0; k < n; ++k, ++frame) {
      const double pass = kStart + 0.0013 + static_cast<double>(frame) * period();
      const double back = pass + std::uniform_real_distribution<>(0.0, wake)(rng), now = back + 0.0002;
      r.until(now);
      before(now);
      const double t = grid.at(now - kStart, period(), back - kStart) + kStart;
      const PlayheadClock::Real real = r.real();
      PlayheadClock::Place p;
      {
        pq::RtScope rt;  // (nothing is allocated)
        p = r.clock.at(static_cast<int64_t>(std::llround(t * 1e7)), real, *r.map, r.sampleRate, r.block);
      }
      seen.push_back({t, now, p.tick, r.map->ticksToSeconds(p.tick), p.jumpsIn, r.map, r.jumps.size() - 1, real.running, static_cast<double>(r.tl->songSample()) / r.sampleRate});
    }
  }
  void run(double seconds) {
    run(seconds, [](double) {});
  }
};

// How far beside what plays a frame was, in seconds: of all that plays within 2 ms of its time, the nearest (so a loop's
// jump may come 2 ms off its moment, not more).
double beside(const Rig& r, const Seen& s) {
  const Rig::Jump& j = r.jumps[s.jump];
  if (s.asked < j.heard || s.time < j.plays)  // it waits there until its block plays
    return j.to ? std::fabs(s.song - s.map->ticksToSeconds(*j.to)) : 0.0;
  double best = 1e300;
  for (int k = 0; k <= 80; ++k) {
    const double off = (k % 2 != 0 ? 1.0 : -1.0) * static_cast<double>((k + 1) / 2) * 0.00005;
    if (const auto want = r.at(s.time + off, j)) {
      const double way = std::fabs(s.song - s.map->ticksToSeconds(static_cast<Ticks>(std::llround(*want))));
      if (way < 0.00015) return std::fabs(off) + way;  // (half a step of `off` and the ticks' rounding)
      best = std::min(best, way + 0.002);
    }
  }
  return best;
}

double pairs(uint64_t n, double seconds) { return n % 2 == 0 ? 0.95 * seconds : 0.0; }  // every other one with the next

struct Case {
  double sampleRate;
  uint32_t device, block;
  bool two;  // two callbacks at once
  double hz;
};
std::vector<Case> cases() {
  std::vector<Case> out;
  for (const double hz : {60.0, 144.0})
    for (const auto& [sr, device, block] : {std::tuple{48000.0, 256u, 256u}, {48000.0, 480u, 240u}, {48000.0, 512u, 256u}, {44100.0, 1024u, 256u}, {96000.0, 2048u, 256u}, {48000.0, 2048u, 256u}})
      for (const bool two : {false, true}) out.push_back({sr, device, block, two, hz});
  return out;
}
void set(Rig& r, const Case& c, std::mt19937& rng) {
  r.sampleRate = c.sampleRate, r.device = c.device, r.block = c.block;
  r.drift = 60e-6;
  const double each = static_cast<double>(c.device) / c.sampleRate;
  if (c.two) {
    r.late = [each](uint64_t n) { return pairs(n, each); };
    r.mean = 0.475 * each;
  } else {  // up to a ms after its time, whatever the callback
    auto by = std::make_shared<std::vector<double>>();
    for (int i = 0; i < 40000; ++i) by->push_back(std::uniform_real_distribution<>(0.0, 0.001)(rng));
    r.late = [by](uint64_t n) { return (*by)[n % by->size()]; };
    r.mean = 0.0005;
  }
  r.begin();
}

}  // namespace

TEST_CASE("playhead clock: it moves on every frame, evenly, whatever the callbacks do") {
  double most = 0.0, least = 0.0;
  for (const Case& c : cases()) {
    CAPTURE(c.sampleRate);
    CAPTURE(c.device);
    CAPTURE(c.two);
    CAPTURE(c.hz);
    std::mt19937 rng(3);
    Rig r;
    set(r, c, rng);
    Display d{r, c.hz};
    d.run(2.0);  // the stream runs before anybody presses Play
    r.play(kBar);
    d.seen.clear();
    d.run(6.0);
    r.until(d.seen.back().asked + 0.2);  // (what plays at the last frame's time, for the comparison)
    double worst = 0.0, uneven = 0.0, ahead = 0.0;
    size_t steps = 0;
    for (size_t i = 0; i < d.seen.size(); ++i) {
      const Seen& s = d.seen[i];
      worst = std::max(worst, beside(r, s));
      if (s.time < r.jumps.back().plays + 0.1) continue;
      ahead = std::max(ahead, s.song - s.rendered);
      uneven = std::max(uneven, std::fabs((s.song - d.seen[i - 1].song) / d.period() - 1.0));
      ++steps;
    }
    CHECK(ahead < (c.two ? 0.5 * static_cast<double>(c.device) / c.sampleRate : 0.001) + 0.002);
    CHECK(steps > static_cast<size_t>(5.8 * c.hz));
    CHECK(worst < 0.0005);
    CHECK(uneven < 0.02);
    most = std::max(most, worst), least = std::max(least, uneven);
  }
  MESSAGE("at most " << most * 1e3 << " ms beside what plays, every step a frame's time within " << least * 100.0 << " %");
}

namespace {

// Everything the transport can do, on one device and display; every frame is checked.
double through(const Case& c, uint32_t seed, double seconds) {
  std::mt19937 rng(seed);
  const auto any = [&](double a, double b) { return std::uniform_real_distribution<>(a, b)(rng); };
  const auto tick = [&](double bars) { return static_cast<Ticks>(any(0.0, bars * static_cast<double>(kBar))); };
  Rig r;
  set(r, c, rng);
  Display d{r, c.hz};
  d.run(1.5);
  d.seen.clear();
  double next = 0.0;
  std::vector<double> edits;  // when a loop or a tempo was set
  d.run(seconds, [&](double now) {
    if (now < next) return;
    next = now + (any(0.0, 1.0) < 0.2 ? any(0.0, 0.03) : any(0.1, 1.5));
    const bool running = r.real().running;
    switch (static_cast<int>(any(0.0, 8.0))) {
      case 0: case 1:
        if (running) r.stop();
        else r.play(tick(8.0));
        break;
      case 2: r.play(tick(8.0), any(0.0, 1.0) < 0.5 ? uint8_t{1} : uint8_t{0}); break;
      case 3: r.locate(tick(8.0)); break;
      case 4: case 5: {
        const Ticks a = tick(4.0);
        r.loop(a, a + static_cast<Ticks>(any(0.02, 1.5) * static_cast<double>(kBar)));  // (down to 40 ms)
        edits.push_back(now);
        break;
      }
      case 6:
        r.loop(0, kBar, false);
        edits.push_back(now);
        break;
      default: {
        std::vector<pq::TempoPoint> p{{0, any(60.0, 200.0), pq::TempoCurve::Step}};
        if (any(0.0, 1.0) < 0.5) p[0].curve = pq::TempoCurve::Linear, p.push_back({4 * kBar, any(60.0, 200.0), pq::TempoCurve::Step});
        r.tempo(p);
        edits.push_back(now);
        break;
      }
    }
  });
  r.until(d.seen.back().asked + 0.2);
  const double each = static_cast<double>(c.device) / c.sampleRate;
  double worst = 0.0;
  size_t judged = 0;
  for (size_t i = 1; i < d.seen.size(); ++i) {
    const Seen& s = d.seen[i];
    if (!s.running) continue;
    bool open = false;
    // Two callbacks at once: what is set now may still count for what should have played by now, and nobody can know.
    for (const double t : edits) open = open || (c.two && s.asked >= t && s.asked < t + 2.0 * each);
    // The same for a jump: the block that takes it may be one whose time had come.
    if (open || (s.jump + 1 < r.jumps.size() && s.time > r.jumps[s.jump + 1].plays - 0.002)) continue;
    const double off = beside(r, s);
    ++judged;
    if (off > worst) {
      worst = off;
      INFO("at " << s.time - kStart << " s of the stream, jump " << s.jump);
      CHECK(off < 0.002);
    }
  }
  CHECK(judged > d.seen.size() / 8);
  return worst;
}

}  // namespace

TEST_CASE("playhead clock: start, stop, locate, loops, tempo edits and count-ins come at their moment") {
  uint32_t seed = 1;
  double worst = 0.0;
  for (const Case& c : cases()) {
    CAPTURE(seed);
    worst = std::max(worst, through(c, seed++, 20.0));
  }
  MESSAGE("at most " << worst * 1e3 << " ms beside what plays");
}

TEST_CASE("playhead clock: a loop says when it jumps, and jumps then") {
  std::mt19937 rng(9);
  Rig r;
  set(r, {48000.0, 512, 256, false, 144.0}, rng);
  Display d{r, 144.0};
  d.run(1.0);
  r.loop(kPpq, 3 * kPpq);
  r.play(0);
  d.seen.clear();
  d.run(6.0);
  int jumps = 0;
  for (size_t i = 1; i < d.seen.size(); ++i) {
    const Seen &a = d.seen[i - 1], &b = d.seen[i];
    if (a.time < r.jumps.back().plays) continue;
    const double at = a.time + a.jumpsIn;  // when the line should jump, told a frame before
    CAPTURE(i);
    if (b.tick < a.tick) {
      ++jumps;
      CHECK(b.time > at - 0.0002);
      CHECK(std::fabs(b.song - r.map->ticksToSeconds(kPpq) - (b.time - at)) < 0.0002);
    } else {
      CHECK(b.time < at + 0.0002);
    }
  }
  CHECK(jumps == 5);
}

TEST_CASE("playhead clock: a gap in the stream: it waits, then goes on, never back") {
  std::mt19937 rng(11);
  for (const uint32_t device : {256u, 512u, 2048u}) {
    for (const uint32_t n : {1u, 3u, 40u}) {
      CAPTURE(device);
      CAPTURE(n);
      Rig r;
      const Case c{48000.0, device, 256, false, 144.0};
      set(r, c, rng);
      Display d{r, 144.0};
      d.run(1.0);
      r.play(0);
      d.run(1.0);
      r.stall(d.seen.back().time, n);
      const size_t from = d.seen.size();
      d.run(3.0);
      r.until(d.seen.back().asked + 0.2);
      double late = 0.0, ahead = 0.0;
      for (size_t i = from; i < d.seen.size(); ++i) {
        const Seen& s = d.seen[i];
        CHECK(s.tick >= d.seen[i - 1].tick);
        ahead = std::max(ahead, s.song - s.rendered);
        if (beside(r, s) > 0.001) late = s.time - r.stalls[1];
      }
      CHECK(ahead < 0.003 + (n == 1 ? static_cast<double>(device) / 48000.0 : 0.0));  // (one that is missing looks late at first)
      CHECK(late < 0.4);
    }
  }
}

TEST_CASE("playhead clock: a stop waits where the line was, but not past where it can stop, and lies where it stopped") {
  std::mt19937 rng(17);
  const auto any = [&](double a, double b) { return std::uniform_real_distribution<>(a, b)(rng); };
  int stops = 0, held = 0;
  for (const Case& c : cases()) {
    CAPTURE(c.device);
    CAPTURE(c.two);
    CAPTURE(c.hz);
    Rig r;
    set(r, c, rng);
    Display d{r, c.hz};
    d.run(1.5);
    for (int i = 0; i < 12; ++i) {
      r.play(static_cast<Ticks>(any(0.0, 4.0) * static_cast<double>(kBar)));
      d.run(any(0.3, 0.6));
      r.stop();
      const size_t from = d.seen.size();
      d.run(0.2);
      const PlayheadClock::Real stopped = r.real();
      REQUIRE_FALSE(stopped.running);
      Ticks most = 0;
      for (size_t k = from; k < d.seen.size(); ++k) most = std::max(most, d.seen[k].tick), held += d.seen[k].tick != stopped.tick ? 1 : 0;
      CHECK(most <= stopped.tick);
      CHECK(r.map->ticksToSeconds(stopped.tick) - d.seen[from].song < 3.0 * static_cast<double>(c.device) / c.sampleRate + 0.002);
      CHECK(d.seen.back().tick == stopped.tick);
      ++stops;
    }
  }
  CHECK(stops == 288);
  CHECK(held > 0);
}

TEST_CASE("playhead clock: a stop that is taken without a device (a project whose tab was left) is where it stopped") {
  PlayheadClock clock;
  const TempoMap map;
  e::TransportReport r;
  r.tick = 5 * kPpq, r.playing = true, r.frame = 48000, r.hostTime = 1e10, r.bpm = 120.0;
  clock.report(r);
  const Ticks shown = clock.at(10'000'020'000, {r.tick, true}, map, 48000.0, 256).tick;
  CHECK(shown > r.tick);
  clock.posted(1, true, true);
  CHECK(clock.at(10'000'020'000, {r.tick, false}, map, 48000.0, 256).tick == shown);  // the engine has not heard of it
  r.tick += 3000, r.playing = false, r.frame += 512, r.hostTime = 0.0, r.commands = 1;
  clock.report(r);
  CHECK(clock.at(10'000'100'000, {r.tick, false}, map, 48000.0, 256).tick == r.tick);
}

TEST_CASE("playhead clock: a loop's end is never shown, it is its beginning") {
  const TempoMap map;
  std::mt19937 rng(23);
  for (int i = 0; i < 4000; ++i) {
    PlayheadClock clock;
    e::TransportReport r;
    r.loopStart = static_cast<Ticks>(std::uniform_int_distribution<>(0, 64)(rng)) * kPpq / 4;
    r.loopEnd = r.loopStart + static_cast<Ticks>(std::uniform_int_distribution<>(1, 64)(rng)) * kPpq / 4;
    r.playing = true, r.bpm = map.bpmAt(0), r.frame = 48000 * static_cast<int64_t>(std::uniform_int_distribution<>(1, 40000)(rng));
    r.hostTime = kStart * 1e7 + static_cast<double>(r.frame) / 48000.0 * 1e7;
    const double before = std::uniform_real_distribution<>(0.0, 0.1)(rng);  // seconds: the block that was reported lies before the end
    r.tick = std::clamp(static_cast<Ticks>(map.secondsToTicks(map.ticksToSeconds(r.loopEnd) - before)), r.loopStart, r.loopEnd - 1);
    clock.report(r);
    const double end = map.ticksToSeconds(r.loopEnd) - map.ticksToSeconds(r.tick);
    CAPTURE(i);
    for (int k = -3; k <= 3; ++k) {
      const auto p = clock.at(static_cast<int64_t>(std::llround(r.hostTime + end * 1e7)) + k, {r.tick, true}, map, 48000.0, 8192);
      CHECK(p.tick < r.loopEnd);
      CHECK(p.tick >= r.loopStart);
    }
  }
}

TEST_CASE("playhead clock: without the device's time it is the last report's place") {
  PlayheadClock clock;
  const TempoMap map;
  e::TransportReport r;
  r.tick = 5 * kPpq, r.playing = true, r.frame = 48000;
  clock.report(r);
  const auto p = clock.at(12345678, {r.tick, true}, map, 48000.0, 256);
  CHECK(p.tick == r.tick);
  CHECK(std::isinf(p.jumpsIn));
  CHECK(clock.at(22345678, {r.tick, true}, map, 48000.0, 256).tick == r.tick);
}
