// CV.1 (docs/plans/CV.md "CV.1"; pq/dsp/convolve.h): the convolution engine and the `convolve` atom —
//   impulse     an impulse in gives the IR out (error ≤ −100 dB of its peak) for IR lengths 1, B − 1, B, B + 1, a few
//               levels' worth and 10 s, at block sizes 16 … 2048 and odd ones (1, 17, 333, 1000)
//   reference   white noise through mono and stereo IRs against a double-precision direct convolution (≤ −100 dB of
//               the output's peak), across every level and the largest partition
//   latency     zero: a one-tap IR passes the input bit for bit, the first output of an impulse is h[0]
//   swap        a new engine on the slot: the first frame after the swap is the old engine's (to the fade's first
//               step), the fade is the equal-power mix of the two, after it the new engine's alone
//   silence     after the engine's tail of silent input the output is exactly 0 and the atom's state says so
//   prep        trim / length / reverse / stretch / resample / decay / normalisation
//   built-ins   CV.2 (pq/dsp/conv_irs.h): each deterministic, stereo, decorrelated, normalised, its measured RT60 within
//               10 % of its nominal one; measureRt60 of a known exponential decay; summariseIr's envelope
//   rt          process, run, the kernel and a swap's fade allocate nothing (RtScope)
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <random>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/conv_irs.h"
#include "pq/dsp/convolve.h"
#include "pq/dsp/sample_slot.h"

using namespace pq::dsp;

namespace {

alignas(32) const float kPos0[8] = {};  // BR.AA: the convolve atom's pos (a Spl value: entry 0)

ConvIr noiseIr(uint32_t frames, uint32_t channels, uint32_t seed, double rate = 48000.0) {
  ConvIr ir;
  ir.channels = channels;
  ir.rate = rate;
  std::mt19937 rng(seed);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  const double k = -6.9 / std::max(1.0, 0.5 * frames);  // a decay, so late partitions are small (as in a reverb)
  for (uint32_t c = 0; c < channels; ++c) {
    ir.ch[c].resize(frames);
    for (uint32_t i = 0; i < frames; ++i) ir.ch[c][i] = static_cast<float>(u(rng) * std::exp(k * i));
  }
  return ir;
}

// Runs `in` (two channels) through `e` in blocks of `block` (cycling through `blocks` when given).
std::vector<std::vector<float>> render(ConvEngine& e, const std::vector<std::vector<float>>& in, uint32_t block,
                                       const std::vector<uint32_t>& blocks = {}) {
  const size_t n = in[0].size();
  std::vector<std::vector<float>> out(2, std::vector<float>(n, 0.0f));
  size_t pos = 0;
  for (size_t b = 0; pos < n; ++b) {
    const uint32_t len = static_cast<uint32_t>(std::min<size_t>(blocks.empty() ? block : blocks[b % blocks.size()], n - pos));
    e.process(in[0].data() + pos, in[1].data() + pos, out[0].data() + pos, out[1].data() + pos, len);
    pos += len;
  }
  return out;
}

double peakOf(const std::vector<float>& v) {
  double p = 0.0;
  for (float x : v) p = std::max(p, static_cast<double>(std::fabs(x)));
  return p;
}

// Impulse at frame 0 on both channels; the output must be the IR (channel c of a stereo IR, the one channel of a mono).
void checkImpulse(const ConvIr& ir, uint32_t block, const std::vector<uint32_t>& blocks = {},
                  uint32_t maxPartition = kConvMaxPartition, bool spread = true) {
  auto e = ConvEngine::build(ir, maxPartition, spread);
  const size_t n = ir.frames() + 3 * kConvMaxPartition;
  std::vector<std::vector<float>> in(2, std::vector<float>(n, 0.0f));
  in[0][0] = in[1][0] = 1.0f;
  const auto out = render(*e, in, block, blocks);
  for (uint32_t c = 0; c < 2; ++c) {
    const std::vector<float>& h = ir.ch[ir.channels == 2 ? c : 0];
    double err = 0.0;
    for (size_t i = 0; i < n; ++i) err = std::max(err, std::fabs(out[c][i] - (i < h.size() ? h[i] : 0.0)));
    const double rel = err / peakOf(h);
    INFO("IR " << ir.frames() << " frames, block " << block << (blocks.empty() ? "" : " (mixed)") << ", max partition "
               << maxPartition << (spread ? "" : " unspread") << ", channel " << c
               << ": worst error " << 20.0 * std::log10(std::max(rel, 1e-30)) << " dB of the peak");
    CHECK(rel <= 1e-5);
  }
}

}  // namespace

