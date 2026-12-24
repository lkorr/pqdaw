// SI.1 (docs/plans/SI.md "SI.1"; pq/dsp/imager.h, pq/dsp/atoms.h "Stereo"): the Stereo Imager's DSP —
//   curve      the monotone cubic through the nodes over log f (through every node, no overshoot, flat beyond the
//              ends), sanitising, Scale (mirror, clamp)
//   gains      constant power (gL² + gR² = 2 above the floor), +3.01 dB / the −48 dB floor at full pan; Boost off: the
//              louder side exactly 0 dB at every p, the same L : R ratio
//   design     FIR magnitude vs the target curve (≥ 200 Hz within 0.5 dB, both modes, 44.1 / 48 / 96 kHz; the error
//              below is reported); Linear: both channels symmetric about the same tap, latency = the measured delay;
//              Minimum: zero latency, the Linear magnitudes, minimum phase (its energy arrives first)
//   flat       Minimum: the engine passes its input bit for bit; Linear: a pure delay of the reported latency
//   swap       ConvEngine::setSwap (warm-up, linear fade) and SampleSlot's waiting swap (BR.X): the old engine alone during
//              the warm-up, the linear mix, the new alone; a swap during a fade waits (only the newest is played)
//   widen      mono sum = the input's (≤ −120 dB) for g ∈ {−2, −1, 0.5, 1, 2} on stereo noise; g = 0 bit-exact; −g =
//              the L / R exchange of +g for a mono input; correlation falls monotonically with |g|; D is all-pass;
//              silence → the state decays and flushes; RtScope
//   family     BR.AA: Scale as a runtime position — the blended pair within 0.6 dB of the exact design between grid
//              scales; the family engine = the plain one at a grid scale, the mirror below 0, the linear blend between,
//              a jump with no warm-up
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/convolve.h"
#include "pq/dsp/imager.h"
#include "pq/dsp/sample_slot.h"

using namespace pq::dsp;

namespace {

constexpr double kPi = std::numbers::pi;

ImagerCurve testCurve(bool boost = true) {
  ImagerCurve c;
  c.nodes = {{100.0, 0.0}, {400.0, -0.6}, {2000.0, 0.5}, {8000.0, -0.3}, {16000.0, 0.8}};
  c.boost = boost;
  return c;
}
// The test curve's pair at `scale` (BR.AA: Scale is the design's argument, no longer the curve's).
ImagerDesign designAt(double scale, ImagerMode mode, double rate, bool boost = true) {
  return designImager(testCurve(boost), scale, mode, rate);
}

double db(double g) { return 20.0 * std::log10(std::max(g, 1e-12)); }

std::complex<double> dtft(const std::vector<float>& h, double hz, double rate) {
  const double w = 2.0 * kPi * hz / rate;
  std::complex<double> acc = 0.0;
  for (size_t n = 0; n < h.size(); ++n) acc += static_cast<double>(h[n]) * std::polar(1.0, -w * static_cast<double>(n));
  return acc;
}

std::vector<std::vector<float>> noise(size_t n, uint32_t seed, bool mono = false) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<float> u(-1.0f, 1.0f);
  std::vector<std::vector<float>> x(2, std::vector<float>(n));
  for (size_t i = 0; i < n; ++i) {
    x[0][i] = u(rng);
    x[1][i] = mono ? x[0][i] : u(rng);
  }
  return x;
}

// The widen kernel on its own state block.
struct Widen {
  pq::AlignedBuffer<float> state;
  KernelFn fn = nullptr;
  explicit Widen(double rate = 48000.0) {
    StateInit init;
    init.sampleRate = rate;
    state = pq::AlignedBuffer<float>(stateBytes(Atom::Widen, init) / sizeof(float));
    initState(Atom::Widen, state.data(), init);
    fn = findKernel(Atom::Widen, 1, 0);
    REQUIRE(fn != nullptr);
  }
  // x through the atom at gain g (a constant, or per frame from gs), in blocks cycling through `blocks`.
  std::vector<std::vector<float>> run(const std::vector<std::vector<float>>& x, float g, const std::vector<float>* gs = nullptr,
                                      std::vector<uint32_t> blocks = {128, 31, 500, 1}) {
    const size_t n = x[0].size();
    std::vector<std::vector<float>> y(2, std::vector<float>(n, 0.0f));
    std::vector<float> gv(n, g);
    if (gs != nullptr) gv = *gs;
    size_t pos = 0;
    for (size_t b = 0; pos < n; ++b) {
      const auto len = static_cast<uint32_t>(std::min<size_t>(blocks[b % blocks.size()], n - pos));
      const float* ins[3] = {x[0].data() + pos, x[1].data() + pos, gv.data() + pos};
      float* outs[2] = {y[0].data() + pos, y[1].data() + pos};
      fn(KernelArgs{ins, outs, state.data(), nullptr, len, 3, 2, 0});
      pos += len;
    }
    return y;
  }
};

double correlation(const std::vector<float>& a, const std::vector<float>& b, size_t from) {
  double ab = 0.0, aa = 0.0, bb = 0.0;
  for (size_t i = from; i < a.size(); ++i) {
    ab += static_cast<double>(a[i]) * b[i];
    aa += static_cast<double>(a[i]) * a[i];
    bb += static_cast<double>(b[i]) * b[i];
  }
  return ab / std::sqrt(aa * bb);
}

}  // namespace

