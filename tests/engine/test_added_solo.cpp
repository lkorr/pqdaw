// VS.52: hearing only what a chain adds (pq/engine/added_solo.h): made of the source taps' rings, over blocks of every length; each
// member's delay and the chain's latency; as loud as after the chains behind it, never over the mix; on, off, changed and taken away
// without a click; no allocation. (Over real units, on the pool: test_parallel.cpp.)

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <random>
#include <vector>

#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/engine/added_solo.h"
#include "pq/engine/added_step.h"
#include "pq/engine/source_taps.h"

namespace eng = pq::engine;

namespace {

constexpr double kSr = 48000.0;
constexpr uint32_t kMost = 256;
double dbOf(double p) { return 10.0 * std::log10(std::max(p, 1e-30)); }

using Sound = std::function<float(uint32_t side, int64_t frame)>;

float noise(uint32_t seed, int64_t i) {  // the same again for the same frame; 0 before the song
  if (i < 0) return 0.0f;
  uint64_t z = (static_cast<uint64_t>(i) + 1) * 0x9E3779B97F4A7C15ull + seed * 0xD1B54A32D192ED03ull;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull, z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return static_cast<float>(static_cast<double>((z ^ (z >> 31)) >> 40) / 16777216.0 - 0.5) * 0.4f;
}

// The rings and the clock as ProjectProgram writes them, and the device.
struct Rig {
  std::shared_ptr<eng::SourceTaps> set = std::make_shared<eng::SourceTaps>();
  std::vector<Sound> sounds;  // of set->taps
  Sound mix;
  eng::AddedStep step;
  std::vector<float> l, r;     // the device's
  std::vector<uint32_t> blocks{kMost};
  int64_t time = 0;
  bool hides = false;
  Rig() {
    set->clock = std::make_shared<eng::SourceClock>();
    set->solo = std::make_shared<eng::AddedSolo>(kSr, kMost);
    set->added.serial = 1;
  }
  std::shared_ptr<eng::SourceTap> tap(Sound s) {
    auto t = std::make_shared<eng::SourceTap>(1u << 15, kMost);
    set->taps.push_back({static_cast<uint32_t>(sounds.size()), t});
    sounds.push_back(std::move(s));
    return t;
  }
  void block(uint32_t n) {
    std::vector<float> a(n), b(n);
    const float* ch[2] = {a.data(), b.data()};
    const uint64_t frame = set->clock->frame.load();
    for (size_t i = 0; i < set->taps.size(); ++i) {
      for (uint32_t f = 0; f < n; ++f) a[f] = sounds[i](0, time + f), b[f] = sounds[i](1, time + f);
      eng::SourceTap& t = *set->taps[i].tap;
      if (t.origin.load() == eng::SourceTap::kNever) t.origin.store(frame - t.ring.written());
      t.loud.store(t.ring.written() + n);
      t.ring.writeInRow(ch, 2, n);
    }
    set->clock->frame.store(frame + n);
    for (uint32_t f = 0; f < n; ++f) a[f] = mix(0, time + f), b[f] = mix(1, time + f);
    float* out[2] = {a.data(), b.data()};
    {
      const pq::RtScope rt;
      const pq::DenormalGuard dg;
      eng::AddedSolo::Played p;
      if (set->solo != nullptr) p = set->solo->play(set->added, frame + n, out, 2, n);
      else p.broke = step.heard();
      if (p.heard || step.busy()) step.block(out, 2, n, p.heard, p.broke);
      hides = p.hides;
    }
    l.insert(l.end(), a.begin(), a.end()), r.insert(r.end(), b.begin(), b.end());
    time += n;
  }
  void run(double seconds) {
    const auto end = time + static_cast<int64_t>(seconds * kSr);
    for (size_t k = 0; time < end; ++k) block(blocks[k % blocks.size()]);
  }
  double power(double from, double to) const {  // the mean, seconds
    double p = 0.0;
    const auto a = static_cast<size_t>(from * kSr), b = static_cast<size_t>(to * kSr);
    for (size_t i = a; i < b; ++i) p += static_cast<double>(l[i]) * l[i] + static_cast<double>(r[i]) * r[i];
    return p / static_cast<double>(2 * (b - a));
  }
  double steepest(double from, double to) const {  // between two frames
    double m = 0.0;
    for (auto i = static_cast<size_t>(from * kSr) + 1; i < static_cast<size_t>(to * kSr); ++i) m = std::max({m, std::fabs(double{l[i]} - l[i - 1]), std::fabs(double{r[i]} - r[i - 1])});
    return m;
  }
};
// Slow enough that a click is steeper than all of it.
Sound tone(double hz, double level) {
  return [=](uint32_t c, int64_t i) { return i < 0 ? 0.0f : static_cast<float>(level * (c == 0 ? 1.0 : 0.8) * std::sin(6.283185307179586 * hz * static_cast<double>(i) / kSr)); };
}

}  // namespace

