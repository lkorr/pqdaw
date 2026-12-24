#include "sum_compose.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "pq/core/fast_math.h"

namespace pq::views::visualizer {

namespace {

constexpr float kTiny = 1e-20f;  // −200 dB
constexpr float kLeast = 0.03f;  // of its power, a part always counts: where all cancel out there is still a colour

float toLinear(float v) noexcept { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }

// Linear light as it is stored, 0 … 255.
__forceinline __m256 stored(__m256 x) noexcept {
  x = _mm256_min_ps(_mm256_max_ps(x, _mm256_set1_ps(1e-7f)), _mm256_set1_ps(1.0f));
  const __m256 bent = _mm256_fmadd_ps(fastExp2(_mm256_mul_ps(fastLog2(x), _mm256_set1_ps(1.0f / 2.4f))), _mm256_set1_ps(255.0f * 1.055f), _mm256_set1_ps(-255.0f * 0.055f));
  return _mm256_blendv_ps(bent, _mm256_mul_ps(x, _mm256_set1_ps(255.0f * 12.92f)), _mm256_cmp_ps(x, _mm256_set1_ps(0.0031308f), _CMP_LT_OQ));
}

__forceinline __m256 powersOf(const float* powers, const uint8_t* levels) noexcept {
  return _mm256_i32gather_ps(powers, _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(levels))), 4);
}

// The mean over five rows, 1 4 6 4 1.
__forceinline __m256 soft(const float* p) noexcept {
  const __m256 far = _mm256_add_ps(_mm256_loadu_ps(p - 2), _mm256_loadu_ps(p + 2)), near = _mm256_add_ps(_mm256_loadu_ps(p - 1), _mm256_loadu_ps(p + 1));
  return _mm256_fmadd_ps(_mm256_loadu_ps(p), _mm256_set1_ps(6.0f / 16.0f), _mm256_fmadd_ps(near, _mm256_set1_ps(4.0f / 16.0f), _mm256_mul_ps(far, _mm256_set1_ps(1.0f / 16.0f))));
}

}  // namespace

std::array<float, 4> mixable(float r, float g, float b) noexcept {
  const float R = toLinear(r), G = toLinear(g), B = toLinear(b);
  const float l = std::cbrt(0.4122214708f * R + 0.5363325363f * G + 0.0514459929f * B);
  const float m = std::cbrt(0.2119034982f * R + 0.6806995451f * G + 0.1073969566f * B);
  const float s = std::cbrt(0.0883024619f * R + 0.2817188376f * G + 0.6299787005f * B);
  const float a = 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s, c = 0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s;
  return {0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s, a, c, std::hypot(a, c)};
}

Rgbf blended(std::span<const float> weights, std::span<const std::array<float, 4>> colours) noexcept {
  float W = 0.0f;
  std::array<float, 4> c{};
  for (size_t i = 0; i < weights.size(); ++i) {
    W += weights[i];
    for (size_t k = 0; k < 4; ++k) c[k] += weights[i] * colours[i][k];
  }
  if (W <= 0.0f) W = 1.0f, c = SumMixer::kUnknown;  // (column(): none of it is any part's)
  for (float& v : c) v /= W;
  const float back = std::max(1.0f, std::sqrt(c[3] / std::max(std::hypot(c[1], c[2]), 1e-3f)));
  const float a = back * c[1], b = back * c[2];
  const auto cube = [](float v) { return v * v * v; };
  const float l = cube(c[0] + 0.3963377774f * a + 0.2158037573f * b), m = cube(c[0] - 0.1055613458f * a - 0.0638541728f * b), s = cube(c[0] - 0.0894841775f * a - 1.2914855480f * b);
  const auto stored = [](float v) { return std::clamp(v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f, 0.0f, 1.0f); };
  return {stored(4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s), stored(-1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s),
          stored(-0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s)};
}

void SumMixer::room(size_t parts) {
  if (lines_.size() < (parts + 2) * kLine) {
    lines_ = AlignedBuffer<float>((parts + 2) * kLine);
    std::fill_n(lines_.data(), lines_.size(), 0.0f);
  }
  if (soft_.size() < 3 * 8 * parts) soft_ = AlignedBuffer<float>(3 * 8 * parts);
}