TEST_CASE("SI.1 imager curve: a monotone cubic through the nodes over log f, flat beyond the ends") {
  CHECK(imagerPan({}, 1000.0) == 0.0);
  const ImagerNode one[] = {{500.0, 0.4}};
  CHECK(imagerPan(one, 20.0) == 0.4);
  CHECK(imagerPan(one, 20000.0) == 0.4);
  const ImagerCurve c = testCurve();
  for (const ImagerNode& n : c.nodes) CHECK(imagerPan(c.nodes, n.freq) == doctest::Approx(n.pan).epsilon(1e-12));
  CHECK(imagerPan(c.nodes, 20.0) == 0.0);
  CHECK(imagerPan(c.nodes, 20000.0) == 0.8);
  // Between two nodes the curve stays between their values and moves one way (no overshoot, no wiggle).
  for (size_t i = 0; i + 1 < c.nodes.size(); ++i) {
    const double lo = std::min(c.nodes[i].pan, c.nodes[i + 1].pan), hi = std::max(c.nodes[i].pan, c.nodes[i + 1].pan);
    const double dir = c.nodes[i + 1].pan - c.nodes[i].pan;
    double last = c.nodes[i].pan;
    for (int k = 1; k <= 200; ++k) {
      const double f = c.nodes[i].freq * std::pow(c.nodes[i + 1].freq / c.nodes[i].freq, k / 200.0);
      const double p = imagerPan(c.nodes, f);
      REQUIRE(p >= lo - 1e-12);
      REQUIRE(p <= hi + 1e-12);
      REQUIRE((p - last) * dir >= -1e-12);
      last = p;
    }
  }
  // It is a curve over LOG frequency: the geometric midpoint of two nodes with flat neighbours is the mean.
  ImagerCurve two;
  two.nodes = {{100.0, -1.0}, {10000.0, 1.0}};
  CHECK(imagerPan(two.nodes, 1000.0) == doctest::Approx(0.0).scale(1.0));
  // Scale: mirrors when negative, clamps at ±1.
  CHECK(imagerPanEff(two, -1.0, 10000.0) == -1.0);
  CHECK(imagerPanEff(two, 2.0, 3000.0) == std::clamp(2.0 * imagerPan(two.nodes, 3000.0), -1.0, 1.0));
  CHECK(imagerPanEff(two, 2.0, 10000.0) == 1.0);
  // Sanitising: sorted, clamped, clusters merged, non-finite dropped, at most kImagerMaxNodes.
  std::vector<ImagerNode> raw = {{5000.0, 2.0}, {5.0, -0.5}, {1000.0, 0.1}, {1000.05, 0.3}, {std::nan(""), 0.0}};
  sanitiseImagerNodes(raw);
  REQUIRE(raw.size() == 3);
  CHECK(raw[0] == ImagerNode{20.0, -0.5});
  CHECK(raw[1] == ImagerNode{1000.0, 0.3});
  CHECK(raw[2] == ImagerNode{5000.0, 1.0});
  std::vector<ImagerNode> many;
  for (int i = 0; i < 200; ++i) many.push_back({20.0 * std::pow(1000.0, i / 199.0), 0.0});
  sanitiseImagerNodes(many);
  CHECK(many.size() == kImagerMaxNodes);
  CHECK(imagerFlat(ImagerCurve{}));
  CHECK(imagerFlat(ImagerCurve{{{100.0, 0.0}, {1000.0, 0.0}}, true}));
  CHECK(designAt(0.0, ImagerMode::Linear, 48000.0).flat);  // (Scale 0: a flat design of any curve)
  CHECK_FALSE(imagerFlat(testCurve()));
}

TEST_CASE("SI.1 imager gains: constant power with a −48 dB floor; Boost off keeps the ratio with the louder side at 0 dB") {
  const double floor = std::pow(10.0, kImagerFloorDb / 20.0);
  CHECK(imagerGains(0.0, true).l == 1.0);
  CHECK(imagerGains(0.0, true).r == 1.0);
  CHECK(db(imagerGains(1.0, true).r) == doctest::Approx(3.0103).epsilon(1e-4));
  CHECK(imagerGains(1.0, true).l == doctest::Approx(floor));
  CHECK(imagerGains(-1.0, true).r == doctest::Approx(floor));
  CHECK(db(imagerGains(-1.0, true).l) == doctest::Approx(3.0103).epsilon(1e-4));
  for (int i = -1000; i <= 1000; ++i) {
    const double p = i / 1000.0;
    const ImagerGains g = imagerGains(p, true), cut = imagerGains(p, false);
    const bool floored = std::min(g.l, g.r) <= floor * 1.0000001;
    if (!floored) CHECK(g.l * g.l + g.r * g.r == doctest::Approx(2.0).epsilon(1e-12));
    else CHECK(std::abs(p) > 0.99);  // (the floor: only the last 0.4 % of the pan range)
    CHECK(g.l >= floor);
    CHECK(g.r >= floor);
    CHECK((g.r >= g.l) == (p >= 0.0));
    // Boost off: the louder side is exactly 0 dB, the other the constant-power ratio (or the floor).
    CHECK(std::max(cut.l, cut.r) == 1.0);
    CHECK(std::min(cut.l, cut.r) >= floor);
    const double th = (p + 1.0) * kPi / 4.0, ratio = std::min(std::cos(th), std::sin(th)) / std::max(std::cos(th), std::sin(th));
    CHECK(std::min(cut.l, cut.r) == doctest::Approx(std::max(ratio, floor)).epsilon(1e-12));
    CHECK((cut.r >= cut.l) == (p >= 0.0));
  }
}