TEST_CASE("VS.52 added solo: members that come in at different times and a latent chain with nothing but a volume: silence, in blocks of any length") {
  Rig x;
  const Sound a = [](uint32_t c, int64_t i) { return noise(1 + c, i); }, b = [](uint32_t c, int64_t i) { return noise(3 + c, i); };
  // B is 37 frames earlier at its ring than A: the engine holds it for so long. The chain takes 100.
  const Sound after = [=](uint32_t c, int64_t i) { return (c == 0 ? 0.7f : 0.5f) * (a(c, i - 100) + b(c, i - 137)); };
  x.set->added.members = {{x.tap(a), 100}, {x.tap(b), 137}};
  x.set->added.after = x.tap(after);
  x.mix = after;
  x.blocks = {256, 1, 64, 17, 256, 200, 33};
  x.set->solo->hear(false);
  x.run(0.5);
  for (size_t i = 0; i < x.l.size(); ++i) REQUIRE(x.l[i] == after(0, static_cast<int64_t>(i)));  // off: the mix, bit by bit
  CHECK(x.set->solo->gone());
  x.set->solo->hear(true);
  x.run(1.5);
  CHECK(x.hides);
  CHECK(dbOf(x.power(1.0, 2.0) / x.power(0.0, 0.5)) < -100.0);
  x.set->solo->hear(false);
  x.run(0.5);
  CHECK(x.set->solo->gone());
  CHECK_FALSE(x.hides);
  for (auto i = static_cast<size_t>(2.1 * kSr); i < x.l.size(); ++i) REQUIRE(x.r[i] == after(1, static_cast<int64_t>(i)));
}

TEST_CASE("VS.52 added solo: what is added is heard a frame's time late, as loud as the chains behind it leave it, and never over the mix") {
  Rig x;
  const Sound in = [](uint32_t c, int64_t i) { return noise(1 + c, i); };
  const Sound echo = [=](uint32_t c, int64_t i) { return i % 24000 >= 12000 && i % 24000 < 14400 ? 0.5f * in(c, i - 9000) : 0.0f; };
  const Sound after = [=](uint32_t c, int64_t i) { return 0.5f * in(c, i) + echo(c, i); };
  x.set->added.members = {{x.tap(in), 0}};
  x.set->added.after = x.tap(after);
  // The master behind it takes 6 dB, and has another track in it, 3000 frames later at the device.
  const Sound other = [](uint32_t c, int64_t i) { return noise(9 + c, i); };
  const Sound master = [=](uint32_t c, int64_t i) { return 0.5f * (after(c, i - 3000) + other(c, i)); };
  x.set->added.through = {{{x.set->taps[1].tap, x.tap(other)}, x.tap(master)}};
  x.set->added.late = 3000;
  x.mix = master;
  x.run(4.0);
  double off = 0.0, all = 0.0;
  for (auto i = static_cast<int64_t>(1.0 * kSr); i < static_cast<int64_t>(4.0 * kSr); ++i) {
    const double want = 0.5 * echo(0, i - 3000), d = x.l[static_cast<size_t>(i)] - want;
    off += d * d, all += want * want;
  }
  CHECK(all > 0.0);
  CHECK(dbOf(off / all) < -8.0);  // (half of what it is made of is noise like it: the gain of a hop takes a part of it for a volume)
  // The same with a mix that has next to nothing of it: not louder than that.
  Rig y;
  y.set->added.members = {{y.tap(in), 0}};
  y.set->added.after = y.tap(after);
  y.mix = [=](uint32_t c, int64_t i) { return 0.02f * after(c, i); };
  y.run(3.0);
  float most = 0.0f;
  for (const float v : y.l) most = std::max(most, std::fabs(v));
  CHECK(most <= 0.02f * 0.31f);
  CHECK(y.power(1.0, 3.0) > 0.0);
}