uint32_t SumMixer::column(std::span<const Part> parts, const float* powers, const uint8_t* whole, const float* gain, const float* chain, uint16_t* levels,
                          uint32_t* colours, float* shares) {
  const size_t n = parts.size();
  room(n);
  const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f), tiny = _mm256_set1_ps(kTiny);
  float *const sum = line(n), *const total = line(n + 1);
  // The parts' powers as they are now, and what an edit of theirs makes of their total.
  std::fill_n(total, kRows, 0.0f);
  std::fill_n(sum, kRows, 0.0f);
  const bool edited = std::any_of(parts.begin(), parts.end(), [](const Part& p) { return p.gain != p.beside; });
  for (size_t i = 0; i < n; ++i) {
    const Part& y = parts[i];
    float* const own = line(i);
    for (uint32_t r = 0; r < kRows; r += 8) {
      __m256 p = powersOf(powers, y.levels + r);
      if (y.over != 1.0f) p = _mm256_mul_ps(p, _mm256_set1_ps(y.over));
      if (chain != nullptr && !y.apart) p = _mm256_mul_ps(p, _mm256_loadu_ps(chain + r));
      if (edited) _mm256_storeu_ps(total + r, _mm256_add_ps(_mm256_loadu_ps(total + r), y.beside != nullptr ? _mm256_mul_ps(p, _mm256_loadu_ps(y.beside + r)) : p));
      if (y.gain != nullptr) p = _mm256_mul_ps(p, _mm256_loadu_ps(y.gain + r));
      if (edited) _mm256_storeu_ps(sum + r, _mm256_add_ps(_mm256_loadu_ps(sum + r), p));
      _mm256_storeu_ps(own + r, p);
    }
  }
  for (uint32_t r = 0; r < kRows; r += 8) {
    __m256 p = powersOf(powers, whole + r);
    if (gain != nullptr) p = _mm256_mul_ps(p, _mm256_loadu_ps(gain + r));
    if (edited) {
      const __m256 was = _mm256_loadu_ps(total + r), by = _mm256_div_ps(_mm256_loadu_ps(sum + r), _mm256_max_ps(was, tiny));
      p = _mm256_blendv_ps(p, _mm256_mul_ps(p, by), _mm256_cmp_ps(was, tiny, _CMP_GT_OQ));
    }
    _mm256_storeu_ps(sum + r, p);
  }
  const __m256 steps = _mm256_set1_ps(kMixSteps), least = _mm256_set1_ps(kMixLeastLog2), most = _mm256_set1_ps(65535.0f);
  for (uint32_t r = 0; r < kRows; r += 8) {
    const __m256 own = _mm256_loadu_ps(sum + r), there = _mm256_cmp_ps(own, zero, _CMP_GT_OQ);
    if (_mm256_movemask_ps(there) == 0) {
      _mm_storeu_si128(reinterpret_cast<__m128i*>(levels + r), _mm_setzero_si128());
      _mm256_storeu_si256(reinterpret_cast<__m256i*>(colours + r), _mm256_setzero_si256());
      if (shares != nullptr)
        for (size_t i = 0; i < n; ++i) _mm256_storeu_ps(shares + i * kRows + r, zero);
      continue;
    }
    __m256 v = _mm256_fmadd_ps(_mm256_sub_ps(fastLog2(_mm256_max_ps(own, tiny)), least), steps, one);
    v = _mm256_and_ps(_mm256_min_ps(_mm256_max_ps(v, one), most), there);
    const __m256i u = _mm256_cvtps_epi32(v);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(levels + r), _mm_packus_epi32(_mm256_castsi256_si128(u), _mm256_extracti128_si256(u, 1)));

    float *const s = soft_.data(), *const a = s + 8 * n, *const w = a + 8 * n;
    __m256 A = zero, Q = zero, E = zero;
    for (size_t i = 0; i < n; ++i) {
      const __m256 p = soft(line(i) + r), root = _mm256_sqrt_ps(p);
      _mm256_store_ps(s + 8 * i, p), _mm256_store_ps(a + 8 * i, root);
      if (parts[i].apart) E = _mm256_add_ps(E, p);
      else A = _mm256_add_ps(A, root), Q = _mm256_add_ps(Q, p);
    }
    const __m256 all = soft(sum + r), beside = _mm256_sub_ps(_mm256_sub_ps(all, Q), E), pairs = _mm256_max_ps(_mm256_fmsub_ps(A, A, Q), tiny);
    const __m256 t = _mm256_min_ps(_mm256_max_ps(_mm256_div_ps(beside, pairs), _mm256_set1_ps(-1.0f)), one);
    // What is louder than all parts can be together is somebody else's (a track that is not shown; a note that was changed since, in a
    // part that was printed anew and the sum was not): in grey. The parts have the rest of the colour.
    const __m256 mostOf = _mm256_mul_ps(_mm256_set1_ps(kForeign), _mm256_fmadd_ps(A, A, E));
    const __m256 other = _mm256_div_ps(_mm256_max_ps(_mm256_sub_ps(all, mostOf), zero), _mm256_max_ps(all, tiny)), ours = _mm256_sub_ps(one, other);
    __m256 W = zero, L = zero, x = zero, y = zero, C = zero;
    for (size_t i = 0; i < n; ++i) {
      const __m256 p = _mm256_load_ps(s + 8 * i), root = _mm256_load_ps(a + 8 * i);
      __m256 k = parts[i].apart ? p : _mm256_fmadd_ps(_mm256_mul_ps(t, root), _mm256_sub_ps(A, root), p);
      k = _mm256_max_ps(k, _mm256_mul_ps(p, _mm256_set1_ps(kLeast)));
      k = _mm256_div_ps(k, _mm256_max_ps(_mm256_add_ps(Q, E), tiny));  // (4th powers are to come: near 1)
      k = _mm256_mul_ps(k, k);
      _mm256_store_ps(w + 8 * i, k);
      const float* c = parts[i].colour + r / 2;
      W = _mm256_add_ps(W, k);
      L = _mm256_fmadd_ps(k, _mm256_broadcast_ss(c), L);
      x = _mm256_fmadd_ps(k, _mm256_broadcast_ss(c + 1), x);
      y = _mm256_fmadd_ps(k, _mm256_broadcast_ss(c + 2), y);
      C = _mm256_fmadd_ps(k, _mm256_broadcast_ss(c + 3), C);
    }
    const __m256 per = _mm256_div_ps(ours, _mm256_max_ps(W, tiny));
    L = _mm256_fmadd_ps(L, per, _mm256_mul_ps(other, _mm256_set1_ps(kUnknown[0]))), x = _mm256_mul_ps(x, per), y = _mm256_mul_ps(y, per), C = _mm256_mul_ps(C, per);
    const __m256 has = _mm256_sqrt_ps(_mm256_fmadd_ps(x, x, _mm256_mul_ps(y, y)));
    const __m256 back = _mm256_max_ps(_mm256_sqrt_ps(_mm256_div_ps(C, _mm256_max_ps(has, _mm256_set1_ps(1e-3f)))), one);
    x = _mm256_mul_ps(x, back), y = _mm256_mul_ps(y, back);
    __m256 l0 = _mm256_fmadd_ps(y, _mm256_set1_ps(0.2158037573f), _mm256_fmadd_ps(x, _mm256_set1_ps(0.3963377774f), L));
    __m256 m0 = _mm256_fmadd_ps(y, _mm256_set1_ps(-0.0638541728f), _mm256_fmadd_ps(x, _mm256_set1_ps(-0.1055613458f), L));
    __m256 s0 = _mm256_fmadd_ps(y, _mm256_set1_ps(-1.2914855480f), _mm256_fmadd_ps(x, _mm256_set1_ps(-0.0894841775f), L));
    l0 = _mm256_mul_ps(l0, _mm256_mul_ps(l0, l0)), m0 = _mm256_mul_ps(m0, _mm256_mul_ps(m0, m0)), s0 = _mm256_mul_ps(s0, _mm256_mul_ps(s0, s0));
    const auto light = [&](float a0, float a1, float a2) noexcept {
      return _mm256_cvtps_epi32(stored(_mm256_fmadd_ps(l0, _mm256_set1_ps(a0), _mm256_fmadd_ps(m0, _mm256_set1_ps(a1), _mm256_mul_ps(s0, _mm256_set1_ps(a2))))));
    };
    const __m256i red = light(4.0767416621f, -3.3077115913f, 0.2309699292f), green = light(-1.2684380046f, 2.6097574011f, -0.3413193965f);
    const __m256i blue = light(-0.0041960863f, -0.7034186147f, 1.7076147010f);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(colours + r), _mm256_or_si256(red, _mm256_or_si256(_mm256_slli_epi32(green, 8), _mm256_slli_epi32(blue, 16))));
    if (shares != nullptr)
      for (size_t i = 0; i < n; ++i) _mm256_storeu_ps(shares + i * kRows + r, _mm256_mul_ps(_mm256_load_ps(w + 8 * i), per));
  }
  return static_cast<uint32_t>(n + 2) * kRowGroups;
}

