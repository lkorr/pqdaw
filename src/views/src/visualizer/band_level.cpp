#include "band_level.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <utility>
#include <vector>

#include "pq/document/modules_eq.h"

namespace pq::views::visualizer {

namespace {

constexpr double kColumn = static_cast<double>(dsp::PrintStore::kColumnTicks);
constexpr double kNothing = -100.0;  // dB: under what a print holds of a band
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN(), kSilent = -std::numeric_limits<double>::infinity();

// What the detector's filter leaves of each row's power, and the rows [r0, r1) where that is anything: none, [0, 0), for a band far below
// the picture (a Frequency knob at its left end is at 0 Hz) and for a frequency or Q that is no number.
struct Hearing {
  std::array<float, kRows> weight{};
  uint32_t r0 = 0, r1 = 0;
  double hz = kNaN, q = kNaN;  // (it is like none)
  void set(dsp::BandHears hears, double newHz, double newQ, double rate) noexcept {
    if (std::fabs(newHz - hz) <= 0.01 * hz && std::fabs(newQ - q) <= 0.01 * q) return;
    r0 = r1 = 0, hz = q = kNaN;
    if (!std::isfinite(newHz) || !std::isfinite(newQ)) return;
    hz = newHz, q = newQ;
    for (uint32_t r = 0; r < kRows; ++r) {
      const auto w = static_cast<float>(dsp::bandHearsPower(hears, static_cast<double>(dsp::sourceRowHz(static_cast<float>(r) + 0.5f)), hz, q, rate));
      weight[r] = w;
      if (w > 1e-4f) r0 = r1 == 0 ? r : r0, r1 = r + 1;
    }
    r0 = r0 / 8 * 8, r1 = (r1 + 7) / 8 * 8;  // (powersOf)
  }
};
static_assert(kRows % 8 == 0);

// What a column holds behind the filter, row by row: both channels' power, and R - L.
struct Heard {
  alignas(32) std::array<float, kRows + 16> power, side;  // (row r at r + 8: a row has neighbours)
  void clear(const Hearing& h) noexcept {
    std::fill(power.begin() + h.r0, power.begin() + h.r1 + 16, 0.0f), std::fill(side.begin() + h.r0, side.begin() + h.r1 + 16, 0.0f);
  }
  // One source more (`w`: a gain for each row more; `sides`: one for each side).
  void add(const Hearing& h, const float* powers, const uint8_t* level, const int8_t* pan, const float* w, const doc::SideGains& sides) noexcept {
    const float per = dsp::PrintStore::panOf(1);  // (side: in steps of it)
    const __m256 flat = _mm256_set1_ps(sides.flat()), toPower = _mm256_set1_ps(sides.flat() * sides.lean() * per), toSide = _mm256_set1_ps(sides.flat() * sides.lean() / per);
    for (uint32_t r = h.r0; r < h.r1; r += 8) {
      const __m256i at = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(level + r)));
      __m256 p = _mm256_mul_ps(_mm256_i32gather_ps(powers, at, 4), _mm256_loadu_ps(h.weight.data() + r));
      if (w != nullptr) p = _mm256_mul_ps(p, _mm256_loadu_ps(w + r));
      const __m256 s = _mm256_mul_ps(p, _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(pan + r)))));
      _mm256_store_ps(power.data() + r + 8, _mm256_fmadd_ps(toPower, s, _mm256_fmadd_ps(flat, p, _mm256_load_ps(power.data() + r + 8))));
      _mm256_store_ps(side.data() + r + 8, _mm256_fmadd_ps(toSide, p, _mm256_fmadd_ps(flat, s, _mm256_load_ps(side.data() + r + 8))));
    }
  }
  // dB: the louder channel, as the detector reads it. kSilent: there is nothing.
  double level(const Hearing& h) const noexcept {
    __m256 sum = _mm256_setzero_ps(), more = _mm256_setzero_ps(), lines = _mm256_setzero_ps();
    for (uint32_t r = h.r0 + 8; r < h.r1 + 8; r += 8) {
      const __m256 p = _mm256_load_ps(power.data() + r);
      sum = _mm256_add_ps(sum, p);
      more = _mm256_add_ps(more, _mm256_load_ps(side.data() + r));
      lines = _mm256_fmadd_ps(p, _mm256_add_ps(p, _mm256_add_ps(_mm256_loadu_ps(power.data() + r - 1), _mm256_loadu_ps(power.data() + r + 1))), lines);
    }
    const auto over = [](__m256 v) {
      alignas(32) std::array<float, 8> a;
      _mm256_store_ps(a.data(), v);
      return std::accumulate(a.begin(), a.end(), 0.0);
    };
    const double all = over(sum), one = over(lines);
    if (!(all > 0.0)) return kSilent;
    const double louder = 0.5 * (all + std::fabs(over(more)) * static_cast<double>(dsp::PrintStore::panOf(1)));
    return 10.0 * std::log10(2.0 * std::max(louder, 1e-13)) + (one > 0.0 ? kCrest * (1.0 - std::min(one / (all * all), 1.0)) : 0.0);
  }
};

}  // namespace

