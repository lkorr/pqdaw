// WT.7: the Wavetable's factory tables (pq/meta/wavetable_factory.h) — every table generated, valid, deterministic,
// normalised, named; Basic Shapes' keyframes are exactly sine / triangle / square / saw (spectra spot-checked); the
// additive tables have the spectra their names promise; the data's `name` round-trips and is checked.

#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <complex>
#include <numbers>
#include <set>
#include <string>
#include <vector>

#include "pq/dsp/frame_table_build.h"
#include "pq/meta/data.h"
#include "pq/meta/wavetable.h"
#include "pq/meta/wavetable_factory.h"

using namespace pq;

namespace {

// |c_h| of a 2048-sample cycle, the amplitude of harmonic h (a sine of amplitude a has |c_h| = a).
double harmonic(const std::vector<float>& x, uint32_t h) {
  std::complex<double> s{};
  const double n = static_cast<double>(x.size());
  for (size_t i = 0; i < x.size(); ++i) s += static_cast<double>(x[i]) * std::polar(1.0, -2.0 * std::numbers::pi * h * i / n);
  return 2.0 * std::abs(s) / n;
}

std::vector<float> basic(dsp::BasicCycle c) {
  const AlignedBuffer<float> b = dsp::basicCycle(c);
  return {b.span().begin(), b.span().end()};
}

const meta::WavetableData& table(std::string_view name) {
  static std::vector<meta::WavetableData> all = [] {
    std::vector<meta::WavetableData> v;
    for (size_t i = 0; i < meta::wavetableFactory().size(); ++i) v.push_back(meta::wavetableFactoryData(i));
    return v;
  }();
  const size_t i = meta::wavetableFactoryIndex(name);
  REQUIRE(i < all.size());
  return all[i];
}

}  // namespace