TEST_CASE("CV.1 convolve: an impulse gives the IR (≤ −100 dB) for IR lengths 1, B − 1, B, B + 1, levels, at block sizes 16 … 2048 and odd") {
  const std::vector<uint32_t> lengths = {1, kConvBlock - 1, kConvBlock, kConvBlock + 1, 8 * kConvBlock + 5, 40000};
  const std::vector<uint32_t> blocks = {16, 64, 128, 256, 512, 2048, 1, 17, 333, 1000};
  for (uint32_t len : lengths)
    for (uint32_t ch : {1u, 2u}) {
      const ConvIr ir = noiseIr(len, ch, len * 7 + ch);
      for (uint32_t b : blocks) {
        if (b == 1 && len > 1000) continue;  // (frame by frame: covered by the shorter IRs)
        checkImpulse(ir, b);
      }
      checkImpulse(ir, 0, {5, 64, 300, 1, 2048, 63, 65});  // a different size every call
    }
  // Other largest partitions (the level layout for any power of two) and the unspread schedule (the bench's).
  const ConvIr ir = noiseIr(70000, 2, 3);
  for (uint32_t p : {64u, 128u, 1024u, 4096u, 16384u}) checkImpulse(ir, 0, {100, 64, 7}, p);
  checkImpulse(ir, 128, {}, kConvMaxPartition, false);
}

TEST_CASE("CV.1 convolve: a 10 s stereo IR — an impulse gives it (≤ −100 dB) at blocks 16, 333, 2048" * doctest::test_suite("slow")) {
  const ConvIr ir = noiseIr(480000, 2, 99);
  for (uint32_t b : {16u, 333u, 2048u}) checkImpulse(ir, b);
}

TEST_CASE("CV.1 convolve: white noise against a double-precision direct convolution, mono and stereo IRs") {
  for (uint32_t ch : {1u, 2u})
    for (uint32_t len : {300u, 7000u, 60000u}) {  // level 0; levels 0 … 2; the largest partition
      const ConvIr ir = noiseIr(len, ch, 11 * len + ch);
      auto e = ConvEngine::build(ir);
      const size_t n = 30000;
      std::vector<std::vector<float>> in(2, std::vector<float>(n));
      std::mt19937 rng(5);
      std::uniform_real_distribution<float> u(-1.0f, 1.0f);
      for (auto& v : in)
        for (float& x : v) x = u(rng);
      const auto out = render(*e, in, 0, {128, 77, 512, 1});
      for (uint32_t c = 0; c < 2; ++c) {
        const std::vector<float>& h = ir.ch[ch == 2 ? c : 0];
        double err = 0.0, peak = 0.0;
        for (size_t i = 0; i < n; i += 7) {  // every 7th output (the reference is O(n · len))
          double ref = 0.0;
          for (size_t k = 0; k < h.size() && k <= i; ++k) ref += static_cast<double>(h[k]) * in[c][i - k];
          err = std::max(err, std::fabs(out[c][i] - ref));
          peak = std::max(peak, std::fabs(ref));
        }
        INFO("IR " << len << " × " << ch << ", channel " << c << ": " << 20.0 * std::log10(err / peak) << " dB");
        CHECK(err / peak <= 1e-5);
      }
    }
}

TEST_CASE("SW.J4 convolve: bursts between exact silences (skipped windows, multiply-adds, inverse transforms) against a double direct convolution") {
  // Bursts of noise (one channel at a time too) separated by silences shorter and longer than every level's window,
  // so that some periods have no term, some only old ones, and windows straddle a burst's edges.
  for (uint32_t len : {300u, 7000u, 60000u}) {
    const ConvIr ir = noiseIr(len, 2, 13 * len);
    auto e = ConvEngine::build(ir);
    const size_t n = 90000;
    std::vector<std::vector<float>> in(2, std::vector<float>(n, 0.0f));
    std::mt19937 rng(9);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    const size_t bursts[][3] = {{0, 500, 3}, {700, 900, 1}, {5000, 5100, 2}, {30000, 31000, 3}, {31064, 31070, 3},
                                {70000, 70001, 1}};
    for (const auto& b : bursts)
      for (size_t i = b[0]; i < b[1]; ++i)
        for (uint32_t c = 0; c < 2; ++c)
          if ((b[2] >> c) & 1u) in[c][i] = u(rng);
    const auto out = render(*e, in, 0, {128, 77, 512, 1});
    for (uint32_t c = 0; c < 2; ++c) {
      const std::vector<float>& h = ir.ch[c];
      double err = 0.0, peak = 0.0;
      for (size_t i = 0; i < n; i += 5) {
        double ref = 0.0;
        for (size_t k = 0; k < h.size() && k <= i; ++k) ref += static_cast<double>(h[k]) * in[c][i - k];
        err = std::max(err, std::fabs(out[c][i] - ref));
        peak = std::max(peak, std::fabs(ref));
      }
      INFO("IR " << len << ", channel " << c << ": " << 20.0 * std::log10(err / peak) << " dB");
      CHECK(err / peak <= 1e-5);
    }
  }
}

TEST_CASE("CV.1 convolve: zero latency — a one-tap IR passes the input bit for bit; an impulse's first output is h[0]") {
  ConvIr one;
  one.channels = 1;
  one.ch[0] = {1.0f};
  auto e = ConvEngine::build(one);
  std::vector<std::vector<float>> in(2, std::vector<float>(5000));
  std::mt19937 rng(3);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  for (auto& v : in)
    for (float& x : v) x = u(rng);
  const auto out = render(*e, in, 0, {100, 7, 64});
  CHECK(out[0] == in[0]);
  CHECK(out[1] == in[1]);
  const ConvIr ir = noiseIr(5000, 2, 4);
  auto f = ConvEngine::build(ir);
  std::vector<std::vector<float>> imp(2, std::vector<float>(64, 0.0f));
  imp[0][0] = imp[1][0] = 1.0f;
  const auto o = render(*f, imp, 64);
  CHECK(o[0][0] == ir.ch[0][0]);
  CHECK(o[1][0] == ir.ch[1][0]);
}

