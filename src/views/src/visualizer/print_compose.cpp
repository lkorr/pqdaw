#include "print_compose.h"

#include <immintrin.h>

#include <algorithm>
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
    }
    unseen = static_cast<uint8_t>(std::clamp((kUnseenDb - S::kDbFloor) / S::kDbStep + 1.0f, 0.0f, 255.0f));
  }
};
const Tables& tables() {
  static const Tables t;
  return t;
}

}  // namespace

namespace {

constexpr uint8_t kBeside = 32;  // steps of 0.5 dB: 16 dB

// active[g]: the layers that count in rows [8 g, 8 g + 8). Returns how many bits it set.
uint32_t findActive(const PrintLayer* layers, uint32_t count, uint64_t* active) noexcept {
  const __m256i unseen = _mm256_set1_epi8(static_cast<char>(tables().unseen)), beside = _mm256_set1_epi8(static_cast<char>(kBeside));
  auto level = [&](const PrintLayer& y, uint32_t r, int gain) noexcept {
    const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(y.levels + r));
    if (gain == 0) return v;
    const __m256i by = _mm256_set1_epi8(static_cast<char>(std::abs(gain)));
    return gain < 0 ? _mm256_subs_epu8(v, by) : _mm256_adds_epu8(v, by);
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

}  // namespace

uint32_t composeColumn(const PrintLayer* layers, uint32_t count, uint32_t* texels) noexcept {
  uint64_t active[kRowGroups];
  const uint32_t taken = findActive(layers, count, active);
  const Tables& t = tables();
  const __m256 lo = _mm256_load_ps(t.lo), mid = _mm256_load_ps(t.mid), hi = _mm256_load_ps(t.hi);
  const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f);
  const __m256 tiny = _mm256_set1_ps(1e-36f), full = _mm256_set1_ps(255.0f);
  const __m256 bend = _mm256_set1_ps(0.62f), straight = _mm256_set1_ps(0.38f);
  const __m256 knee = _mm256_set1_ps(0.80f), hot = _mm256_set1_ps(1.9f), vivid = _mm256_set1_ps(kVivid);
  const __m256 lumaR = _mm256_set1_ps(0.30f), lumaG = _mm256_set1_ps(0.59f), lumaB = _mm256_set1_ps(0.11f);
  // For the 4th powers: −94 dB stays over `tiny`; the cap keeps the sum of 64 of them finite whatever the gains.
  const __m256 centre = _mm256_set1_ps(1e2f), cap = _mm256_set1_ps(3e8f);
  auto power = [&](const PrintLayer& y, uint32_t r) noexcept {
    const __m256i v = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(y.levels + r)));
    const __m256 a = _mm256_permutevar8x32_ps(lo, v), b = _mm256_permutevar8x32_ps(mid, _mm256_srli_epi32(v, 3));
    const __m256 c = _mm256_permutevar8x32_ps(hi, _mm256_srli_epi32(v, 6));
    // (Byte 0, nothing, comes out as −110.5 dB: far below the floor, and too little to give a colour.)
    return _mm256_mul_ps(_mm256_mul_ps(_mm256_mul_ps(a, b), c), _mm256_loadu_ps(y.gain + r));
  };
  for (uint32_t g = 0; g < kRowGroups; ++g) {
    const uint32_t r = 8 * g;
    uint64_t m = active[g];
    __m256i* out = reinterpret_cast<__m256i*>(texels + r);
    if (m == 0) {
      _mm256_storeu_si256(out, _mm256_setzero_si256());
      continue;
    }
    __m256 sum, red, green, blue;
    if ((m & (m - 1)) == 0) {  // one source: its colour as it is
      const PrintLayer& y = layers[_tzcnt_u64(m)];
      sum = power(y, r);
      red = _mm256_broadcast_ss(y.colour + 4 * g);
      green = _mm256_broadcast_ss(y.colour + 4 * g + 1);
      blue = _mm256_broadcast_ss(y.colour + 4 * g + 2);
    } else {
      __m256 weights = zero;
      sum = red = green = blue = zero;
      for (; m != 0; m &= m - 1) {
        const PrintLayer& y = layers[_tzcnt_u64(m)];
        const __m256 p = power(y, r), c = _mm256_min_ps(_mm256_mul_ps(p, centre), cap), c2 = _mm256_mul_ps(c, c), w = _mm256_mul_ps(c2, c2);
        sum = _mm256_add_ps(sum, p);
        weights = _mm256_add_ps(weights, w);
        red = _mm256_fmadd_ps(w, _mm256_broadcast_ss(y.colour + 4 * g), red);
        green = _mm256_fmadd_ps(w, _mm256_broadcast_ss(y.colour + 4 * g + 1), green);
        blue = _mm256_fmadd_ps(w, _mm256_broadcast_ss(y.colour + 4 * g + 2), blue);
      }
      const __m256 per = _mm256_div_ps(one, _mm256_max_ps(weights, tiny));
      red = _mm256_mul_ps(red, per), green = _mm256_mul_ps(green, per), blue = _mm256_mul_ps(blue, per);
    }
    // Brightness: 0 at the floor, 1 at the ceiling, bent so that the quiet stays dark; over the knee the colour goes on
    // to its lightest, channel by channel.
    __m256 b = _mm256_fmadd_ps(fastLog2(_mm256_max_ps(sum, tiny)), _mm256_load_ps(t.scale + r), _mm256_load_ps(t.base + r));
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
    _mm256_storeu_si256(out, _mm256_or_si256(_mm256_or_si256(cr, _mm256_slli_epi32(cg, 8)),
                                             _mm256_or_si256(_mm256_slli_epi32(cb, 16), _mm256_slli_epi32(ca, 24))));
  }
  return taken;
}

}  // namespace pq::views::visualizer
