#include "print_compose.h"

#include <immintrin.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>

#include "pq/core/fast_math.h"

namespace pq::views::visualizer {

alignas(32) const uint8_t kNoLevels[kRows] = {};

namespace {

constexpr float kDbPerOct = 3.01029996f;
// Below this no level byte is seen: the floor under the largest tilt, less what 16 sources of it would add up to.
constexpr float kUnseenDb = kFloorDb - 4.4f * kTiltDb - 6.0f;

struct Tables {
  alignas(32) float lo[8], mid[8], hi[8];   // a level byte's power as a product: bits 0–2, 3–5, 6–7
  alignas(32) float scale[kRows], base[kRows];  // brightness = log2(power) · scale[row] + base[row]
  alignas(32) float settle[kRows];              // that · settle[row]: how far over black it is, 1: kSettleDb
  uint8_t unseen;                           // the highest byte that is not seen
  Tables() {
    using S = dsp::PrintStore;
    for (int i = 0; i < 8; ++i) {
      lo[i] = std::pow(10.0f, 0.1f * S::kDbStep * static_cast<float>(i));
      mid[i] = std::pow(10.0f, 0.1f * S::kDbStep * static_cast<float>(8 * i));
      hi[i] = std::pow(10.0f, 0.1f * (S::kDbFloor - S::kDbStep + S::kDbStep * static_cast<float>(64 * (i & 3))));
    }
    for (uint32_t r = 0; r < kRows; ++r) {
      const float hz = dsp::sourceRowHz(static_cast<float>(r) + 0.5f), floor = floorDbAt(hz);
      scale[r] = kDbPerOct / (kCeilDb - floor);
      base[r] = (kTiltDb * std::log2(hz / 1000.0f) - floor) / (kCeilDb - floor);
      settle[r] = (kCeilDb - floor) / kSettleDb;
    }
    unseen = static_cast<uint8_t>(std::clamp((kUnseenDb - S::kDbFloor) / S::kDbStep + 1.0f, 0.0f, 255.0f));
  }
};
const Tables& tables() {
  static const Tables t;
  return t;
}

constexpr float kTiny = 1e-36f;
constexpr uint8_t kBeside = 32;  // steps of 0.5 dB: 16 dB

// active[g]: the layers that count in rows [8 g, 8 g + 8), bytes up to `least` never. Returns how many bits it set.
uint32_t findActive(const PrintLayer* layers, uint32_t count, uint8_t least, uint64_t* active) noexcept {
  const __m256i unseen = _mm256_set1_epi8(static_cast<char>(least)), beside = _mm256_set1_epi8(static_cast<char>(kBeside));
  auto level = [&](const PrintLayer& y, uint32_t r, int gain) noexcept {
    const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(y.levels + r));
    if (gain == 0) return v;
    const __m256i by = _mm256_set1_epi8(static_cast<char>(std::abs(gain)));
    // (A gain up does not make something out of byte 0, nothing.)
    return gain < 0 ? _mm256_subs_epu8(v, by) : _mm256_andnot_si256(_mm256_cmpeq_epi8(v, _mm256_setzero_si256()), _mm256_adds_epu8(v, by));
  };
  uint32_t taken = 0;
  for (uint32_t r = 0; r < kRows; r += 32) {
    __m256i most = _mm256_setzero_si256();
    for (uint32_t i = 0; i < count; ++i) most = _mm256_max_epu8(most, level(layers[i], r, layers[i].gainLo));
    const __m256i under = _mm256_max_epu8(_mm256_subs_epu8(most, beside), unseen);
    uint64_t* const a = active + r / 8;
    a[0] = a[1] = a[2] = a[3] = 0;
    for (uint32_t i = 0; i < count; ++i) {
      // Bytes over `under`: what is left after a saturating subtraction.
      const __m256i none = _mm256_cmpeq_epi64(_mm256_subs_epu8(level(layers[i], r, layers[i].gainHi), under), _mm256_setzero_si256());
      for (uint32_t m = ~static_cast<uint32_t>(_mm256_movemask_pd(_mm256_castsi256_pd(none))) & 15u; m != 0; m &= m - 1) {
        a[_tzcnt_u32(m)] |= uint64_t{1} << i;
        ++taken;
      }
    }
  }
  return taken;
}

// Eight cells before anything is done to all sources together.
struct Cells {
  __m256 power, red, green, blue;
};

// The layers mixed, 8 rows at a time: put(first row, cells), or none(first row) where nothing counts. `kRaised`: they may still
// be raised, so what is under the floor counts too, and byte 0 (nothing) has no power at all.
template <bool kRaised, class Put, class None>
__forceinline uint32_t eachRows(const PrintLayer* layers, uint32_t count, Put&& put, None&& none) noexcept {
  const Tables& t = tables();
  uint64_t active[kRowGroups];
  const uint32_t taken = findActive(layers, count, kRaised ? uint8_t{0} : t.unseen, active);
  const __m256 lo = _mm256_load_ps(t.lo), mid = _mm256_load_ps(t.mid), hi = _mm256_load_ps(t.hi);
  const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f), tiny = _mm256_set1_ps(kTiny);
  // For the 4th powers: −94 dB stays over `tiny`; the cap keeps the sum of 64 of them finite whatever the gains.
  const __m256 centre = _mm256_set1_ps(1e2f), cap = _mm256_set1_ps(3e8f);
  auto power = [&](const PrintLayer& y, uint32_t r) noexcept {
    const __m256i v = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(y.levels + r)));
    const __m256 a = _mm256_permutevar8x32_ps(lo, v), b = _mm256_permutevar8x32_ps(mid, _mm256_srli_epi32(v, 3));
    const __m256 d = _mm256_permutevar8x32_ps(hi, _mm256_srli_epi32(v, 6));
    const __m256 p = _mm256_mul_ps(_mm256_mul_ps(_mm256_mul_ps(a, b), d), _mm256_loadu_ps(y.gain + r));
    // Byte 0, nothing, comes out as −110.5 dB: far below the floor, and too little to give a colour, unless it is raised.
    if constexpr (!kRaised) {
      if (y.gainHi <= 0) return p;
    }
    return _mm256_andnot_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(v, _mm256_setzero_si256())), p);
  };
  for (uint32_t g = 0; g < kRowGroups; ++g) {
    const uint32_t r = 8 * g;
    uint64_t m = active[g];
    if (m == 0) {
      none(r);
      continue;
    }
    Cells c;
    if ((m & (m - 1)) == 0) {  // one source: its colour as it is
      const PrintLayer& y = layers[_tzcnt_u64(m)];
      c = {power(y, r), _mm256_broadcast_ss(y.colour + 4 * g), _mm256_broadcast_ss(y.colour + 4 * g + 1), _mm256_broadcast_ss(y.colour + 4 * g + 2)};
    } else {
      __m256 weights = zero;
      c = {zero, zero, zero, zero};
      for (; m != 0; m &= m - 1) {
        const PrintLayer& y = layers[_tzcnt_u64(m)];
        const __m256 p = power(y, r), q = _mm256_min_ps(_mm256_mul_ps(p, centre), cap), q2 = _mm256_mul_ps(q, q), w = _mm256_mul_ps(q2, q2);
        c.power = _mm256_add_ps(c.power, p);
        weights = _mm256_add_ps(weights, w);
        c.red = _mm256_fmadd_ps(w, _mm256_broadcast_ss(y.colour + 4 * g), c.red);
        c.green = _mm256_fmadd_ps(w, _mm256_broadcast_ss(y.colour + 4 * g + 1), c.green);
        c.blue = _mm256_fmadd_ps(w, _mm256_broadcast_ss(y.colour + 4 * g + 2), c.blue);
      }
      const __m256 per = _mm256_div_ps(one, _mm256_max_ps(weights, tiny));
      c.red = _mm256_mul_ps(c.red, per), c.green = _mm256_mul_ps(c.green, per), c.blue = _mm256_mul_ps(c.blue, per);
    }
    put(r, c);
  }
  return taken;
}