TEST_CASE("CV.1 convolve: a swapped engine crossfades from the old one (equal power), then plays alone") {
  pq::EpochReclaimer reclaimer(1);
  const auto id = *reclaimer.registerReader();
  SampleSlot slot;
  const ConvIr a = noiseIr(6000, 2, 1), b = noiseIr(9000, 2, 2);
  slot.setConvolver(ConvEngine::build(a), reclaimer);
  // References: the old engine alone and the new engine alone (fresh, from the swap on).
  auto oldOnly = ConvEngine::build(a);
  auto newOnly = ConvEngine::build(b);
  const size_t n = 20000, swapAt = 7000;
  std::vector<float> xl(n), xr(n);
  std::mt19937 rng(8);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  for (size_t i = 0; i < n; ++i) xl[i] = u(rng), xr[i] = u(rng);
  std::vector<float> yl(n), yr(n), ol(n), orr(n), nl(n, 0.0f), nr(n, 0.0f);
  oldOnly->process(xl.data(), xr.data(), ol.data(), orr.data(), static_cast<uint32_t>(n));
  newOnly->process(xl.data() + swapAt, xr.data() + swapAt, nl.data() + swapAt, nr.data() + swapAt, static_cast<uint32_t>(n - swapAt));
  size_t pos = 0;
  const uint32_t blocks[] = {128, 31, 500};
  for (size_t k = 0; pos < n; ++k) {
    if (pos == swapAt) slot.setConvolver(ConvEngine::build(b), reclaimer);
    uint32_t len = static_cast<uint32_t>(std::min<size_t>(blocks[k % 3], n - pos));
    if (pos < swapAt) len = static_cast<uint32_t>(std::min<size_t>(len, swapAt - pos));
    slot.convolver()->run(xl.data() + pos, xr.data() + pos, yl.data() + pos, yr.data() + pos, len);
    pos += len;
    reclaimer.quiescent(id);
  }
  for (size_t i = 0; i < swapAt; ++i) REQUIRE(yl[i] == ol[i]);
  double worstFade = 0.0, worstAfter = 0.0;
  for (size_t i = swapAt; i < n; ++i) {
    const size_t f = i - swapAt;
    if (f < kConvFadeFrames) {
      const double th = (f + 0.5) * 3.14159265358979323846 / 2.0 / kConvFadeFrames;
      worstFade = std::max(worstFade, std::fabs(yl[i] - (std::sin(th) * nl[i] + std::cos(th) * ol[i])));
    } else {
      worstAfter = std::max(worstAfter, static_cast<double>(std::fabs(yl[i] - nl[i])));
    }
  }
  CHECK(worstFade < 1e-5);
  CHECK(worstAfter == 0.0);
  // The first frame after the swap is the old engine's to within the fade's first step (sin(π/4/2048) ≈ 4e−4).
  CHECK(std::fabs(yl[swapAt] - ol[swapAt]) <= 1e-3 * (std::fabs(ol[swapAt]) + std::fabs(nl[swapAt])) + 1e-6);
  CHECK_FALSE(slot.convolver()->fading());
  slot.sweep(reclaimer);  // the faded engine is retired
  reclaimer.quiescent(id);
  CHECK(reclaimer.pending() >= 1);
  reclaimer.collect();
  reclaimer.unregisterReader(id);
}

