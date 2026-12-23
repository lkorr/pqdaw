// TD.1 (docs/plans/TD.md "TD.1"; pq/dsp/transient.h, pq/dsp/atoms.h "Stereo"): the `transient` atom —
//   model      against tools/fixtures/st4b_detector_model.py (float64) on its fixtures (tests/dsp/fixtures/transient,
//              tools/fixtures/gen_transient_fixtures.py): clicks, 0.1 … 50 ms attack bursts, hit pairs 5 / 20 / 50 /
//              100 ms apart, level steps, a sustained tone, a drum loop — s within 1e-3 (0 where the model's slow
//              envelope is exactly 0), on either channel, in blocks of every size
//   prefilter  the fixed 48 kHz shape: +23.6 ± 0.2 dB at 1 kHz at 44.1, 48 and 96 kHz (ST4b's own drifts to +29.9 dB)
//   bang       one per drum-loop hit (within 2 ms) and per click, a tone fading in one at its start and none while it
//              sustains, never closer than Retrigger, a pair closer than Retrigger one bang; the Threshold sweep behind
//              the default (MESSAGE)
//   silence    the state decays and flushes; flushed, a silent input gives out 0 and no bang; RtScope
#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/alloc_trap.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/kernel.h"
#include "pq/dsp/transient.h"

using namespace pq::dsp;

namespace {

namespace fs = std::filesystem;

struct Fixture {
  std::string name;
  std::vector<float> x;
  std::vector<uint16_t> code;  // round(s · 65534); 65535: the model's mix is 0
};

Fixture loadFixture(const char* name) {
  Fixture f;
  f.name = name;
  std::ifstream in(fs::path(PQ_TEST_DATA_DIR) / "dsp" / "fixtures" / "transient" / (std::string(name) + ".bin"), std::ios::binary);
  REQUIRE(in.good());
  char magic[4];
  uint32_t rate = 0, n = 0;
  in.read(magic, 4);
  in.read(reinterpret_cast<char*>(&rate), 4);
  in.read(reinterpret_cast<char*>(&n), 4);
  REQUIRE(std::memcmp(magic, "PQTD", 4) == 0);
  REQUIRE(rate == 48000u);
  std::vector<int16_t> q(n);
  f.code.resize(n);
  in.read(reinterpret_cast<char*>(q.data()), static_cast<std::streamsize>(n * sizeof(int16_t)));
  in.read(reinterpret_cast<char*>(f.code.data()), static_cast<std::streamsize>(n * sizeof(uint16_t)));
  REQUIRE(in.good());
  f.x.resize(n);
  for (uint32_t i = 0; i < n; ++i) f.x[i] = static_cast<float>(q[i]) / 32768.0f;
  return f;
}

// The atom on its own state block.
struct Detector {
  pq::AlignedBuffer<float> state;
  KernelFn fn = nullptr;
  float threshold = static_cast<float>(kTransientThreshold);
  float retrigger;  // frames
  float focus = static_cast<float>(kTransientFocusHz);
  explicit Detector(double rate = 48000.0) : retrigger(static_cast<float>(kTransientRetrigger * rate)) {
    StateInit init;
    init.sampleRate = rate;
    state = pq::AlignedBuffer<float>(stateBytes(Atom::Transient, init) / sizeof(float));
    initState(Atom::Transient, state.data(), init);
    fn = findKernel(Atom::Transient, 1, kernelInfo(Atom::Transient).splRequired);
    REQUIRE(fn != nullptr);
  }
  struct Out {
    std::vector<float> amount;
    std::vector<uint8_t> bang;
  };
  Out run(const std::vector<float>& l, const std::vector<float>& r, std::vector<uint32_t> blocks = {128, 31, 500, 1, 64}) {
    const size_t n = l.size();
    Out o;
    o.amount.assign(n, -1.0f);
    std::vector<float> b(n, 0.0f);
    size_t pos = 0;
    for (size_t k = 0; pos < n; ++k) {
      const auto len = static_cast<uint32_t>(std::min<size_t>(blocks[k % blocks.size()], n - pos));
      const float* ins[5] = {l.data() + pos, r.data() + pos, &threshold, &retrigger, &focus};
      float* outs[2] = {o.amount.data() + pos, b.data() + pos};
      fn(KernelArgs{ins, outs, state.data(), nullptr, len, 5, 2, kernelInfo(Atom::Transient).splRequired});
      pos += len;
    }
    o.bang.resize(n);
    for (size_t i = 0; i < n; ++i) o.bang[i] = maskIsTrue(b[i]) ? 1 : 0;
    return o;
  }
};

std::vector<size_t> bangsOf(const Detector::Out& o) {
  std::vector<size_t> at;
  for (size_t i = 0; i < o.bang.size(); ++i)
    if (o.bang[i] != 0) at.push_back(i);
  return at;
}

constexpr const char* kFixtures[] = {"clicks", "bursts", "pairs", "steps", "tone", "drums"};

// The onsets the manifest lists, as the generator places them (tools/fixtures/gen_transient_fixtures.py).
std::vector<size_t> drumOnsets() {
  std::vector<size_t> v;
  for (int k = 0; k < 8; ++k) v.push_back(static_cast<size_t>((0.05 + 0.25 * k) * 48000.0));
  return v;
}

// The prefilter's response at f (its impulse response's DFT; the recursion as the kernel runs it).
double prefilterDb(const TransientPrefilter& c, double rate, double f) {
  double s1 = 0.0, s2 = 0.0;
  std::complex<double> h{0.0, 0.0};
  const double w = 2.0 * std::numbers::pi * f / rate;
  for (int n = 0; n < static_cast<int>(0.05 * rate); ++n) {  // 50 ms: the response has long decayed (Q ≈ 0.9 at 1 kHz: e^-170)
    const double x = n == 0 ? 1.0 : 0.0;
    const double v3 = x - s2, v1 = c.a1 * s1 + c.a2 * v3, v2 = s2 + c.a2 * s1 + c.a3 * v3;
    s1 = 2.0 * v1 - s1;
    s2 = 2.0 * v2 - s2;
    const double hp = x - v2 - c.k * v1;
    h += hp * std::polar(1.0, -w * n);
  }
  return 20.0 * std::log10(std::abs(h));
}

}  // namespace