__forceinline __m256i rgb8(const Cells& c) noexcept {
  return _mm256_or_si256(_mm256_cvtps_epi32(c.red), _mm256_or_si256(_mm256_slli_epi32(_mm256_cvtps_epi32(c.green), 8), _mm256_slli_epi32(_mm256_cvtps_epi32(c.blue), 16)));
}

// The texels of 8 cells from row r on: log2 of their power, and their colour. Their heights too, if asked for.
__forceinline __m256i lit(const Tables& t, uint32_t r, __m256 level, __m256 red, __m256 green, __m256 blue, uint16_t* heights, const RowHeights* by) noexcept {
  const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f), full = _mm256_set1_ps(255.0f);
  const __m256 bend = _mm256_set1_ps(0.62f), straight = _mm256_set1_ps(0.38f);
  const __m256 knee = _mm256_set1_ps(0.80f), hot = _mm256_set1_ps(1.9f), vivid = _mm256_set1_ps(kVivid);
  const __m256 lumaR = _mm256_set1_ps(0.30f), lumaG = _mm256_set1_ps(0.59f), lumaB = _mm256_set1_ps(0.11f);
  // Brightness: 0 at the floor, 1 at the ceiling, bent so that the quiet stays dark; over the knee the colour goes on
  // to its lightest, channel by channel.
  __m256 b = _mm256_fmadd_ps(level, _mm256_load_ps(t.scale + r), _mm256_load_ps(t.base + r));
  if (heights != nullptr) {
    // (RowHeights::heightOf)
    const __m256 whole = _mm256_set1_ps(kFullHeight), room = _mm256_set1_ps(kOverHeight);
    const __m256 way = _mm256_max_ps(_mm256_mul_ps(_mm256_fmsub_ps(level, _mm256_set1_ps(kDbPerOct), _mm256_load_ps(by->ground.data() + r)), _mm256_set1_ps(kHeightPerDb)), zero);
    const __m256 more = _mm256_max_ps(_mm256_sub_ps(way, whole), zero);
    const __m256 high = _mm256_add_ps(_mm256_min_ps(way, whole), _mm256_div_ps(_mm256_mul_ps(room, more), _mm256_add_ps(room, more)));
    const __m256 there = _mm256_min_ps(_mm256_max_ps(_mm256_mul_ps(b, _mm256_load_ps(t.settle + r)), zero), one);
    const __m256i h = _mm256_cvtps_epi32(_mm256_mul_ps(_mm256_mul_ps(high, there), _mm256_set1_ps(65535.0f)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(heights + r), _mm_packus_epi32(_mm256_castsi256_si128(h), _mm256_extracti128_si256(h, 1)));
  }
  b = _mm256_min_ps(_mm256_max_ps(b, zero), _mm256_set1_ps(1.15f));
  // The chroma: away from the cell's own grey, once for all its sources.
  const __m256 grey = _mm256_fmadd_ps(red, lumaR, _mm256_fmadd_ps(green, lumaG, _mm256_mul_ps(blue, lumaB)));
  const __m256 more = _mm256_fmadd_ps(vivid, _mm256_max_ps(_mm256_sub_ps(one, b), zero), one);
  red = _mm256_max_ps(_mm256_fmadd_ps(_mm256_sub_ps(red, grey), more, grey), zero);
  green = _mm256_max_ps(_mm256_fmadd_ps(_mm256_sub_ps(green, grey), more, grey), zero);
  blue = _mm256_max_ps(_mm256_fmadd_ps(_mm256_sub_ps(blue, grey), more, grey), zero);
  const __m256 shown = _mm256_mul_ps(b, _mm256_fmadd_ps(bend, b, straight));
  const __m256 over = _mm256_max_ps(_mm256_sub_ps(b, knee), zero);
  const __m256 k = _mm256_fmadd_ps(_mm256_mul_ps(over, over), hot, shown);
  const __m256i cr = _mm256_cvtps_epi32(_mm256_min_ps(_mm256_mul_ps(red, k), full));
  const __m256i cg = _mm256_cvtps_epi32(_mm256_min_ps(_mm256_mul_ps(green, k), full));
  const __m256i cb = _mm256_cvtps_epi32(_mm256_min_ps(_mm256_mul_ps(blue, k), full));
  const __m256i ca = _mm256_cvtps_epi32(_mm256_min_ps(_mm256_mul_ps(shown, full), full));
  return _mm256_or_si256(_mm256_or_si256(cr, _mm256_slli_epi32(cg, 8)), _mm256_or_si256(_mm256_slli_epi32(cb, 16), _mm256_slli_epi32(ca, 24)));
}

}  // namespace