TEST_CASE("BR.X convolve: swaps inside a running fade never cut it; the newest waits and fades in after (latest wins)") {
  pq::EpochReclaimer reclaimer(1);
  const auto id = *reclaimer.registerReader();
  SampleSlot slot;
  const ConvIr a = noiseIr(6000, 2, 1), b = noiseIr(9000, 2, 2), c = noiseIr(4000, 2, 3), d = noiseIr(7000, 2, 4);
  slot.setConvolver(ConvEngine::build(a), reclaimer);
  const size_t n = 24000, swapB = 7000, swapC = 7600, swapD = 8100;  // C and D both inside B's fade
  std::vector<float> xl(n), xr(n);
  std::mt19937 rng(9);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  for (size_t i = 0; i < n; ++i) xl[i] = u(rng), xr[i] = u(rng);
  std::vector<float> yl(n), yr(n), al(n), ar(n), bl(n, 0.0f), br(n, 0.0f);
  ConvEngine::build(a)->process(xl.data(), xr.data(), al.data(), ar.data(), static_cast<uint32_t>(n));
  ConvEngine::build(b)->process(xl.data() + swapB, xr.data() + swapB, bl.data() + swapB, br.data() + swapB,
                                static_cast<uint32_t>(n - swapB));
  const ConvEngine* engineB = nullptr;
  size_t dAt = 0;  // where D was published
  size_t pos = 0;
  const uint32_t blocks[] = {100, 37, 256};
  for (size_t k = 0; pos < n; ++k) {
    if (pos == swapB) {
      slot.setConvolver(ConvEngine::build(b), reclaimer);
      engineB = slot.convolverView();
    }
    if (pos == swapC) slot.setConvolver(ConvEngine::build(c), reclaimer);
    if (pos == swapD) slot.setConvolver(ConvEngine::build(d), reclaimer);
    if (pos > swapB && dAt == 0) CHECK(slot.convolverView() == engineB);  // C and D wait while B fades in
    uint32_t len = static_cast<uint32_t>(std::min<size_t>(blocks[k % 3], n - pos));
    for (const size_t at : {swapB, swapC, swapD})
      if (pos < at) len = static_cast<uint32_t>(std::min<size_t>(len, at - pos));
    slot.convolver()->run(xl.data() + pos, xr.data() + pos, yl.data() + pos, yr.data() + pos, len);
    pos += len;
    reclaimer.quiescent(id);
    const ConvEngine* before = slot.convolverView();
    slot.sweep(reclaimer);  // (the link's poll: the waiting engine goes in once B's fade is done)
    if (slot.convolverView() != before && dAt == 0) dAt = pos;
  }
  REQUIRE(dAt >= swapB + kConvFadeFrames);
  CHECK_FALSE(slot.convolverPending());
  CHECK(slot.convolverView()->irFrames() == d.frames());  // D, the newest; C was never published
  // A -> B: the whole equal-power fade, uncut by C and D's swaps.
  double worst = 0.0;
  for (size_t i = swapB; i < swapB + kConvFadeFrames; ++i) {
    const double th = (i - swapB + 0.5) * 3.14159265358979323846 / 2.0 / kConvFadeFrames;
    worst = std::max(worst, std::fabs(yl[i] - (std::sin(th) * bl[i] + std::cos(th) * al[i])));
  }
  CHECK(worst < 1e-5);
  // B alone until D goes in, then B -> D: equal power from B's output.
  std::vector<float> dl(n, 0.0f), dr(n, 0.0f);
  ConvEngine::build(d)->process(xl.data() + dAt, xr.data() + dAt, dl.data() + dAt, dr.data() + dAt, static_cast<uint32_t>(n - dAt));
  worst = 0.0;
  for (size_t i = swapB + kConvFadeFrames; i < dAt; ++i) worst = std::max(worst, static_cast<double>(std::fabs(yl[i] - bl[i])));
  for (size_t i = dAt; i < std::min(n, dAt + kConvFadeFrames); ++i) {
    const double th = (i - dAt + 0.5) * 3.14159265358979323846 / 2.0 / kConvFadeFrames;
    worst = std::max(worst, std::fabs(yl[i] - (std::sin(th) * dl[i] + std::cos(th) * bl[i])));
  }
  CHECK(worst < 1e-5);
  slot.setConvolver(nullptr, reclaimer);
  reclaimer.quiescent(id);
  reclaimer.collect();
  reclaimer.unregisterReader(id);
}

TEST_CASE("BR.X convolve atom: a swap after the tail of silent input does not fade (nothing to cross)") {
  pq::EpochReclaimer reclaimer(1);
  SampleSlot slot;
  slot.setConvolver(ConvEngine::build(noiseIr(3000, 2, 6)), reclaimer);
  const KernelFn fn = findKernel(Atom::Convolve, 1, 0b100);  // (BR.AA: pos a Spl value)
  REQUIRE(fn != nullptr);
  ConvolveState st{};
  StateInit init;
  initState(Atom::Convolve, &st, init);
  std::vector<float> xl(512, 0.0f), xr(512, 0.0f), yl(512), yr(512);
  const float* ins[3] = {xl.data(), xr.data(), kPos0};
  float* outs[2] = {yl.data(), yr.data()};
  const KernelArgs args{ins, outs, &st, &slot, 512, 3, 2, 0};
  xl[0] = 1.0f;
  fn(args);
  xl[0] = 0.0f;
  slot.setConvolver(ConvEngine::build(noiseIr(2000, 2, 7)), reclaimer);
  fn(args);  // not silent for the tail yet: the fade runs
  CHECK(slot.convolver()->fading());
  while (!decayStateSmall(Atom::Convolve, &st, 0.0f)) fn(args);
  fn(args);  // silent past the tail: the fade has nothing to cross and ends
  CHECK_FALSE(slot.convolver()->fading());
  slot.sweep(reclaimer);
  slot.setConvolver(ConvEngine::build(noiseIr(2500, 2, 8)), reclaimer);  // published at once (no fade to wait for)
  CHECK_FALSE(slot.convolverPending());
  CHECK(slot.convolverView()->irFrames() == 2500);
  CHECK(slot.convolver()->fading());
  fn(args);  // still silent: this fade is skipped at its first call
  CHECK_FALSE(slot.convolver()->fading());
}

