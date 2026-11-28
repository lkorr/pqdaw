// FD.1b: dsp::findDelayAge (pq/dsp/atoms.h) — the run-time tap age of a split delay read. A feedback loop
// y = read(time), x = in + g · y, write(x) is run per sample (the reference) and in chunks of the age the query gives
// (asked before every chunk, and asked once per block and trusted to the block's end, as the backends may): the same
// bits, for every read kernel, over random schedules of the time (steps, glides, jumps to the 1-sample floor and to the
// ring's end, NaN, audio-rate wobble and jumps), of delay_fade's fade length and of its Crossfade / Repitch switch,
// changed at random block boundaries. One frame more than the age (the mutation) must change the render somewhere:
// the bound is tight, not merely safe.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/kernel.h"

using pq::dsp::Atom;

namespace {

struct Line {
  pq::AlignedBuffer<float> st;
  explicit Line(Atom read, uint32_t maxFrames) : st(1) {
    pq::dsp::StateInit init;
    init.lanes = 1;
    init.maxDelayFrames = maxFrames;
    st = pq::AlignedBuffer<float>(pq::dsp::stateBytes(read, init) / 4);
    pq::dsp::initState(read, st.data(), init);
  }
};

// One block of the schedule: `frames` frames, the read's inputs.
struct Block {
  uint32_t frames = 0;
  bool splTime = true;
  std::vector<float> time;  // 1 value (Spl) or `frames` values
  float fade = 64.0f, crossfade = 1.0f;
};

struct Render {
  std::vector<float> y;
  uint64_t chunks = 0;       // read / write pairs
  uint32_t shortest = UINT32_MAX, longest = 0;  // ages the query gave
};

enum class Mode { PerSample, AskEveryChunk, AskOncePerBlock, OneMore };

Render render(Atom read, uint32_t maxFrames, const std::vector<Block>& blocks, const std::vector<float>& in, Mode mode) {
  Line line(read, maxFrames);
  const bool fade = read == Atom::DelayReadFade;
  const pq::dsp::DelayAgeFn age = pq::dsp::findDelayAge(read);
  REQUIRE(age != nullptr);
  Render r;
  r.y.resize(in.size());
  std::vector<float> x(in.size());
  size_t at = 0;
  for (const Block& b : blocks) {
    const uint32_t mask = (b.splTime ? 1u : 0u) | (fade ? 0b110u : 0u);
    const pq::dsp::KernelFn rk = pq::dsp::findKernel(read, 1, mask), wk = pq::dsp::findKernel(Atom::DelayWrite, 1, 0);
    REQUIRE(rk != nullptr);
    REQUIRE(wk != nullptr);
    uint32_t held = 0;
    for (uint32_t t = 0; t < b.frames;) {
      const float* ins[3] = {b.splTime ? b.time.data() : b.time.data() + t, &b.fade, &b.crossfade};
      float* outs[1] = {r.y.data() + at + t};
      pq::dsp::KernelArgs a{ins, outs, line.st.data(), nullptr, b.frames - t, static_cast<uint16_t>(fade ? 3 : 1), 1, mask};
      uint32_t n = 1;
      if (mode != Mode::PerSample) {
        if (mode != Mode::AskOncePerBlock || t == 0) {
          held = age(a);
          REQUIRE(held >= 1);
          r.shortest = std::min(r.shortest, held);
          r.longest = std::max(r.longest, held);
        }
        n = std::min(held + (mode == Mode::OneMore ? 1u : 0u), b.frames - t);
      }
      a.frames = n;
      rk(a);
      for (uint32_t f = 0; f < n; ++f) x[at + t + f] = in[at + t + f] + 0.6f * r.y[at + t + f];
      const float* wins[1] = {x.data() + at + t};
      const pq::dsp::KernelArgs w{wins, nullptr, line.st.data(), nullptr, n, 1, 0, 0};
      wk(w);
      ++r.chunks;
      t += n;
    }
    at += b.frames;
  }
  return r;
}

// A random schedule: block lengths 1 … 400; the time a step function with small moves (glides), big jumps, the floor,
// the ring's end and (rarely) NaN, or an audio-rate block (a wobble around the level, sometimes with a jump in it).
std::vector<Block> schedule(std::mt19937& rng, uint32_t maxFrames, size_t total, bool audioRate, int crossfadeMode) {
  std::uniform_real_distribution<float> u(0.0f, 1.0f);
  std::vector<Block> blocks;
  float level = 40.0f + 200.0f * u(rng);
  float xf = crossfadeMode == 2 ? (u(rng) < 0.5f ? 1.0f : 0.0f) : static_cast<float>(crossfadeMode);
  float fade = 64.0f;
  for (size_t done = 0; done < total;) {
    Block b;
    const float pick = u(rng);
    b.frames = static_cast<uint32_t>(std::min<size_t>(total - done, pick < 0.2f ? 1 + rng() % 8 : 1 + rng() % 400));
    const float what = u(rng);
    if (what < 0.35f) {
      // stays
    } else if (what < 0.55f) {
      level *= 1.0f + 0.2f * (u(rng) - 0.5f);  // a small move
    } else if (what < 0.75f) {
      level = std::exp(std::log(0.3f) + u(rng) * (std::log(static_cast<float>(maxFrames) * 1.2f) - std::log(0.3f)));  // anywhere (log)
    } else if (what < 0.85f) {
      level = u(rng) < 0.5f ? 0.0f : 1.0f + 3.0f * u(rng);  // the floor and just above it
    } else if (what < 0.9f) {
      level = static_cast<float>(maxFrames) * (0.9f + 0.3f * u(rng));  // the ring's end and past it
    } else if (what < 0.93f) {
      level = std::floor(level) + (u(rng) < 0.5f ? 0.0f : 0.5f);  // a whole / half number of samples
    }
    if (u(rng) < 0.1f) fade = std::vector<float>{1.0f, 7.0f, 64.0f, 300.0f, 0.0f}[rng() % 5];
    if (crossfadeMode == 2 && u(rng) < 0.12f) xf = 1.0f - xf;
    b.fade = fade;
    b.crossfade = xf;
    b.splTime = !audioRate || u(rng) < 0.3f;
    if (b.splTime) {
      b.time = {u(rng) < 0.01f ? std::numeric_limits<float>::quiet_NaN() : level};
    } else {
      b.time.resize(b.frames);
      const float depth = level * 0.02f * u(rng), w = 0.002f + 0.05f * u(rng), ph = 6.28f * u(rng);
      const uint32_t jumpAt = u(rng) < 0.3f ? rng() % b.frames : UINT32_MAX;
      float offset = 0.0f;
      for (uint32_t f = 0; f < b.frames; ++f) {
        if (f == jumpAt) offset = level * (u(rng) - 0.3f);
        b.time[f] = level + offset + depth * std::sin(w * static_cast<float>(done + f) + ph);
      }
      level += offset;
      if (level < 0.0f) level = 0.0f;
    }
    done += b.frames;
    blocks.push_back(std::move(b));
  }
  return blocks;
}

std::vector<float> noise(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  std::vector<float> x(n);
  for (float& v : x) v = u(rng);
  return x;
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

struct Tally {
  uint64_t perSample = 0, chunked = 0, mutated = 0, trials = 0;
  uint32_t longest = 0;
};

void fuzz(Atom read, bool audioRate, int crossfadeMode, uint32_t seed0, uint32_t trials, Tally& tally) {
  constexpr size_t kFrames = 6000;
  for (uint32_t trial = 0; trial < trials; ++trial) {
    CAPTURE(trial);
    std::mt19937 rng(seed0 + trial * 7919u);
    const uint32_t maxFrames = std::vector<uint32_t>{64u, 700u, 5000u}[trial % 3];
    const std::vector<Block> blocks = schedule(rng, maxFrames, kFrames, audioRate, crossfadeMode);
    const std::vector<float> in = noise(kFrames, seed0 + trial);
    const Render ref = render(read, maxFrames, blocks, in, Mode::PerSample);
    const Render a = render(read, maxFrames, blocks, in, Mode::AskEveryChunk);
    const Render b = render(read, maxFrames, blocks, in, Mode::AskOncePerBlock);
    REQUIRE(sameBits(ref.y, a.y));
    REQUIRE(sameBits(ref.y, b.y));
    tally.perSample += ref.chunks;
    tally.chunked += a.chunks;
    tally.longest = std::max(tally.longest, a.longest);
    ++tally.trials;
    if (!sameBits(ref.y, render(read, maxFrames, blocks, in, Mode::OneMore).y)) ++tally.mutated;
  }
}

}  // namespace

TEST_CASE("delay age: the plain read kernels in chunks of the age the query gives render the per-sample loop's bits") {
  for (const Atom read : {Atom::DelayReadLinear, Atom::DelayReadCubic, Atom::DelayReadAllpass, Atom::DelayReadWhole}) {
    CAPTURE(static_cast<int>(read));
    for (const bool audioRate : {false, true}) {
      CAPTURE(audioRate);
      Tally t;
      fuzz(read, audioRate, 1, audioRate ? 500u : 100u, 60, t);
      MESSAGE("kernel " << static_cast<int>(read) << std::string(audioRate ? ", audio-rate time" : ", stepped time") << ": " << t.chunked
                        << " chunks for " << t.perSample << " frames, longest age " << t.longest << "; one frame more differs in "
                        << t.mutated << " of " << t.trials << " schedules");
      CHECK(t.chunked * 10 < t.perSample * 6);  // it does run in chunks (the schedules sit at the floor a tenth of the time)
      CHECK(t.mutated * 10 >= t.trials * 9);  // and no longer ones would do
    }
  }
}

TEST_CASE("delay age: delay_fade's read — glides, crossfades, Repitch bends and mode switches in chunks of the age render the per-sample loop's bits") {
  struct Case {
    std::string name;
    bool audioRate;
    int crossfadeMode;  // 1 Crossfade, 0 Repitch, 2 switching
    uint32_t seed, trials;
    double chunksPerFrame;  // at most (Repitch with an audio-rate time has no bound while it moves: per sample)
  };
  for (const Case& c : {Case{"Crossfade, stepped time", false, 1, 1000, 120, 0.6}, Case{"Repitch, stepped time", false, 0, 2000, 120, 0.6},
                        Case{"mode switches, stepped time", false, 2, 3000, 120, 0.6}, Case{"Crossfade, audio-rate time", true, 1, 4000, 90, 0.6},
                        Case{"Repitch, audio-rate time", true, 0, 5000, 60, 0.9}, Case{"mode switches, audio-rate time", true, 2, 6000, 90, 0.8}}) {
    CAPTURE(c.name);
    Tally t;
    fuzz(Atom::DelayReadFade, c.audioRate, c.crossfadeMode, c.seed, c.trials, t);
    MESSAGE(c.name << ": " << t.chunked << " chunks for " << t.perSample << " frames, longest age " << t.longest
                   << "; one frame more differs in " << t.mutated << " of " << t.trials << " schedules");
    CHECK(static_cast<double>(t.chunked) < c.chunksPerFrame * static_cast<double>(t.perSample));
    CHECK(t.mutated * 10 >= t.trials * 8);
  }
}

TEST_CASE("delay age: the ages at rest — linear ⌊d⌋, cubic ⌊d⌋ − 1 from 2 samples, allpass by its fraction; clamped like the read") {
  auto ageOf = [](Atom read, float time, uint32_t maxFrames = 1000) {
    Line line(read, maxFrames);
    const float fade = 64.0f, xf = 1.0f;
    const float* ins[3] = {&time, &fade, &xf};
    const bool f = read == Atom::DelayReadFade;
    const pq::dsp::KernelArgs a{ins, nullptr, line.st.data(), nullptr, 64, static_cast<uint16_t>(f ? 3 : 1), 0, f ? 0b111u : 0b1u};
    return pq::dsp::findDelayAge(read)(a);
  };
  CHECK(ageOf(Atom::DelayReadLinear, 48.0f) == 48);
  CHECK(ageOf(Atom::DelayReadLinear, 47.99f) == 47);
  CHECK(ageOf(Atom::DelayReadLinear, 0.0f) == 1);
  CHECK(ageOf(Atom::DelayReadLinear, std::numeric_limits<float>::quiet_NaN()) == 1);
  CHECK(ageOf(Atom::DelayReadLinear, 1e9f) == 1000);  // the ring's size
  CHECK(ageOf(Atom::DelayReadCubic, 48.0f) == 47);
  CHECK(ageOf(Atom::DelayReadCubic, 2.0f) == 1);
  CHECK(ageOf(Atom::DelayReadCubic, 1.5f) == 1);  // its linear read between the taps 1 and 2 samples old
  CHECK(ageOf(Atom::DelayReadCubic, 3.0f) == 2);
  CHECK(ageOf(Atom::DelayReadAllpass, 48.0f) == 47);
  CHECK(ageOf(Atom::DelayReadAllpass, 48.5f) == 48);
  CHECK(ageOf(Atom::DelayReadAllpass, 0.0f) == 1);  // clamped to 1.5
  CHECK(ageOf(Atom::DelayReadWhole, 48.4f) == 48);  // FD.6: the nearest whole sample
  CHECK(ageOf(Atom::DelayReadWhole, 48.5f) == 49);
  CHECK(ageOf(Atom::DelayReadWhole, 0.0f) == 1);
  CHECK(ageOf(Atom::DelayReadFade, 48.0f) == 47);   // a lane's first frame: its head starts at its time
  CHECK(ageOf(Atom::DelayReadFade, 0.0f) == 1);
  CHECK(pq::dsp::findDelayAge(Atom::DelayFade) == nullptr);  // only the split reads
  CHECK(pq::dsp::findDelayAge(Atom::DelayWrite) == nullptr);
  CHECK(pq::dsp::findDelayAge(Atom::Z1Read) == nullptr);
}