RowHeights::RowHeights(float slope) noexcept : slope_(slope) {
  for (uint32_t r = 0; r < kRows; ++r) {
    const float hz = dsp::sourceRowHz(static_cast<float>(r) + 0.5f);
    ground[r] = kFloorDb - tiltDb(slope, hz);
    black[r] = floorDbAt(hz) - kTiltDb * std::log2(hz / 1000.0f);
  }
}

uint32_t composeColumn(const PrintLayer* layers, uint32_t count, uint32_t* texels, uint16_t* heights, const RowHeights* by, uint32_t* colours) noexcept {
  assert(heights == nullptr || by != nullptr);
  const Tables& t = tables();
  const __m256 tiny = _mm256_set1_ps(kTiny);
  const auto at = [&](uint32_t r) noexcept { return reinterpret_cast<__m256i*>(texels + r); };
  return eachRows<false>(
      layers, count,
      [&](uint32_t r, const Cells& c) noexcept {
        _mm256_storeu_si256(at(r), lit(t, r, fastLog2(_mm256_max_ps(c.power, tiny)), c.red, c.green, c.blue, heights, by));
        if (colours != nullptr) _mm256_storeu_si256(reinterpret_cast<__m256i*>(colours + r), rgb8(c));
      },
      [&](uint32_t r) noexcept {
        _mm256_storeu_si256(at(r), _mm256_setzero_si256());
        if (heights != nullptr) _mm_storeu_si128(reinterpret_cast<__m128i*>(heights + r), _mm_setzero_si128());
      });
}