TEST_CASE("CV.1 convolve atom: after the engine's tail of silent input the output is exactly 0 and the state is small") {
  pq::EpochReclaimer reclaimer(1);
  SampleSlot slot;
  const ConvIr ir = noiseIr(30000, 2, 6);
  slot.setConvolver(ConvEngine::build(ir), reclaimer);
  const uint32_t tail = slot.convolver()->tailFrames();
  CHECK(tail >= ir.frames());
  CHECK(tail <= ir.frames() + 3 * kConvMaxPartition + 2 * kConvBlock);
  const KernelInfo& info = kernelInfo(Atom::Convolve);
  CHECK(info.oneLane);
  CHECK(findKernel(Atom::Convolve, 8, 0) == nullptr);
  const KernelFn fn = findKernel(Atom::Convolve, 1, 0b100);  // (BR.AA: pos a Spl value)
  REQUIRE(fn != nullptr);
  CHECK(hasDecayState(Atom::Convolve));
  ConvolveState st{};
  StateInit init;
  initState(Atom::Convolve, &st, init);
  constexpr uint32_t kB = 256;
  std::vector<float> xl(kB, 0.0f), xr(kB, 0.0f), yl(kB), yr(kB);
  const float* ins[3] = {xl.data(), xr.data(), kPos0};
  float* outs[2] = {yl.data(), yr.data()};
  const KernelArgs args{ins, outs, &st, &slot, kB, 3, 2, 0};
  xl[3] = 1.0f;
  xr[10] = -0.5f;
  fn(args);
  xl[3] = 0.0f;
  xr[10] = 0.0f;
  uint64_t silent = 0;
  bool small = false, nonZeroAfterSmall = false, sounded = false;
  for (uint32_t b = 0; b < (tail + 20000) / kB; ++b) {
    fn(args);
    silent += kB;
    for (uint32_t i = 0; i < kB; ++i) {
      if (yl[i] != 0.0f || yr[i] != 0.0f) {
        sounded = true;
        if (small) nonZeroAfterSmall = true;
      }
    }
    const bool s = decayStateSmall(Atom::Convolve, &st, 1e-9f);
    if (s && !small) MESSAGE("small after " << silent << " silent frames (tail " << tail << ")");
    if (!s) CHECK(silent < tail);
    small = small || s;
  }
  CHECK(sounded);
  CHECK(small);
  CHECK_FALSE(nonZeroAfterSmall);
  // No engine: silence and an immediately small state.
  SampleSlot empty;
  ConvolveState st2{};
  const KernelArgs a2{ins, outs, &st2, &empty, kB, 3, 2, 0};
  fn(a2);
  CHECK(peakOf(yl) == 0.0);
  CHECK(decayStateSmall(Atom::Convolve, &st2, 0.0f));
}

TEST_CASE("AU1225 convolve atom: a residue of at most kConvQuiet is silence: at rest after the tail, the output exactly 0; above it is sound") {
  pq::EpochReclaimer reclaimer(1);
  SampleSlot slot;
  slot.setConvolver(ConvEngine::build(noiseIr(3000, 2, 6)), reclaimer);
  const uint32_t tail = slot.convolver()->tailFrames();
  const KernelFn fn = findKernel(Atom::Convolve, 1, 0b100);
  REQUIRE(fn != nullptr);
  constexpr uint32_t kB = 331;  // (more than a chunk, not a multiple of 8)
  std::vector<float> xl(kB, 0.0f), xr(kB, 0.0f), yl(kB), yr(kB);
  const float* ins[3] = {xl.data(), xr.data(), kPos0};
  float* outs[2] = {yl.data(), yr.data()};
  ConvolveState st{};
  const KernelArgs args{ins, outs, &st, &slot, kB, 3, 2, 0};
  xl[5] = 1.0f;
  fn(args);
  // What an echo in the same circuit leaves: never exactly 0.
  std::fill(xl.begin(), xl.end(), pq::dsp::kConvQuiet);
  std::fill(xr.begin(), xr.end(), -pq::dsp::kConvQuiet);
  for (uint32_t done = 0; done < tail; done += kB) {
    CHECK_FALSE(decayStateSmall(Atom::Convolve, &st, 0.0f));
    fn(args);
  }
  CHECK(decayStateSmall(Atom::Convolve, &st, 0.0f));
  fn(args);
  CHECK(peakOf(yl) == 0.0);
  CHECK(peakOf(yr) == 0.0);
  // The last frame alone, in the tail of the vector loop, and either channel: heard.
  xr[kB - 1] = 2.0f * pq::dsp::kConvQuiet;
  fn(args);
  CHECK_FALSE(decayStateSmall(Atom::Convolve, &st, 0.0f));
  xr[kB - 1] = std::numeric_limits<float>::quiet_NaN();
  fn(args);
  CHECK_FALSE(decayStateSmall(Atom::Convolve, &st, 0.0f));
}

TEST_CASE("CP.7 convolve atom: an engine nothing ever sounded in is at rest at once; another atom on it knows what is in it") {
  pq::EpochReclaimer reclaimer(1);
  SampleSlot slot;
  slot.setConvolver(ConvEngine::build(noiseIr(30000, 2, 6)), reclaimer);
  const uint32_t tail = slot.convolver()->tailFrames();
  const KernelFn fn = findKernel(Atom::Convolve, 1, 0b100);
  REQUIRE(fn != nullptr);
  constexpr uint32_t kB = 256;
  std::vector<float> xl(kB, 0.0f), xr(kB, 0.0f), yl(kB), yr(kB);
  const float* ins[3] = {xl.data(), xr.data(), kPos0};
  float* outs[2] = {yl.data(), yr.data()};
  ConvolveState a{}, b{};
  const KernelArgs first{ins, outs, &a, &slot, kB, 3, 2, 0}, second{ins, outs, &b, &slot, kB, 3, 2, 0};
  fn(first);
  CHECK(decayStateSmall(Atom::Convolve, &a, 0.0f));
  xr[7] = 0.25f;
  fn(first);
  xr[7] = 0.0f;
  CHECK_FALSE(decayStateSmall(Atom::Convolve, &a, 0.0f));
  // A new image's atom takes over while the tail rings: at rest once that is over, no earlier.
  uint64_t silent = 0;
  do {
    fn(second);
    silent += kB;
    REQUIRE(silent < 2 * uint64_t{tail});
  } while (!decayStateSmall(Atom::Convolve, &b, 0.0f));
  CHECK(silent >= tail);
  CHECK(silent < tail + kB);
  fn(second);
  CHECK(peakOf(yl) == 0.0);
  CHECK(peakOf(yr) == 0.0);
}