TEST_CASE("TD.1 transient: the atom follows the ST4b model on its fixtures (s within 1e-3; 0 where the model's mix is 0)") {
  double worst = 0.0;
  for (const char* name : kFixtures) {
    const Fixture f = loadFixture(name);
    CAPTURE(f.name);
    const std::vector<float> zero(f.x.size(), 0.0f);
    for (int side = 0; side < 3; ++side) {  // the signal in L, in R, in both
      CAPTURE(side);
      Detector d;
      const Detector::Out o = d.run(side == 1 ? zero : f.x, side == 0 ? zero : f.x);
      double err = 0.0;
      size_t at = 0, cold = 0;
      for (size_t i = 0; i < f.x.size(); ++i) {
        if (f.code[i] == 65535) {
          ++cold;
          if (o.amount[i] != 0.0f) {
            FAIL_CHECK("sample " << i << ": " << o.amount[i] << " where the model's mix is 0");
            break;
          }
          continue;
        }
        const double e = std::fabs(static_cast<double>(o.amount[i]) - f.code[i] / 65534.0);
        if (e > err) err = e, at = i;
      }
      CAPTURE(at);
      CAPTURE(cold);
      CHECK(err <= 1e-3);
      worst = std::max(worst, err);
    }
  }
  // (The fixtures store s to 1 / 65534: an exact kernel shows ≤ 7.7e-6 here.)
  MESSAGE("largest |s - model| over the fixtures: " << worst);
}

TEST_CASE("TD.1 transient: the prefilter keeps its 48 kHz shape — +23.6 dB at 1 kHz at 44.1, 48 and 96 kHz") {
  for (double rate : {44100.0, 48000.0, 96000.0}) {
    CAPTURE(rate);
    const TransientPrefilter c = transientPrefilter(rate, 1000.0);
    double peak = -1e9, peakF = 0.0;
    for (double f = 500.0; f <= 2000.0; f += 5.0) {
      const double db = prefilterDb(c, rate, f);
      if (db > peak) peak = db, peakF = f;
    }
    CHECK(std::fabs(peak - 23.6) <= 0.2);
    CHECK(std::fabs(peakF - 1000.0) <= 30.0);
    CHECK(std::fabs(prefilterDb(c, rate, 20.0) - (-9.5)) <= 0.3);
  }
  // At 48 kHz the coefficients are the model's expression bit for bit (a1 = 1 / (1 + k·g·g)).
  const double g = std::tan(std::numbers::pi * 1000.0 / 48000.0);
  const TransientPrefilter c = transientPrefilter(48000.0, 1000.0);
  CHECK(c.a1 == 1.0 / (1.0 + kTransientK * g * g));
  CHECK(c.a2 == g * c.a1);
  CHECK(c.a3 == g * g * c.a1);
}