TEST_CASE("SI.1 imager design: the FIR pair's magnitude follows the target (≥ 200 Hz within 0.5 dB), both modes") {
  for (const double rate : {44100.0, 48000.0, 96000.0}) {
    for (const bool boost : {true, false}) {
      const ImagerCurve c = testCurve(boost);
      for (const ImagerMode mode : {ImagerMode::Linear, ImagerMode::Minimum}) {
        CAPTURE(rate);
        CAPTURE(boost);
        CAPTURE(static_cast<int>(mode));
        const ImagerDesign d = designImager(c, 1.0, mode, rate);
        REQUIRE(d.ir.channels == 2);
        REQUIRE(d.ir.frames() == imagerTaps(rate));
        CHECK(d.latency == (mode == ImagerMode::Linear ? imagerLatencyFrames(rate) : 0u));
        CHECK_FALSE(d.flat);
        double worstHigh = 0.0, worstLow = 0.0;
        for (int k = 0; k <= 240; ++k) {
          const double hz = 30.0 * std::pow(20000.0 / 30.0, k / 240.0);
          const ImagerGains want = imagerGains(imagerPanEff(c, 1.0, hz), boost);
          const double eL = std::fabs(db(std::abs(dtft(d.ir.ch[0], hz, rate))) - db(want.l));
          const double eR = std::fabs(db(std::abs(dtft(d.ir.ch[1], hz, rate))) - db(want.r));
          (hz >= 200.0 ? worstHigh : worstLow) = std::max(hz >= 200.0 ? worstHigh : worstLow, std::max(eL, eR));
        }
        CHECK(worstHigh <= 0.5);
        CHECK(worstLow <= 3.0);
        if (rate == 48000.0)
          MESSAGE(std::string(mode == ImagerMode::Linear ? "Linear" : "Minimum") << std::string(boost ? ", boost" : ", cut only") << ": worst error "
                  << worstHigh << " dB at ≥ 200 Hz, " << worstLow << " dB at 30 … 200 Hz");
      }
    }
  }
  CHECK(imagerLatencyFrames(48000.0) == 1023);
  CHECK(imagerTaps(48000.0) == 2047);
  CHECK(imagerLatencyFrames(44100.0) == 940);
}

TEST_CASE("SI.1 imager design, Linear: both channels are symmetric about the same tap, and the engine's delay is the latency") {
  const double rate = 48000.0;
  const ImagerDesign d = designAt(1.0, ImagerMode::Linear, rate);
  const uint32_t h = d.latency, N = d.ir.frames();
  REQUIRE(N == 2 * h + 1);
  for (uint32_t c = 0; c < 2; ++c)
    for (uint32_t i = 0; i < h; ++i) REQUIRE(d.ir.ch[c][i] == d.ir.ch[c][N - 1 - i]);
  // Equal phase: both responses are e^(−jωh) times a real, positive number at every frequency.
  for (const double hz : {60.0, 250.0, 1000.0, 3300.0, 9000.0, 18000.0}) {
    const std::complex<double> rot = std::polar(1.0, 2.0 * kPi * hz / rate * h);
    const std::complex<double> l = dtft(d.ir.ch[0], hz, rate) * rot, r = dtft(d.ir.ch[1], hz, rate) * rot;
    CHECK(l.real() > 0.0);
    CHECK(r.real() > 0.0);
    CHECK(std::fabs(l.imag()) < 1e-6);
    CHECK(std::fabs(r.imag()) < 1e-6);
  }
  // Measured through the engine: an impulse comes out centred on frame `latency` (the response's peak and its centre
  // of energy), on both channels.
  auto e = ConvEngine::build(d.ir);
  std::vector<float> xl(4096, 0.0f), xr(4096, 0.0f), yl(4096), yr(4096);
  xl[0] = xr[0] = 1.0f;
  e->process(xl.data(), xr.data(), yl.data(), yr.data(), 4096);
  for (const auto* y : {&yl, &yr}) {
    size_t peak = 0;
    double num = 0.0, den = 0.0;
    for (size_t i = 0; i < y->size(); ++i) {
      if (std::fabs((*y)[i]) > std::fabs((*y)[peak])) peak = i;
      num += static_cast<double>(i) * (*y)[i] * (*y)[i];
      den += static_cast<double>((*y)[i]) * (*y)[i];
    }
    CHECK(peak == h);
    CHECK(num / den == doctest::Approx(static_cast<double>(h)).epsilon(1e-4));
  }
}

TEST_CASE("SI.1 imager design, Minimum: zero latency, the Linear design's magnitudes, minimum phase") {
  const double rate = 48000.0;
  const ImagerCurve c = testCurve();
  const ImagerDesign lin = designImager(c, 1.0, ImagerMode::Linear, rate), min = designImager(c, 1.0, ImagerMode::Minimum, rate);
  CHECK(min.latency == 0);
  for (uint32_t ch = 0; ch < 2; ++ch) {
    // The same magnitudes.
    for (int k = 0; k <= 60; ++k) {
      const double hz = 30.0 * std::pow(20000.0 / 30.0, k / 60.0);
      CHECK(std::fabs(db(std::abs(dtft(min.ir.ch[ch], hz, rate))) - db(std::abs(dtft(lin.ir.ch[ch], hz, rate)))) < 0.05);
    }
    // Minimum phase: of all responses with these magnitudes its energy arrives first — its partial energy is at least
    // the linear-phase one's at every length — and it starts at once: the first tap is the largest.
    double eMin = 0.0, eLin = 0.0;
    size_t peak = 0;
    for (size_t n = 0; n < min.ir.ch[ch].size(); ++n) {
      eMin += static_cast<double>(min.ir.ch[ch][n]) * min.ir.ch[ch][n];
      eLin += static_cast<double>(lin.ir.ch[ch][n]) * lin.ir.ch[ch][n];
      REQUIRE(eMin >= eLin - 1e-9);
      if (std::fabs(min.ir.ch[ch][n]) > std::fabs(min.ir.ch[ch][peak])) peak = n;
    }
    CHECK(peak == 0);
    CHECK(eMin == doctest::Approx(eLin).epsilon(1e-3));
    // … and the phase is the Hilbert transform of the log magnitude: a real minimum-phase check is that the response
    // has no zero outside the unit circle, i.e. its winding number around 0 over one turn of the circle is 0.
    double turns = 0.0;
    std::complex<double> prev = dtft(min.ir.ch[ch], 0.0, rate);
    for (int k = 1; k <= 4096; ++k) {
      const std::complex<double> cur = dtft(min.ir.ch[ch], rate * k / 4096.0, rate);
      turns += std::arg(cur / prev);
      prev = cur;
    }
    CHECK(std::fabs(turns) < 1e-6);
  }
}