TEST_CASE("CV.1 convolve prep: trim, length, reverse, stretch, resampling, decay, normalisation") {
  const double fs = 48000.0;
  std::vector<float> ramp(1000);
  for (uint32_t i = 0; i < 1000; ++i) ramp[i] = static_cast<float>(i + 1);
  const float* one[1] = {ramp.data()};
  auto energy = [](const ConvIr& ir) {
    double e = 0.0;
    for (uint32_t c = 0; c < ir.channels; ++c)
      for (float v : ir.ch[c]) e += static_cast<double>(v) * v;
    return e / ir.channels;
  };
  {
    const ConvIr ir = prepareIr(one, 1, 1000, fs, fs, ConvPrep{});
    REQUIRE(ir.channels == 1);
    CHECK(ir.frames() == 1000);
    CHECK(energy(ir) == doctest::Approx(kConvEnergy).epsilon(1e-6));
    CHECK(ir.ch[0][999] / ir.ch[0][0] == doctest::Approx(1000.0).epsilon(1e-5));
  }
  {
    ConvPrep p;
    p.start = 100.0 / fs;
    p.length = 300.0 / fs;
    p.reverse = true;
    const ConvIr ir = prepareIr(one, 1, 1000, fs, fs, p);
    REQUIRE(ir.frames() == 300);
    CHECK(ir.ch[0][0] / ir.ch[0][299] == doctest::Approx(400.0 / 101.0).epsilon(1e-5));  // frames 399 … 100, backwards
  }
  {
    ConvPrep p;
    p.stretch = 2.0;
    const ConvIr ir = prepareIr(one, 1, 1000, fs, fs, p);
    CHECK(ir.frames() >= 1999);
    CHECK(ir.frames() <= 2001 + 64);
    const ConvIr r = prepareIr(one, 1, 1000, 44100.0, fs, ConvPrep{});  // 44.1 kHz → 48 kHz: 1000 · 48 / 44.1 frames
    CHECK(std::abs(static_cast<double>(r.frames()) - 1000.0 * 48000.0 / 44100.0) <= 64.0);
  }
  {
    std::vector<float> flat(48000, 1.0f);
    const float* f[1] = {flat.data()};
    ConvPrep p;
    p.decay = 0.5;
    const ConvIr ir = prepareIr(f, 1, 48000, fs, fs, p);
    CHECK(ir.ch[0][24000] / ir.ch[0][0] == doctest::Approx(0.001).epsilon(1e-3));  // −60 dB at 0.5 s
  }
  {  // BR.X: a source longer than the 20 s cap: only what the kept output reads is copied (the start, or the end with
     // Reverse), and the result is the same as from that part alone (copy and resample paths)
    const uint32_t n = static_cast<uint32_t>(26.0 * fs);
    std::vector<float> x(n);
    for (uint32_t i = 0; i < n; ++i) x[i] = static_cast<float>(std::sin(0.001 * i) + 0.25 * std::sin(0.37 * i));
    const float* f[1] = {x.data()};
    const auto cap = static_cast<uint32_t>(kConvMaxSeconds * fs);
    for (const bool rev : {false, true}) {
      ConvPrep p;
      p.reverse = rev;
      const ConvIr ir = prepareIr(f, 1, n, fs, fs, p);
      REQUIRE(ir.frames() == cap);
      const double k = ir.ch[0][1] / x[rev ? n - 2 : 1];  // (x[0] = 0)
      CHECK(ir.ch[0][cap - 1] == doctest::Approx(k * x[rev ? n - cap : cap - 1]).epsilon(1e-5));
      p.stretch = 1.25;  // resampled: the same as from the 17 s it reads (16 s and the taps past them)
      const ConvIr a = prepareIr(f, 1, n, fs, fs, p);
      const uint32_t part = static_cast<uint32_t>(17.0 * fs);
      const float* g[1] = {x.data() + (rev ? n - part : 0)};
      const ConvIr b = prepareIr(g, 1, part, fs, fs, p);
      REQUIRE(a.frames() == b.frames());
      double worst = 0.0;
      for (uint32_t i = 0; i < a.frames(); ++i) worst = std::max(worst, static_cast<double>(std::fabs(a.ch[0][i] - b.ch[0][i])));
      CHECK(worst < 1e-6);
    }
  }
  {
    std::vector<float> zeros(100, 0.0f);
    const float* z[1] = {zeros.data()};
    CHECK(prepareIr(z, 1, 100, fs, fs, ConvPrep{}).channels == 0);
    CHECK(prepareIr(z, 1, 0, fs, fs, ConvPrep{}).channels == 0);
  }
}