uint32_t SumMixer::lost(std::span<const Part> parts, const float* powers, const uint8_t* whole, uint8_t* out, float* down) {
  const size_t n = parts.size();
  room(n);
  float *const sum = line(n), *const total = line(n + 1);
  std::fill_n(total, kRows, 0.0f);
  for (const Part& p : parts) {
    if (p.apart) continue;
    const __m256 over = _mm256_set1_ps(p.over);
    for (uint32_t r = 0; r < kRows; r += 8) {
      const __m256 by = p.beside != nullptr ? _mm256_loadu_ps(p.beside + r) : over;
      _mm256_storeu_ps(total + r, _mm256_fmadd_ps(by, powersOf(powers, p.levels + r), _mm256_loadu_ps(total + r)));
    }
  }
  for (uint32_t r = 0; r < kRows; r += 8) _mm256_storeu_ps(sum + r, powersOf(powers, whole + r));
  alignas(32) std::array<float, 8> in, is;
  for (uint32_t r = 0; r < kRows; r += 8) {
    _mm256_store_ps(in.data(), soft(total + r)), _mm256_store_ps(is.data(), soft(sum + r));
    for (uint32_t k = 0; k < 8; ++k) {
      const float hz = dsp::sourceRowHz(static_cast<float>(r + k) + 0.5f), db = 10.0f * std::log10(std::max(in[k], kTiny));
      const float less = db - 10.0f * std::log10(std::max(is[k], kTiny));
      if (down != nullptr) down[r + k] = less;
      const float seen = (db + kTiltDb * std::log2(hz / 1000.0f) - floorDbAt(hz) - 10.0f) * (1.0f / 12.0f);  // (of what would hardly be seen nothing is missed)
      const float x = std::clamp((less - kLostDb) / (kGoneDb - kLostDb), 0.0f, 1.0f) * std::clamp(seen, 0.0f, 1.0f);
      out[r + k] = static_cast<uint8_t>(255.0f * x + 0.5f);
    }
  }
  return static_cast<uint32_t>(n + 8) * kRowGroups;
}