TEST_CASE("SI.1 imager design, flat curve: Minimum is the identity bit for bit, Linear a pure delay of the latency") {
  const double rate = 48000.0;
  const auto x = noise(6000, 3);
  const std::pair<ImagerCurve, double> flats[] = {{ImagerCurve{}, 1.0}, {testCurve(), 0.0}, {ImagerCurve{{{200.0, 0.0}}, false}, 1.5}};
  for (const auto& [c, scale] : flats) {
    const ImagerDesign min = designImager(c, scale, ImagerMode::Minimum, rate);
    CHECK(min.flat);
    REQUIRE(min.ir.frames() == 1);
    auto e = ConvEngine::build(min.ir);
    std::vector<float> yl(6000), yr(6000);
    size_t pos = 0;
    for (const uint32_t len : {1u, 64u, 333u, 2048u, 17u, 3537u}) {
      e->run(x[0].data() + pos, x[1].data() + pos, yl.data() + pos, yr.data() + pos, len);
      pos += len;
    }
    REQUIRE(pos == 6000);
    CHECK(yl == x[0]);
    CHECK(yr == x[1]);
    const ImagerDesign lin = designImager(c, scale, ImagerMode::Linear, rate);
    CHECK(lin.flat);
    const uint32_t h = lin.latency;
    CHECK(h == imagerLatencyFrames(rate));
    auto el = ConvEngine::build(lin.ir);
    el->process(x[0].data(), x[1].data(), yl.data(), yr.data(), 6000);
    double worst = 0.0;
    for (size_t i = 0; i < 6000; ++i) {
      worst = std::max(worst, std::fabs(static_cast<double>(yl[i]) - (i >= h ? x[0][i - h] : 0.0f)));
      worst = std::max(worst, std::fabs(static_cast<double>(yr[i]) - (i >= h ? x[1][i - h] : 0.0f)));
    }
    CHECK(worst == 0.0);  // (the engine runs a unit impulse as a delay line: the input's bits)
  }
}

// BR.AA: the Scale family (pq/dsp/imager.h "Scale", pq/dsp/convolve.h "Families").
TEST_CASE("BR.AA imager family: between grid scales the blended pair puts each band where the exact design does") {
  // The measure is what is heard: a band's image position (R² − L²)/(R² + L²) and its level (L² + R²), against the
  // exact law at that scale (dB per channel near the −48 dB floor would weigh an inaudible −29 vs −24 dB side).
  const double rate = 48000.0;
  for (const ImagerMode mode : {ImagerMode::Linear, ImagerMode::Minimum}) {
    const double step = imagerFamilyStep(mode);
    for (const bool boost : {true, false}) {
      double worstPos = 0.0, worstDb = 0.0;
      for (const double s : {0.1, 0.4, 0.9, 1.1, 1.6, -0.35, -1.85}) {
        const float pos = imagerFamilyPos(s, mode);
        const auto e = static_cast<uint32_t>(pos);
        const double a = pos - e, si = kImagerMinScale + step * e, sj = si + step;
        const ImagerDesign di = designAt(si, mode, rate, boost), dj = designAt(sj, mode, rate, boost);
        std::vector<float> h[2];
        for (uint32_t c = 0; c < 2; ++c) {
          h[c].assign(imagerTaps(rate), 0.0f);
          for (size_t n = 0; n < h[c].size(); ++n) {
            // (a flat design is one tap at the latency: the family pads it to N taps)
            const float x = di.flat ? (n == di.latency ? 1.0f : 0.0f) : di.ir.ch[c][n];
            const float y = dj.flat ? (n == dj.latency ? 1.0f : 0.0f) : dj.ir.ch[c][n];
            h[c][n] = static_cast<float>((1.0 - a) * x + a * y);
          }
        }
        for (int k = 0; k <= 120; ++k) {
          const double hz = 200.0 * std::pow(20000.0 / 200.0, k / 120.0);
          const ImagerGains g = imagerGains(imagerPanEff(testCurve(boost), s, hz), boost);
          const double l = std::abs(dtft(h[0], hz, rate)), r = std::abs(dtft(h[1], hz, rate));
          const double ePos = std::fabs((r * r - l * l) / (r * r + l * l) - (g.r * g.r - g.l * g.l) / (g.r * g.r + g.l * g.l));
          const double eDb = std::fabs(db(std::sqrt(l * l + r * r)) - db(std::sqrt(g.l * g.l + g.r * g.r)));
          worstPos = std::max(worstPos, ePos);
          worstDb = std::max(worstDb, eDb);
        }
      }
      MESSAGE(std::string(mode == ImagerMode::Linear ? "Linear" : "Minimum") << std::string(boost ? ", boost" : ", cut only") << ": image position within "
              << worstPos << ", level within " << worstDb << " dB");
      CHECK(worstPos <= 0.02);
      CHECK(worstDb <= 0.15);
    }
  }
}