TEST_CASE("CV.2 built-in IRs: deterministic, stereo and decorrelated, normalised; measured RT60 within 10 % of nominal") {
  for (const double fs : {48000.0, 44100.0}) {
    for (uint32_t k = 1; k <= kConvBuiltinCount; ++k) {
      const ConvBuiltin b = static_cast<ConvBuiltin>(k);
      const ConvBuiltinInfo& info = convBuiltinInfo(b);
      CAPTURE(info.name);
      CAPTURE(fs);
      const ConvIr d = builtinIr(b, fs), d2 = builtinIr(b, fs);
      REQUIRE(d.channels == 2);
      CHECK(d.ch[0] == d2.ch[0]);  // deterministic
      CHECK(d.ch[0] != d.ch[1]);   // decorrelated channels
      double e = 0.0;
      for (uint32_t c = 0; c < 2; ++c)
        for (const float v : d.ch[c]) e += static_cast<double>(v) * v;
      CHECK(e / 2.0 == doctest::Approx(kConvEnergy).epsilon(1e-5));
      const double rt = measureRt60(d);
      MESSAGE(info.name << " @ " << fs << ": nominal " << info.rt60 << " s, measured " << rt << " s, " << d.frames() << " frames");
      CHECK(std::fabs(rt / info.rt60 - 1.0) < 0.10);
    }
  }
  // Each sounds different: no two share an RT60 within 10 %, or they differ in spectrum (Plate vs Spring).
  CHECK(convBuiltinInfo(ConvBuiltin::Room).rt60 < convBuiltinInfo(ConvBuiltin::Chamber).rt60);
  CHECK(convBuiltinOf(0.0) == kConvDefaultBuiltin);
  CHECK(convBuiltinOf(9.0) == kConvDefaultBuiltin);
  CHECK(convBuiltinOf(3.0) == ConvBuiltin::Plate);
}

TEST_CASE("CV.2 measureRt60: an exponentially decaying noise of known RT60; summariseIr's envelope") {
  const double fs = 48000.0;
  for (const double rt : {0.3, 1.0, 4.0}) {
    ConvIr ir;
    ir.rate = fs;
    ir.channels = 1;
    const auto n = static_cast<uint32_t>(rt * 1.3 * fs);
    std::mt19937 rng(7);
    std::normal_distribution<float> g(0.0f, 1.0f);
    ir.ch[0].resize(n);
    for (uint32_t i = 0; i < n; ++i) ir.ch[0][i] = static_cast<float>(g(rng) * std::exp(-6.907755 * i / (rt * fs)));
    CHECK(measureRt60(ir) == doctest::Approx(rt).epsilon(0.05));
    const float* ch[1] = {ir.ch[0].data()};
    const ConvIrSummary s = summariseIr(convIrEnvelope(ch, 1, n, fs), ir, 42);
    CHECK(s.key == 42);
    CHECK(s.seconds == doctest::Approx(n / fs));
    CHECK(*std::max_element(s.peak.begin(), s.peak.end()) == 1.0f);
    CHECK(s.peak.front() > 0.5f);
    CHECK(s.peak.back() < 0.01f);  // −60 dB at rt, the last bin near −78 dB
  }
  {  // BR.X: the envelope's bins without a division per frame = floor(i * bins / frames) (odd lengths, fewer frames than bins)
    for (const uint32_t n : {1u, 7u, 255u, 257u, 1000u, 48001u}) {
      std::vector<float> x(n);
      for (uint32_t i = 0; i < n; ++i) x[i] = static_cast<float>((i * 2654435761u) % 1000u) / 1000.0f;
      std::array<float, kConvEnvelopeBins> ref{};
      for (uint32_t i = 0; i < n; ++i) {
        const auto b = static_cast<uint32_t>(static_cast<uint64_t>(i) * kConvEnvelopeBins / n);
        ref[b] = std::max(ref[b], x[i]);
      }
      const float top = *std::max_element(ref.begin(), ref.end());
      const float* c1[1] = {x.data()};
      const ConvIrEnvelope env = convIrEnvelope(c1, 1, n, fs);
      for (uint32_t b = 0; b < kConvEnvelopeBins; ++b) REQUIRE(env.peak[b] == (top > 0.0f ? ref[b] / top : 0.0f));
    }
  }
  ConvIr flat;
  flat.rate = fs;
  flat.channels = 1;
  flat.ch[0].assign(20, 1.0f);
  CHECK(measureRt60(flat) == 0.0);  // too short to tell
}