uint32_t mixColumn(const PrintLayer* layers, uint32_t count, uint16_t* levels, uint32_t* colours) noexcept {
  const __m256 tiny = _mm256_set1_ps(kTiny), zero = _mm256_setzero_ps(), least = _mm256_set1_ps(kMixLeastLog2), steps = _mm256_set1_ps(kMixSteps);
  const __m256 one = _mm256_set1_ps(1.0f), most = _mm256_set1_ps(65535.0f);
  return eachRows<true>(
      layers, count,
      [&](uint32_t r, const Cells& c) noexcept {
        __m256 v = _mm256_fmadd_ps(_mm256_sub_ps(fastLog2(_mm256_max_ps(c.power, tiny)), least), steps, one);
        v = _mm256_and_ps(_mm256_min_ps(_mm256_max_ps(v, one), most), _mm256_cmp_ps(c.power, zero, _CMP_GT_OQ));
        const __m256i n = _mm256_cvtps_epi32(v);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(levels + r), _mm_packus_epi32(_mm256_castsi256_si128(n), _mm256_extracti128_si256(n, 1)));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(colours + r), rgb8(c));
      },
      [&](uint32_t r) noexcept { _mm_storeu_si128(reinterpret_cast<__m128i*>(levels + r), _mm_setzero_si128()); });
}

void lightColumn(const uint16_t* levels, const uint32_t* colours, const float* all, uint32_t* texels, uint16_t* heights, const RowHeights* by) noexcept {
  assert(heights == nullptr || by != nullptr);
  const Tables& t = tables();
  const __m256 tiny = _mm256_set1_ps(kTiny), per = _mm256_set1_ps(1.0f / kMixSteps), least = _mm256_set1_ps(kMixLeastLog2 - 1.0f / kMixSteps);
  const __m256i byte = _mm256_set1_epi32(255);
  for (uint32_t r = 0; r < kRows; r += 8) {
    const __m128i n = _mm_loadu_si128(reinterpret_cast<const __m128i*>(levels + r));
    if (_mm_testz_si128(n, n) != 0) {
      _mm256_storeu_si256(reinterpret_cast<__m256i*>(texels + r), _mm256_setzero_si256());
      if (heights != nullptr) _mm_storeu_si128(reinterpret_cast<__m128i*>(heights + r), _mm_setzero_si128());
      continue;
    }
    const __m256i wide = _mm256_cvtepu16_epi32(n), rgb = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(colours + r));
    __m256 level = _mm256_fmadd_ps(_mm256_cvtepi32_ps(wide), per, least);
    if (all != nullptr) level = _mm256_add_ps(level, fastLog2(_mm256_max_ps(_mm256_loadu_ps(all + r), tiny)));
    const auto channel = [&](int shift) noexcept { return _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(rgb, shift), byte)); };
    const __m256i v = lit(t, r, level, channel(0), channel(8), channel(16), heights, by);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(texels + r), _mm256_andnot_si256(_mm256_cmpeq_epi32(wide, _mm256_setzero_si256()), v));
  }
}

}  // namespace pq::views::visualizer