TEST_CASE("VS.52 added solo: on, off, another plan and the window closed: no click") {
  Rig x;
  const Sound in = tone(200.0, 0.3), after = [=](uint32_t c, int64_t i) { return in(c, i) + 0.4f * in(c, i) * std::fabs(in(c, i)); };
  x.set->added.members = {{x.tap(in), 0}};
  x.set->added.after = x.tap(after);
  x.mix = after;
  x.set->solo->hear(false);
  x.run(0.5);
  const double smooth = x.steepest(0.0, 0.5);
  x.set->solo->hear(true);
  x.run(1.0);
  x.set->solo->hear(false);
  x.run(0.5);
  x.set->solo->hear(true);
  x.run(1.0);
  // Another plan: it learns anew, and is silent meanwhile, not the mix.
  auto next = std::make_shared<eng::SourceTaps>(*x.set);
  ++next->added.serial;
  x.set = next;
  x.run(1.0);
  CHECK(x.power(3.02, 3.05) < 1e-4 * x.power(0.0, 0.5));
  // Gone from one block to the next.
  next = std::make_shared<eng::SourceTaps>(*x.set);
  next->solo = nullptr;
  x.set = next;
  x.run(0.5);
  CHECK(x.steepest(0.5, 4.5) < 2.0 * smooth);
  CHECK(x.l.back() == after(0, x.time - 1));
  CHECK_FALSE(x.step.busy());
}

TEST_CASE("VS.52 added solo: a chain that gets later while it is heard: silent again as soon as it has learnt, nothing from before is in it") {
  Rig x;
  const Sound in = tone(200.0, 0.3), high = tone(1370.0, 0.3);
  const int64_t edit = 1 << 16;  // (a block's first frame)
  const Sound both = [=](uint32_t c, int64_t i) { return in(c, i) + high(c, i); }, after = [=](uint32_t c, int64_t i) { return i < edit ? both(c, i) : i < edit + 2000 ? 0.0f : both(c, i - 2000); };
  x.set->added.members = {{x.tap(both), 0}};
  x.set->added.after = x.tap(after);
  x.mix = after;
  x.set->solo->hear(true);
  while (x.time < edit) x.block(kMost);
  auto next = std::make_shared<eng::SourceTaps>(*x.set);
  ++next->added.serial;
  next->added.members[0].back = 2000;
  next->added.since = static_cast<uint64_t>(edit) + 2000;
  x.set = next;
  x.run(1.0);
  // 2000 frames, kLearnSeconds and a frame later it is heard again: from then on, not a second after, there is nothing.
  const double from = static_cast<double>(edit) / kSr;
  CHECK(x.power(from, from + 0.99) < 1e-6 * x.power(0.0, 0.1));
}

TEST_CASE("VS.52 added solo: rings that have just begun, and one that is written no more") {
  Rig x;
  const Sound in = [](uint32_t c, int64_t i) { return noise(1 + c, i); };
  x.set->added.members = {{x.tap(in), 50}};
  x.set->added.after = x.tap([=](uint32_t c, int64_t i) { return 0.5f * in(c, i - 50); });
  x.mix = [=](uint32_t c, int64_t i) { return 0.5f * in(c, i - 50); };
  x.run(1.0);  // from their first block on: the mix until enough was heard, then silence
  for (size_t i = 0; i < static_cast<size_t>(0.2 * kSr); ++i) REQUIRE(x.l[i] == x.mix(0, static_cast<int64_t>(i)));
  CHECK(dbOf(x.power(0.5, 1.0) / x.power(0.0, 0.2)) < -100.0);
  // Its track went, and the plan has not followed yet: never the chain with what goes into it.
  auto next = std::make_shared<eng::SourceTaps>(*x.set);
  next->taps.erase(next->taps.begin());
  x.sounds.erase(x.sounds.begin());
  x.set = next;
  x.run(1.0);
  CHECK(dbOf(x.power(1.0, 2.0) / x.power(0.0, 0.2)) < -50.0);
}