TEST_CASE("BR.AA imager family: an engine on the family is the plain engine at a grid scale, the linear blend between, the mirror below 0; the position moves with no warm-up") {
  const double rate = 48000.0;
  const ImagerFamily fam = designImagerFamily(testCurve(), ImagerMode::Linear, rate);
  REQUIRE(fam.family != nullptr);
  REQUIRE_FALSE(fam.flat);
  CHECK(fam.latency == imagerLatencyFrames(rate));
  CHECK(fam.family->entries.size() == imagerFamilyEntries(ImagerMode::Linear));
  CHECK(imagerFamilyEntries(ImagerMode::Linear) == 17);
  CHECK(imagerFamilyEntries(ImagerMode::Minimum) == 33);
  CHECK(fam.family->kernels.size() == (imagerFamilyEntries(ImagerMode::Linear) + 1) / 2);
  CHECK(fam.family->valid());
  const size_t n = 9000;
  const auto x = noise(n, 21);
  auto plain = [&](const ConvIr& ir) {
    std::vector<float> l(n), r(n);
    ConvEngine::build(ir)->process(x[0].data(), x[1].data(), l.data(), r.data(), static_cast<uint32_t>(n));
    return std::pair{l, r};
  };
  auto familyAt = [&](float pos) {
    std::vector<float> l(n), r(n);
    auto e = ConvEngine::build(fam.family);
    REQUIRE(e != nullptr);
    CHECK(e->entries() == imagerFamilyEntries(ImagerMode::Linear));
    size_t at = 0;
    for (const uint32_t len : {1u, 64u, 333u, 2048u, 17u, 6537u}) {
      e->run(x[0].data() + at, x[1].data() + at, l.data() + at, r.data() + at, len, &pos, 0);
      at += len;
    }
    return std::pair{l, r};
  };
  // At 100 %: the plain engine on the same design, bit for bit.
  CHECK(familyAt(imagerFamilyPos(1.0, ImagerMode::Linear)) == plain(designAt(1.0, ImagerMode::Linear, rate).ir));
  // At −100 %: the +100 % pair with L and R exchanged — the −100 % design to float rounding.
  {
    const auto [l, r] = familyAt(imagerFamilyPos(-1.0, ImagerMode::Linear));
    const auto [wl, wr] = plain(designAt(-1.0, ImagerMode::Linear, rate).ir);
    double worst = 0.0;
    for (size_t i = 0; i < n; ++i) worst = std::max({worst, std::fabs(double(l[i]) - wl[i]), std::fabs(double(r[i]) - wr[i])});
    CHECK(worst < 1e-5);
  }
  // At 0: the identity, h frames late.
  {
    const auto [l, r] = familyAt(imagerFamilyPos(0.0, ImagerMode::Linear));
    double worst = 0.0;
    for (size_t i = 0; i < n; ++i) {
      const float wl = i >= fam.latency ? x[0][i - fam.latency] : 0.0f, wr = i >= fam.latency ? x[1][i - fam.latency] : 0.0f;
      worst = std::max({worst, std::fabs(double(l[i]) - wl), std::fabs(double(r[i]) - wr)});
    }
    CHECK(worst < 1e-6);
  }
  // At 90 %: 0.6 · the 100 % output + 0.4 · the 75 % one (convolution is linear in the filter).
  {
    const auto [l, r] = familyAt(imagerFamilyPos(0.9, ImagerMode::Linear));
    const auto [al, ar] = plain(designAt(0.75, ImagerMode::Linear, rate).ir);
    const auto [bl, br] = plain(designAt(1.0, ImagerMode::Linear, rate).ir);
    double worst = 0.0;
    for (size_t i = 0; i < n; ++i)
      worst = std::max({worst, std::fabs(l[i] - (0.4 * al[i] + 0.6 * bl[i])), std::fabs(r[i] - (0.4 * ar[i] + 0.6 * br[i]))});
    CHECK(worst < 1e-5);
  }
  // A position that jumps mid-stream: from the jump's next tick on, the output is the new filter's on the WHOLE history
  // (no warm-up: the history is shared) — up to the partitions computed before the jump (the output ring holds them).
  {
    auto e = ConvEngine::build(fam.family);
    std::vector<float> l(n), r(n);
    const float p1 = imagerFamilyPos(1.0, ImagerMode::Linear), p2 = imagerFamilyPos(-0.5, ImagerMode::Linear);
    e->run(x[0].data(), x[1].data(), l.data(), r.data(), 4096, &p1, 0);
    e->run(x[0].data() + 4096, x[1].data() + 4096, l.data() + 4096, r.data() + 4096, static_cast<uint32_t>(n - 4096), &p2, 0);
    const auto [wl, wr] = plain(designAt(-0.5, ImagerMode::Linear, rate).ir);
    double worst = 0.0;
    for (size_t i = 4096 + 2 * imagerTaps(rate); i < n; ++i)  // (the largest partition's period has passed: 2 N is ample)
      worst = std::max({worst, std::fabs(double(l[i]) - wl[i]), std::fabs(double(r[i]) - wr[i])});
    CHECK(worst < 1e-5);
  }
  // A flat curve: one entry, the unit impulse (the copy / delay line), whatever the position.
  const ImagerFamily flat = designImagerFamily(ImagerCurve{}, ImagerMode::Minimum, rate);
  CHECK(flat.flat);
  CHECK(flat.family->entries.size() == 1);
  CHECK(flat.family->kernels[0]->irFrames() == 1);
  // Not a family: kernels of different layouts.
  ConvFamily bad = *fam.family;
  bad.kernels.push_back(ConvKernel::build(designAt(1.0, ImagerMode::Linear, 44100.0).ir));
  bad.entries.push_back({static_cast<uint16_t>(bad.kernels.size() - 1), false});
  CHECK_FALSE(bad.valid());
  CHECK(ConvEngine::build(std::make_shared<const ConvFamily>(bad)) == nullptr);
}