TEST_CASE("wavetable factory (WT.7): every table valid, named, normalised and deterministic; 20-40 of them by category") {
  const auto f = meta::wavetableFactory();
  CHECK(f.size() >= 20u);
  CHECK(f.size() <= 40u);
  std::set<std::string_view> names;
  const auto cats = meta::wavetableFactoryCategories();
  size_t lastCat = 0;
  double worstMs = 0.0;
  for (size_t i = 0; i < f.size(); ++i) {
    CAPTURE(f[i].name);
    CHECK(names.insert(f[i].name).second);
    CHECK(meta::wavetableFactoryIndex(f[i].name) == i);
    // Grouped by category, the categories in their order.
    size_t c = 0;
    while (c < cats.size() && cats[c] != f[i].category) ++c;
    REQUIRE(c < cats.size());
    CHECK(c >= lastCat);
    lastCat = c;
    const auto t0 = std::chrono::steady_clock::now();
    const meta::WavetableData d = meta::wavetableFactoryData(i);
    worstMs = std::max(worstMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    CHECK(d.name == f[i].name);
    REQUIRE(!d.keyframes.empty());
    CHECK(d.keyframes.size() <= 16u);
    CHECK(d.keyframes.front().position == 0.0f);
    CHECK(d.keyframes.back().position == (d.keyframes.size() > 1 ? 1.0f : 0.0f));
    const meta::DataPtr v = meta::wavetableData(d);
    CHECK(meta::wavetableDataProblem(*v).empty());
    for (const meta::WavetableKeyframe& k : d.keyframes) {
      float peak = 0.0f;
      for (const float x : k.cycle) peak = std::max(peak, std::fabs(x));
      CHECK(peak <= 1.0f + 1e-6f);
      CHECK(peak >= 0.999f);  // each keyframe normalised to a peak of 1
    }
    // Deterministic: generated again, the same bits.
    CHECK(meta::dataHash(*meta::wavetableData(meta::wavetableFactoryData(i))) == meta::dataHash(*v));
  }
  CHECK(lastCat == cats.size() - 1);
  MESSAGE("slowest factory table: " << worstMs << " ms");
}

TEST_CASE("wavetable factory (WT.7): Basic Shapes is sine -> triangle -> square -> saw at its keyframes, exactly") {
  const meta::WavetableData& d = table("Basic Shapes");
  REQUIRE(d.keyframes.size() == 4u);
  CHECK(d.keyframes[1].position == doctest::Approx(1.0 / 3.0));
  CHECK(d.keyframes[2].position == doctest::Approx(2.0 / 3.0));
  CHECK(d.keyframes[0].cycle == basic(dsp::BasicCycle::Sine));
  CHECK(d.keyframes[1].cycle == basic(dsp::BasicCycle::Triangle));
  CHECK(d.keyframes[2].cycle == basic(dsp::BasicCycle::Square));
  CHECK(d.keyframes[3].cycle == basic(dsp::BasicCycle::Saw));
  // Spectra: the sine one harmonic; the triangle odd harmonics at 8/(π²h²); the square odd at 4/(πh); the saw all at
  // 2/(πh) (naive cycles: the first few harmonics within a few 1e-3).
  constexpr double pi = std::numbers::pi;
  CHECK(harmonic(d.keyframes[0].cycle, 1) == doctest::Approx(1.0).epsilon(1e-6));
  CHECK(harmonic(d.keyframes[0].cycle, 3) < 1e-6);
  for (uint32_t h = 1; h <= 7; ++h) {
    CAPTURE(h);
    const bool odd = h % 2 == 1;
    CHECK(harmonic(d.keyframes[1].cycle, h) == doctest::Approx(odd ? 8.0 / (pi * pi * h * h) : 0.0).epsilon(0.01).scale(1.0));
    CHECK(harmonic(d.keyframes[2].cycle, h) == doctest::Approx(odd ? 4.0 / (pi * h) : 0.0).epsilon(0.01).scale(1.0));
    CHECK(harmonic(d.keyframes[3].cycle, h) == doctest::Approx(2.0 / (pi * h)).epsilon(0.01).scale(1.0));
  }
}

TEST_CASE("wavetable factory (WT.7): the harmonic tables have the spectra their names say") {
  auto peakNorm = [](const std::vector<float>& c, uint32_t h, uint32_t ref) { return harmonic(c, h) / harmonic(c, ref); };
  // Odd Build, its last keyframe: odd harmonics at 1/h, no even ones.
  const auto& odd = table("Odd Build").keyframes.back().cycle;
  for (uint32_t h = 2; h <= 12; h += 2) CHECK(harmonic(odd, h) < 1e-5);
  CHECK(peakNorm(odd, 3, 1) == doctest::Approx(1.0 / 3.0).epsilon(1e-4));
  CHECK(peakNorm(odd, 9, 1) == doctest::Approx(1.0 / 9.0).epsilon(1e-4));
  // Even Build: the fundamental and even harmonics only.
  const auto& even = table("Even Build").keyframes.back().cycle;
  for (uint32_t h = 3; h <= 13; h += 2) CHECK(harmonic(even, h) < 1e-5);
  CHECK(peakNorm(even, 4, 1) == doctest::Approx(0.25).epsilon(1e-4));
  // Saw Build's first keyframe a sine; its last a saw's 1/h.
  CHECK(harmonic(table("Saw Build").keyframes.front().cycle, 2) < 1e-6);
  CHECK(peakNorm(table("Saw Build").keyframes.back().cycle, 5, 1) == doctest::Approx(0.2).epsilon(1e-4));
  // Soft Build: 1/h².
  CHECK(peakNorm(table("Soft Build").keyframes.back().cycle, 3, 1) == doctest::Approx(1.0 / 9.0).epsilon(1e-4));
  // Single Harmonic: keyframe k is harmonic k + 1 alone.
  const meta::WavetableData& single = table("Single Harmonic");
  REQUIRE(single.keyframes.size() == 16u);
  for (uint32_t k = 0; k < 16; ++k) {
    CAPTURE(k);
    CHECK(harmonic(single.keyframes[k].cycle, k + 1) == doctest::Approx(1.0).epsilon(1e-5));
    CHECK(harmonic(single.keyframes[k].cycle, k == 0 ? 2 : k) < 1e-5);
  }
  // Octaves' last keyframe: powers of two only.
  const auto& oct = table("Octaves").keyframes.back().cycle;
  CHECK(harmonic(oct, 3) < 1e-5);
  CHECK(harmonic(oct, 6) < 1e-5);
  CHECK(harmonic(oct, 8) > 0.05);
  // Major Stack's last keyframe: saws at 4, 5, 6, 8 — nothing below harmonic 4, harmonic 5 present.
  const auto& major = table("Major Stack").keyframes.back().cycle;
  for (uint32_t h = 1; h <= 3; ++h) CHECK(harmonic(major, h) < 1e-5);
  CHECK(harmonic(major, 5) > 0.05);
}

TEST_CASE("wavetable data (WT.7): the name round-trips, is optional and must be a string") {
  meta::WavetableData d = table("Vowels");
  const meta::DataPtr v = meta::wavetableData(d);
  auto back = meta::parseWavetableData(*v);
  REQUIRE(back.ok());
  CHECK(back->name == "Vowels");
  d.name.clear();
  const meta::DataPtr none = meta::wavetableData(d);
  CHECK(none->field("name") == nullptr);
  CHECK(meta::parseWavetableData(*none)->name.empty());
  std::vector<std::pair<std::string, meta::DataValue>> fields = v->fields;
  for (auto& [k, x] : fields)
    if (k == "name") x = meta::DataValue::num(3);
  CHECK(meta::wavetableDataProblem(meta::DataValue::record(std::move(fields))) == "'name' is a string");
}