TEST_CASE("CV.1 convolve: process, run, a swap's fade and the kernel allocate nothing (RtScope)") {
  REQUIRE(pq::alloc_trap::installed());
  pq::EpochReclaimer reclaimer(1);
  SampleSlot slot;
  slot.setConvolver(ConvEngine::build(noiseIr(50000, 2, 1)), reclaimer);
  const KernelFn fn = findKernel(Atom::Convolve, 1, 0b100);  // (BR.AA: pos a Spl value)
  ConvolveState st{};
  std::vector<float> xl(2048, 0.1f), xr(2048, -0.2f), yl(2048), yr(2048);
  const float* ins[3] = {xl.data(), xr.data(), kPos0};
  float* outs[2] = {yl.data(), yr.data()};
  KernelArgs args{ins, outs, &st, &slot, 0, 2, 2, 0};
  const uint32_t sizes[] = {1, 64, 333, 2048, 17, 2047};
  CHECK(pq::alloc_trap::countRtViolations([&] {
          for (uint32_t r = 0; r < 60; ++r) {
            args.frames = sizes[r % 6];
            fn(args);
          }
        }) == 0);
  slot.setConvolver(ConvEngine::build(noiseIr(20000, 1, 2)), reclaimer);  // (off the audio thread)
  CHECK(slot.convolver()->fading());
  CHECK(pq::alloc_trap::countRtViolations([&] {
          for (uint32_t r = 0; r < 60; ++r) {
            args.frames = sizes[r % 6];
            fn(args);
          }
        }) == 0);
  CHECK_FALSE(slot.convolver()->fading());
}

// SL.3 (convolve.h "One IR, several engines"): N engines on one kernel — each its own history, the IR's data once.
TEST_CASE("SL.3 convolve: 8 engines on one kernel give 8 independent convolutions; the memory is one IR + 8 histories") {
  const ConvIr ir = noiseIr(96000, 2, 11);  // 2 s: every level and several partitions of the largest
  const std::shared_ptr<const ConvKernel> kernel = ConvKernel::build(ir);
  constexpr uint32_t kEngines = 8;
  const size_t n = 3 * 48000;
  std::vector<std::unique_ptr<ConvEngine>> shared;
  for (uint32_t i = 0; i < kEngines; ++i) shared.push_back(ConvEngine::build(kernel));
  for (const auto& e : shared) CHECK(e->kernel().get() == kernel.get());
  // Each engine its own input, run interleaved block by block (as the lanes of one unit are): its output is what an
  // engine of its own, alone, gives — bit for bit.
  std::mt19937 rng(5);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  std::vector<std::vector<std::vector<float>>> in(kEngines, std::vector<std::vector<float>>(2, std::vector<float>(n)));
  for (auto& x : in)
    for (auto& ch : x)
      for (float& v : ch) v = u(rng);
  std::vector<std::vector<std::vector<float>>> out(kEngines, std::vector<std::vector<float>>(2, std::vector<float>(n, 0.0f)));
  const uint32_t sizes[] = {64, 128, 333, 17, 2048};
  size_t pos = 0;
  for (size_t b = 0; pos < n; ++b) {
    const uint32_t len = static_cast<uint32_t>(std::min<size_t>(sizes[b % 5], n - pos));
    for (uint32_t i = 0; i < kEngines; ++i)
      shared[i]->process(in[i][0].data() + pos, in[i][1].data() + pos, out[i][0].data() + pos, out[i][1].data() + pos, len);
    pos += len;
  }
  for (const uint32_t i : {0u, 3u, 7u}) {
    CAPTURE(i);
    auto own = ConvEngine::build(ir);
    const auto want = render(*own, in[i], 256);
    CHECK(out[i][0] == want[0]);
    CHECK(out[i][1] == want[1]);
  }
  // The memory: the IR's data is the kernel's, once; an engine holds its history only.
  const size_t irBytes = kernel->bytes(), history = shared[0]->historyBytes();
  CHECK(irBytes >= 2 * 96000 * sizeof(float));  // (the spectra: at least the taps themselves)
  CHECK(history > 0);
  for (const auto& e : shared) CHECK(e->historyBytes() == history);
  const size_t all = irBytes + kEngines * history, apart = kEngines * (irBytes + history);
  MESSAGE("2 s stereo IR: kernel " << irBytes << " B, a history " << history << " B; 8 engines " << all << " B shared, "
                                   << apart << " B as 8 engines of their own");
  CHECK(all + (kEngines - 1) * irBytes == apart);
  CHECK(kernel.use_count() == 1 + kEngines);  // (nothing else copies it)
  // An engine outlives the others and the caller's reference: the kernel lives while one reads it.
  std::unique_ptr<ConvEngine> last = std::move(shared.back());
  shared.clear();
  std::weak_ptr<const ConvKernel> weak = last->kernel();
  CHECK(weak.use_count() == 2);
  last.reset();
  CHECK(weak.use_count() == 1);
}

TEST_CASE("SL.3 convolve: an engine on a shared kernel allocates nothing while it runs (RtScope)") {
  REQUIRE(pq::alloc_trap::installed());
  const std::shared_ptr<const ConvKernel> kernel = ConvKernel::build(noiseIr(50000, 2, 3));
  auto a = ConvEngine::build(kernel), b = ConvEngine::build(kernel);
  std::vector<float> xl(2048, 0.1f), xr(2048, -0.2f), yl(2048), yr(2048);
  const uint32_t sizes[] = {1, 64, 333, 2048, 17, 2047};
  CHECK(pq::alloc_trap::countRtViolations([&] {
          for (uint32_t r = 0; r < 60; ++r) {
            a->process(xl.data(), xr.data(), yl.data(), yr.data(), sizes[r % 6]);
            b->process(xr.data(), xl.data(), yl.data(), yr.data(), sizes[r % 6]);
          }
        }) == 0);
}