TEST_CASE("TD.1 transient: one bang per drum hit, none on a sustained tone, never closer than Retrigger") {
  {
    const Fixture f = loadFixture("drums");
    Detector d;
    const std::vector<size_t> bangs = bangsOf(d.run(f.x, f.x));
    const std::vector<size_t> onsets = drumOnsets();
    REQUIRE(bangs.size() == onsets.size());
    size_t late = 0;
    for (size_t i = 0; i < bangs.size(); ++i) {
      CHECK(bangs[i] >= onsets[i]);
      CHECK(bangs[i] <= onsets[i] + 96);  // within 2 ms of the hit: the default Lookahead covers the detection delay
      late = std::max(late, bangs[i] - onsets[i]);
    }
    MESSAGE("drum loop: the latest bang " << late << " samples after its hit");
  }
  {
    // A tone fading in from silence (150 ms) bangs once, at its start; never while it sustains.
    const Fixture f = loadFixture("tone");
    Detector d;
    const std::vector<size_t> bangs = bangsOf(d.run(f.x, f.x));
    CHECK(bangs.size() == 1);
    for (const size_t b : bangs) CHECK(b < 7200u);
  }
  {
    const Fixture f = loadFixture("clicks");  // four clicks 220 ms apart: each one bang, on its sample
    Detector d;
    const std::vector<size_t> bangs = bangsOf(d.run(f.x, f.x));
    REQUIRE(bangs.size() == 4);
    for (size_t i = 0; i < 4; ++i) CHECK(bangs[i] <= static_cast<size_t>((0.03 + 0.22 * static_cast<double>(i)) * 48000.0) + 2);
  }
  {
    // Hit pairs 5 / 20 / 50 / 100 ms apart (generator: pairs at 0.01 + 0.25·i s): within Retrigger (30 ms) one bang, beyond it two.
    const Fixture f = loadFixture("pairs");
    Detector d;
    const std::vector<size_t> bangs = bangsOf(d.run(f.x, f.x));
    std::vector<size_t> per(4, 0);
    for (const size_t b : bangs) ++per[std::min<size_t>(b / 12000, 3)];
    CHECK(per[0] == 1);
    CHECK(per[1] == 1);
    CHECK(per[2] == 2);
    CHECK(per[3] == 2);
    for (size_t i = 1; i < bangs.size(); ++i) CHECK(bangs[i] - bangs[i - 1] > static_cast<size_t>(kTransientRetrigger * 48000.0));
  }
  {
    // Retrigger 400 ms on the drum loop (hits 250 ms apart): every other hit.
    const Fixture f = loadFixture("drums");
    Detector d;
    d.retrigger = 0.4f * 48000.0f;
    const std::vector<size_t> bangs = bangsOf(d.run(f.x, f.x));
    CHECK(bangs.size() == 4);
    for (size_t i = 1; i < bangs.size(); ++i) CHECK(bangs[i] - bangs[i - 1] > 19200u);
  }
}

TEST_CASE("TD.1 transient: the Threshold sweep behind the default (bangs per fixture)") {
  // What chose kTransientThreshold (pq/dsp/transient.h): the drum loop's 8 hits are found from 0.30 to 0.65.
  std::string table;
  for (float th = 0.3f; th < 0.951f; th += 0.05f) {
    table += "\n  " + std::to_string(th).substr(0, 4) + ":";
    for (const char* name : kFixtures) {
      const Fixture f = loadFixture(name);
      Detector d;
      d.threshold = th;
      table += " " + std::string(name) + " " + std::to_string(bangsOf(d.run(f.x, f.x)).size());
    }
  }
  MESSAGE("bangs by threshold:" << table);
  for (float th : {0.3f, 0.4f, 0.5f, 0.6f, 0.65f}) {
    Detector d;
    d.threshold = th;
    CHECK(bangsOf(d.run(loadFixture("drums").x, loadFixture("drums").x)).size() == 8);
  }
}