TEST_CASE("SI.1 imager swap: warm-up, then a linear fade; a swap during a fade waits and only the newest is played") {
  pq::EpochReclaimer reclaimer(1);
  const auto id = *reclaimer.registerReader();
  const double rate = 48000.0;
  const ConvIr a = designAt(1.0, ImagerMode::Linear, rate).ir;
  const ConvIr b = designAt(-1.0, ImagerMode::Linear, rate).ir;
  const ConvIr c = designAt(0.5, ImagerMode::Linear, rate).ir;
  const ConvIr d = designAt(2.0, ImagerMode::Linear, rate, false).ir;
  const uint32_t warm = imagerLatencyFrames(rate) + kImagerWarmFrames, fade = kImagerFadeFrames;
  auto make = [&](const ConvIr& ir) {
    auto e = ConvEngine::build(ir);
    e->setSwap(warm, fade, true);
    return e;
  };
  SampleSlot slot;
  slot.setConvolver(make(a), reclaimer);
  CHECK(slot.convolverView() != nullptr);
  const size_t n = 16000, swapAt = 5000, secondAt = swapAt + warm + 100, thirdAt = secondAt + 64;  // (both inside b's fade)
  const size_t lateAt = swapAt + warm + fade;  // where the newest (d) is taken: b's fade is done
  const auto x = noise(n, 11);
  std::vector<float> yl(n), yr(n), al(n), ar(n), bl(n, 0.0f), br(n, 0.0f), dl(n, 0.0f), dr(n, 0.0f);
  ConvEngine::build(a)->process(x[0].data(), x[1].data(), al.data(), ar.data(), static_cast<uint32_t>(n));
  ConvEngine::build(b)->process(x[0].data() + swapAt, x[1].data() + swapAt, bl.data() + swapAt, br.data() + swapAt, static_cast<uint32_t>(n - swapAt));
  ConvEngine::build(d)->process(x[0].data() + lateAt, x[1].data() + lateAt, dl.data() + lateAt, dr.data() + lateAt, static_cast<uint32_t>(n - lateAt));
  size_t pos = 0;
  const size_t cuts[] = {swapAt, secondAt, thirdAt, lateAt, n};
  size_t cut = 0;
  const uint32_t blocks[] = {128, 31, 500};
  for (size_t k = 0; pos < n; ++k) {
    if (pos == swapAt) slot.setConvolver(make(b), reclaimer);
    if (pos == secondAt) slot.setConvolver(make(c), reclaimer);  // never played: replaced before b's fade ends
    if (pos == thirdAt) slot.setConvolver(make(d), reclaimer);
    while (pos >= cuts[cut]) ++cut;
    const auto len = static_cast<uint32_t>(std::min<size_t>(blocks[k % 3], cuts[cut] - pos));
    slot.convolver()->run(x[0].data() + pos, x[1].data() + pos, yl.data() + pos, yr.data() + pos, len);
    pos += len;
    reclaimer.quiescent(id);
    slot.sweep(reclaimer);  // (the link's poll: a waiting engine goes in once the swap before it is done)
    if (pos > secondAt && pos < lateAt) CHECK(slot.convolverPending());
  }
  CHECK_FALSE(slot.convolverPending());
  double worstWarm = 0.0, worstFade = 0.0, worstStep = 0.0, steady = 0.0;
  // (the largest sample-to-sample step of this noise through each of the three filters on its own, warmed up)
  for (size_t i = 1; i < n; ++i) steady = std::max(steady, static_cast<double>(std::fabs(al[i] - al[i - 1])));
  for (size_t i = swapAt + warm; i < n; ++i) steady = std::max(steady, static_cast<double>(std::fabs(bl[i] - bl[i - 1])));
  for (size_t i = lateAt + warm; i < n; ++i) steady = std::max(steady, static_cast<double>(std::fabs(dl[i] - dl[i - 1])));
  for (size_t i = 0; i < lateAt + warm; ++i) {
    double want;
    if (i < swapAt + warm) {
      want = al[i];  // the old engine alone (before the swap, and while the new one warms up)
    } else if (i < lateAt) {
      const double t = (static_cast<double>(i - swapAt - warm) + 0.5) / fade;
      want = t * bl[i] + (1.0 - t) * al[i];
    } else {
      want = bl[i];  // b alone while d warms up
    }
    (i < swapAt + warm ? worstWarm : worstFade) = std::max(i < swapAt + warm ? worstWarm : worstFade, std::fabs(yl[i] - want));
  }
  for (size_t i = 1; i < n; ++i) worstStep = std::max(worstStep, static_cast<double>(std::fabs(yl[i] - yl[i - 1])));
  CHECK(worstWarm == 0.0);
  CHECK(worstFade < 1e-5);
  // d's fade from b, then d alone.
  double worstLate = 0.0;
  for (size_t i = lateAt + warm; i < n; ++i) {
    const double t = std::min(1.0, (static_cast<double>(i - lateAt - warm) + 0.5) / fade);
    const double want = i >= lateAt + warm + fade ? dl[i] : t * dl[i] + (1.0 - t) * bl[i];
    worstLate = std::max(worstLate, std::fabs(yl[i] - want));
  }
  CHECK(worstLate < 1e-5);
  // Clickless: no sample-to-sample step beyond what the same noise does through one of the filters alone.
  CHECK(worstStep <= steady * 1.001);
  CHECK_FALSE(slot.convolver()->fading());
  slot.sweep(reclaimer);
  reclaimer.quiescent(id);
  reclaimer.collect();
  reclaimer.unregisterReader(id);
}