void SumMixer::patches(const uint8_t* now, const uint8_t* before, Patch* out) noexcept {
  // Whether anything within kReach rows is lost: how far the last one of these is, from below and from above.
  const auto grown = [](const uint8_t* of, std::array<bool, kRows>& on) {
    uint32_t since = kReach + 1;
    for (uint32_t r = 0; r < kRows; ++r) on[r] = (since = of[r] >= kPatchFrom ? 0 : since + 1) <= kReach;
    since = kReach + 1;
    for (uint32_t r = kRows; r-- > 0;) on[r] = (since = of[r] >= kPatchFrom ? 0 : since + 1) <= kReach || on[r];
  };
  std::array<bool, kRows> on, was;
  grown(now, on);
  if (before != nullptr) grown(before, was);
  for (uint32_t r = 0; r < kRows; ++r) {
    const auto off = [&](uint32_t away) { return (r >= away && !on[r - away]) || (r + away < kRows && !on[r + away]); };
    const bool side = before != nullptr && was[r] != on[r];
    out[r] = side || (on[r] && (off(1) || off(2))) ? Patch::Edge : on[r] ? Patch::Inside : Patch::None;  // (two rows: a pixel)
  }
}

void SumMixer::hatch(const Patch* patch, int64_t node, uint32_t* texels) noexcept {
  constexpr uint32_t kEvery = 12, kWide = 4;
  constexpr float kGround = 0.45f, kInk = 0.4f, kEdge = 0.75f;
  for (uint32_t r = 0; r < kRows; r += 8) {
    uint64_t any = 0;
    std::memcpy(&any, patch + r, 8);
    if (any == 0) continue;
    for (uint32_t k = r; k < r + 8; ++k) {
      if (patch[k] == Patch::None) continue;
      const bool edge = patch[k] == Patch::Edge, line = (k + 3u * static_cast<uint32_t>(node & 0xFFFF)) % kEvery < kWide;
      const float a = edge ? kEdge : line ? kInk : 0.0f, under = kGround * (1.0f - a);
      const uint32_t was = texels[k];
      uint32_t is = 255u << 24;
      for (const auto& [shift, ink] : {std::pair{0, 236.0f}, std::pair{8, 236.0f}, std::pair{16, 240.0f}}) is |= static_cast<uint32_t>(static_cast<float>((was >> shift) & 255u) * under + ink * a + 0.5f) << shift;
      texels[k] = is;
    }
  }
}

}  // namespace pq::views::visualizer