TEST_CASE("TD.1 transient: silence decays and flushes to an exact 0 and no bang; Focus moves the prefilter per call") {
  const Fixture f = loadFixture("drums");
  Detector d;
  d.threshold = 0.0f;  // (a zero threshold still never fires on a flushed, silent detector)
  (void)d.run(f.x, f.x);
  CHECK_FALSE(decayStateSmall(Atom::Transient, d.state.data(), 1e-9f));
  const std::vector<float> silence(48000, 0.0f);
  bool small = false;
  for (int k = 0; k < 20 && !small; ++k) {
    (void)d.run(silence, silence);
    small = decayStateSmall(Atom::Transient, d.state.data(), 9.313225746154785e-10f);
  }
  REQUIRE(small);
  CHECK(decayStateFlush(Atom::Transient, d.state.data()));
  CHECK(decayStateSmall(Atom::Transient, d.state.data(), 0.0f));
  const Detector::Out o = d.run(silence, silence);
  for (size_t i = 0; i < o.amount.size(); ++i) {
    REQUIRE(o.amount[i] == 0.0f);
    REQUIRE(o.bang[i] == 0);
  }
  // Focus: a 4 kHz centre answers a 4 kHz burst more than the 1 kHz one does (both from rest).
  std::vector<float> burst(4800, 0.0f);
  for (size_t i = 0; i < 480; ++i) burst[i] = 0.05f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 4000.0 * i / 48000.0));
  Detector lo, hi;
  hi.focus = 4000.0f;
  const auto a = lo.run(burst, burst), b = hi.run(burst, burst);
  CHECK(*std::max_element(b.amount.begin(), b.amount.end()) >= *std::max_element(a.amount.begin(), a.amount.end()));
  const auto& st = *reinterpret_cast<const TransientState*>(hi.state.data());
  CHECK(st.focus == 4000.0);
}

TEST_CASE("TD.1 transient: the kernel allocates nothing (RtScope)") {
  REQUIRE(pq::alloc_trap::installed());
  Detector d;
  std::vector<float> l(2048), r(2048), amount(2048), bang(2048);
  for (size_t i = 0; i < l.size(); ++i) l[i] = (i % 400 == 0) ? 0.8f : 0.01f * static_cast<float>(i % 7), r[i] = -l[i];
  const uint32_t sizes[] = {1, 64, 333, 2048, 17, 2047};
  const uint32_t spl = kernelInfo(Atom::Transient).splRequired;
  CHECK(pq::alloc_trap::countRtViolations([&] {
          for (uint32_t k = 0; k < 60; ++k) {
            d.focus = k < 30 ? 1000.0f : 2500.0f;
            const float* ins[5] = {l.data(), r.data(), &d.threshold, &d.retrigger, &d.focus};
            float* outs[2] = {amount.data(), bang.data()};
            d.fn(KernelArgs{ins, outs, d.state.data(), nullptr, sizes[k % 6], 5, 2, spl});
            (void)decayStateSmall(Atom::Transient, d.state.data(), 1e-6f);
          }
          (void)decayStateFlush(Atom::Transient, d.state.data());
        }) == 0);
}

// AU.1: one NaN / inf input sample used to latch the detector's state (its amount NaN and no bang ever again).
TEST_CASE("TD.1 transient: a NaN or inf input does not latch the detector; it bangs again (AU.1)") {
  constexpr size_t n = 48000;
  for (const float bad : {std::nanf(""), INFINITY}) {
    Detector d;
    std::vector<float> l(n, 0.0f);
    for (const size_t hit : {size_t{2000}, size_t{30000}})
      for (size_t i = 0; i < 2000; ++i)
        l[hit + i] = 0.8f * std::exp(-static_cast<float>(i) / 300.0f) * std::sin(0.3f * static_cast<float>(i));
    l[10000] = bad;
    const auto o = d.run(l, l, {256});
    bool finite = true;
    for (size_t i = 10240; i < n; ++i) finite = finite && std::isfinite(o.amount[i]);
    CHECK(finite);
    size_t late = 0;
    for (size_t i = 30000; i < 31000; ++i) late += o.bang[i];
    CHECK(late >= 1);
  }
}