TEST_CASE("SI.1 widen: the mono sum is the input's, g = 0 is bit-exact, −g exchanges L and R, correlation falls with |g|") {
  const KernelInfo& info = kernelInfo(Atom::Widen);
  CHECK(info.oneLane);
  CHECK(findKernel(Atom::Widen, 8, 0) == nullptr);
  CHECK(hasDecayState(Atom::Widen));
  const size_t n = 48000;
  const auto x = noise(n, 21);
  double sumPeak = 0.0;
  for (size_t i = 0; i < n; ++i) sumPeak = std::max(sumPeak, std::fabs(static_cast<double>(x[0][i]) + x[1][i]));
  for (const float g : {-2.0f, -1.0f, 0.5f, 1.0f, 2.0f}) {
    Widen w;
    const auto y = w.run(x, g);
    double worst = 0.0, moved = 0.0;
    for (size_t i = 0; i < n; ++i) {
      worst = std::max(worst, std::fabs((static_cast<double>(y[0][i]) + y[1][i]) - (static_cast<double>(x[0][i]) + x[1][i])));
      moved = std::max(moved, std::fabs(static_cast<double>(y[0][i]) - x[0][i]));
    }
    CAPTURE(g);
    CHECK(db(worst / sumPeak) <= -120.0);
    CHECK(moved > 0.1);  // (it does something)
  }
  {  // g = 0: the input, bit for bit, whatever the state held before.
    Widen w;
    (void)w.run(x, 1.0f);
    const auto y = w.run(x, 0.0f);
    CHECK(y[0] == x[0]);
    CHECK(y[1] == x[1]);
  }
  // A mono input: −g is +g with the outputs exchanged, exactly.
  const auto m = noise(n, 22, true);
  for (const float g : {0.5f, 1.0f, 2.0f}) {
    Widen wp, wn;
    const auto p = wp.run(m, g), q = wn.run(m, -g);
    CHECK(p[0] == q[1]);
    CHECK(p[1] == q[0]);
  }
  // The L / R correlation of a mono input falls monotonically with |g|: (1 − g²) / (1 + g²) for a D uncorrelated with
  // the input (1 at 0, 0 at 1: "full stereo at 100 %", −0.6 at 2).
  double last = 1.0;
  for (const float g : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f}) {
    Widen w;
    const auto y = w.run(m, g);
    const double corr = correlation(y[0], y[1], 4800);
    CAPTURE(g);
    CHECK(corr == doctest::Approx((1.0 - g * g) / (1.0 + g * g)).scale(1.0).epsilon(0.03));
    if (g > 0.0f) CHECK(corr < last - 0.05);
    last = corr;
  }
  // Any split of the frames into calls gives the same bits; a per-frame g is followed per frame.
  {
    std::vector<float> gs(n);
    for (size_t i = 0; i < n; ++i) gs[i] = 0.5f + 0.5f * std::sin(static_cast<float>(i) * 0.001f);
    Widen a, b;
    const auto ya = a.run(x, 0.0f, &gs, {128}), yb = b.run(x, 0.0f, &gs, {1, 7, 64, 1000, 333});
    CHECK(ya[0] == yb[0]);
    CHECK(ya[1] == yb[1]);
  }
}

TEST_CASE("BR22.I widen: the frames done 8 at a time are the lines run one frame at a time, bit for bit") {
  const size_t n = 30000;
  const auto x = noise(n, 5);
  std::vector<float> g(n);
  for (size_t i = 0; i < n; ++i) g[i] = 1.5f * std::sin(static_cast<float>(i) * 0.001f) + 0.01f;
  for (const double rate : {8000.0, 44100.0, 192000.0}) {  // (the shortest lines first)
    CAPTURE(rate);
    std::vector<float> line[4];
    for (uint32_t k = 0; k < 4; ++k) line[k].assign(widenDelayFrames(k, rate), 0.0f);
    std::vector<std::vector<float>> want(2, std::vector<float>(n));
    for (size_t i = 0; i < n; ++i) {
      float* slot = &line[0][i % line[0].size()];
      float v = *slot;
      const float sum = x[0][i] + x[1][i];
      *slot = 0.5f * sum;
      for (uint32_t k = 1; k < 4; ++k) {
        slot = &line[k][i % line[k].size()];
        const float old = *slot, in = kWidenAllpassGain * old, w = v + in, back = kWidenAllpassGain * w;
        *slot = w;
        v = old - back;
      }
      const float t = g[i] * v;
      want[0][i] = x[0][i] + t;
      want[1][i] = x[1][i] - t;
    }
    for (const std::vector<uint32_t>& blocks : {std::vector<uint32_t>{256}, {128, 31, 500, 1}, {7, 9, 8, 3}}) {
      Widen w(rate);
      const auto y = w.run(x, 0.0f, &g, blocks);
      CHECK(y[0] == want[0]);
      CHECK(y[1] == want[1]);
    }
  }
}

TEST_CASE("SI.1 widen: D is an all-pass delay (a smeared impulse of the input's energy, nothing before 8 ms)") {
  for (const double rate : {44100.0, 48000.0, 96000.0}) {
    Widen w(rate);
    const size_t n = static_cast<size_t>(rate);  // 1 s
    std::vector<std::vector<float>> x(2, std::vector<float>(n, 0.0f));
    x[0][0] = x[1][0] = 1.0f;  // M = an impulse
    const auto y = w.run(x, 1.0f);
    // D(M) = outL − L.
    double energy = 0.0;
    size_t first = n;
    for (size_t i = 0; i < n; ++i) {
      const double dm = static_cast<double>(y[0][i]) - x[0][i];
      energy += dm * dm;
      if (dm != 0.0 && first == n) first = i;
    }
    CAPTURE(rate);
    CHECK(energy == doctest::Approx(1.0).epsilon(1e-4));
    CHECK(first == widenDelayFrames(0, rate));
    CHECK(static_cast<double>(first) / rate == doctest::Approx(0.008).epsilon(0.01));
    // Smeared: no single tap carries more than a fifth of the energy (c³ = 0.166 is the first, the largest).
    double peak = 0.0;
    for (size_t i = 0; i < n; ++i) peak = std::max(peak, std::fabs(static_cast<double>(y[0][i]) - x[0][i]));
    CHECK(peak * peak < 0.2);
  }
}