std::optional<Loudness> loudUnder(dsp::PrintStore& prints, std::span<const LevelSource> sources, const LevelBand& band, double from, double to, double sampleRate,
                                  const RowGainPtr& own, double db) {
  const dsp::PrintStore::View view = prints.view(false);
  // Only what is printed: the song behind it is as long as the timeline.
  int64_t c0 = std::max<int64_t>(0, static_cast<int64_t>(from / kColumn)), c1 = 0;
  for (const LevelSource& s : sources)
    view.blocks(s.number, c0, static_cast<int64_t>(std::min(to / kColumn, 1e9)) + 1, 3, [&](const dsp::PrintStore::Block& b) {
      if (b.cells) c1 = std::max(c1, b.column + int64_t{b.columns} * dsp::PrintStore::span(b.level));
    });
  c1 = std::min(c1, static_cast<int64_t>(std::min(std::ceil(to / kColumn), 1e9)));
  if (c1 <= c0) return std::nullopt;

  const float* powers = prints.levelPowers();
  Hearing h;
  Heard heard;
  GainRatio ratio;
  alignas(32) std::array<float, kRows> by, less;
  std::vector<double> levels;
  const int64_t n = std::min<int64_t>(c1 - c0, kMoments);
  levels.reserve(static_cast<size_t>(n));
  for (int64_t i = 0; i < n; ++i) {
    // (each somewhere else in its part of the stretch: a song's columns lie on its beat, and even steps could only ever meet the off-beat)
    double whole = 0.0;
    const double at = (static_cast<double>(i) + (n < c1 - c0 ? std::modf(static_cast<double>(i) * 0.6180339887, &whole) : 0.0)) / static_cast<double>(n);
    const int64_t c = std::min(c0 + static_cast<int64_t>(at * static_cast<double>(c1 - c0)), c1 - 1);
    const double t0 = static_cast<double>(c) * kColumn, t1 = t0 + kColumn;
    if (band.at) {
      const auto [hz, q] = band.at(t0 + 0.5 * kColumn);
      h.set(band.hears, hz, q, sampleRate);
    } else {
      h.set(band.hears, band.hz, band.q, sampleRate);
    }
    heard.clear(h);
    for (const LevelSource& s : sources)
      view.blocks(s.number, c, c + 1, 0, [&](const dsp::PrintStore::Block& b) {
        if (!b.cells) return;
        const auto k = static_cast<uint32_t>((c - b.column) / dsp::PrintStore::span(b.level));
        const uint32_t revision = k < b.columns ? b.revisions[k].load(std::memory_order_relaxed) : 0;
        if (revision == 0) return;
        const RowGain *now = nullptr, *then = nullptr;
        const float* w = nullptr;
        doc::SideGains sides;
        if (gainThen(s.then.get(), revision, then) && (now = s.now.get()) != then) (void)ratio.over(now, then, t0, t1, by.data(), sides), w = by.data();
        heard.add(h, powers, b.levels + size_t{k} * kRows, b.pans + size_t{k} * kRows, w, sides * s.over);
      });
    double out = heard.level(h);
    if (out == kSilent) continue;  // (what a fader that is far down leaves of nothing is not a level)
    out -= db;
    if (own != nullptr) {  // (one number for the band: what it does at the frequency the band is at)
      const float* o = own->still();
      if (o == nullptr) (void)own->over(t0, t1, less.data()), o = less.data();
      const auto r = static_cast<size_t>(std::clamp(dsp::sourceRowOf(static_cast<float>(h.hz)), 0.0f, static_cast<float>(kRows - 1)));
      out -= 10.0 * std::log10(std::clamp(static_cast<double>(o[r]), 1e-3, 1e3));
    }
    levels.push_back(out);
  }
  if (levels.empty()) return std::nullopt;
  const double most = *std::max_element(levels.begin(), levels.end());
  if (most < kNothing) return std::nullopt;
  std::erase_if(levels, [&](double x) { return x < most - kSounds; });
  const auto over = [&](size_t tenths) {
    const auto at = levels.begin() + static_cast<std::ptrdiff_t>(levels.size() * tenths / 10);
    std::nth_element(levels.begin(), at, levels.end());
    return *at;
  };
  return Loudness{over(9), over(5)};
}

double thresholdFor(const Loudness& l, double gainDb, double ratio) noexcept {
  const double half = ratio > 1.0 ? 0.5 * std::fabs(gainDb) / (1.0 - 1.0 / ratio) : 0.0;
  return std::clamp(l.loud - std::min(half, std::max(l.loud - l.typical, kActs)), doc::kBandThresholdMinDb, 0.0);
}

}  // namespace pq::views::visualizer