TEST_CASE("SI.1 widen: silent input → the lines decay, the state is small, a flush makes the output exactly 0") {
  Widen w;
  const auto x = noise(4800, 31);
  (void)w.run(x, 1.5f);
  CHECK_FALSE(decayStateSmall(Atom::Widen, w.state.data(), 1e-6f));
  const std::vector<std::vector<float>> zero(2, std::vector<float>(512, 0.0f));
  uint32_t blocks = 0;
  bool sounded = false;
  while (!decayStateSmall(Atom::Widen, w.state.data(), 1e-6f)) {
    const auto y = w.run(zero, 1.5f, nullptr, {512});
    sounded = sounded || std::any_of(y[0].begin(), y[0].end(), [](float v) { return v != 0.0f; });
    REQUIRE(++blocks < 1000);
  }
  CHECK(sounded);
  MESSAGE("small (1e-6) after " << blocks * 512 << " silent frames");
  CHECK(blocks * 512 < 48000);  // well under a second
  CHECK(decayStateFlush(Atom::Widen, w.state.data()));
  CHECK_FALSE(decayStateFlush(Atom::Widen, w.state.data()));
  const auto y = w.run(zero, 1.5f, nullptr, {512});
  CHECK(std::all_of(y[0].begin(), y[0].end(), [](float v) { return v == 0.0f; }));
  CHECK(std::all_of(y[1].begin(), y[1].end(), [](float v) { return v == 0.0f; }));
  // A fresh state, and one whose g was 0 for a call, are small at once.
  Widen fresh;
  CHECK(decayStateSmall(Atom::Widen, fresh.state.data(), 0.0f));
  (void)fresh.run(x, 1.0f);
  CHECK_FALSE(decayStateSmall(Atom::Widen, fresh.state.data(), 0.0f));
  (void)fresh.run(zero, 0.0f);
  CHECK(decayStateSmall(Atom::Widen, fresh.state.data(), 0.0f));
}

TEST_CASE("SI.1: the widen kernel, an imager engine and its warm-up / fade swap allocate nothing (RtScope); BR.AA: a family engine at a moving position") {
  REQUIRE(pq::alloc_trap::installed());
  Widen w;
  std::vector<float> xl(2048, 0.1f), xr(2048, -0.2f), g(2048, 0.7f), yl(2048), yr(2048);
  const uint32_t sizes[] = {1, 64, 333, 2048, 17, 2047};
  CHECK(pq::alloc_trap::countRtViolations([&] {
          for (uint32_t r = 0; r < 60; ++r) {
            if (r == 30) std::fill(g.begin(), g.end(), 0.0f);
            const float* ins[3] = {xl.data(), xr.data(), g.data()};
            float* outs[2] = {yl.data(), yr.data()};
            w.fn(KernelArgs{ins, outs, w.state.data(), nullptr, sizes[r % 6], 3, 2, 0});
            (void)decayStateSmall(Atom::Widen, w.state.data(), 1e-6f);
          }
          (void)decayStateFlush(Atom::Widen, w.state.data());
        }) == 0);
  pq::EpochReclaimer reclaimer(1);
  SampleSlot slot;
  auto make = [&](double scale, ImagerMode mode) {
    auto e = ConvEngine::build(designAt(scale, mode, 48000.0).ir);
    e->setSwap(kImagerWarmFrames, kImagerFadeFrames, true);
    return e;
  };
  slot.setConvolver(make(1.0, ImagerMode::Linear), reclaimer);
  const KernelFn fn = findKernel(Atom::Convolve, 1, 0b100);  // (pos a Spl value)
  ConvolveState st{};
  const float pos[8] = {};
  const float* ins[3] = {xl.data(), xr.data(), pos};
  float* outs[2] = {yl.data(), yr.data()};
  KernelArgs args{ins, outs, &st, &slot, 0, 3, 2, 0};
  auto play = [&] {
    return pq::alloc_trap::countRtViolations([&] {
      for (uint32_t r = 0; r < 30; ++r) {
        args.frames = sizes[r % 6];
        fn(args);
      }
    });
  };
  CHECK(play() == 0);
  slot.setConvolver(make(-1.0, ImagerMode::Minimum), reclaimer);  // (off the audio thread)
  slot.setConvolver(make(0.0, ImagerMode::Minimum), reclaimer);   // the identity, queued over it
  CHECK(play() == 0);  // the warm-up and the fade
  CHECK(slot.convolverPending());
  slot.sweep(reclaimer);  // (off the audio thread) the identity goes in
  CHECK_FALSE(slot.convolverPending());
  CHECK(play() == 0);
  CHECK_FALSE(slot.convolver()->fading());
  CHECK(slot.convolver()->irFrames() == 1);
  // BR.AA: a family engine with its position a block (a modulated Scale), moving every frame.
  slot.setConvolver(ConvEngine::build(designImagerFamily(testCurve(), ImagerMode::Minimum, 48000.0).family), reclaimer);
  slot.sweep(reclaimer);
  const KernelFn fnBlk = findKernel(Atom::Convolve, 1, 0);
  REQUIRE(fnBlk != nullptr);
  std::vector<float> moving(2048);
  for (size_t i = 0; i < moving.size(); ++i) moving[i] = static_cast<float>(16.0 * (0.5 + 0.5 * std::sin(0.01 * static_cast<double>(i))));
  const float* insBlk[3] = {xl.data(), xr.data(), moving.data()};
  KernelArgs blk{insBlk, outs, &st, &slot, 0, 3, 2, 0};
  CHECK(pq::alloc_trap::countRtViolations([&] {
          for (uint32_t r = 0; r < 30; ++r) {
            blk.frames = sizes[r % 6];
            fnBlk(blk);
          }
        }) == 0);
  reclaimer.collect();
}

// AU.1: one NaN / inf input sample reached the all-pass rings and recirculated for good; the rings are emptied once
// it shows at the outputs.
TEST_CASE("SI.1 widen: a NaN or inf input does not latch the all-pass rings (AU.1)") {
  constexpr size_t n = 48000;
  for (const float bad : {std::nanf(""), INFINITY}) {
    Widen w;
    auto x = noise(n, 3);
    x[0][1000] = bad;
    const auto y = w.run(x, 0.7f, nullptr, {256});
    bool finite = true;
    for (size_t i = 24000; i < n; ++i) finite = finite && std::isfinite(y[0][i]) && std::isfinite(y[1][i]);
    CHECK(finite);
  }
}
