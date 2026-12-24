#include "land_ease.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "pq/core/fast_math.h"
#include "pq/dsp/source_analyzer.h"
#include "print_picture.h"

namespace pq::views::visualizer {

namespace {

constexpr int kSpan = 6;                    // a tone is looked for in windows of 2 · kSpan + 1 columns,
constexpr int kAround = 10;                 // over so many rows to either side;
constexpr float kLasts = 2.5f, kSure = 2.0f;  // it is one from kLasts dB over them on, and surely 2 dB further up;
constexpr float kShort = 0.735f;            // … in half such a window from more on: the mean of fewer columns of noise strays further
constexpr float kHole = 6.0f;               // dB under the noise: a hole in it is no deeper than this
constexpr int kNoise = 8;                   // the rows to either side that noise is the mean of
constexpr int kSkirt = 15;                  // rows
constexpr float kDip = 6.0f;                // dB: what gets less by up to this from slice to slice (a note's dip) is seen as it is
constexpr double kNear = 3.0;               // with fewer columns a slice (2 bars in view and less) the slope after a hit is steeper: a short gap is looked at there
constexpr int kPad = 16;
constexpr float kDbPerOct = 3.01029996f;
static_assert(kAround <= kPad && kNoise <= kPad && kSkirt <= kPad && kRows % 8 == 0);

using Row = std::array<float, kRows>;
using Tints = std::array<uint32_t, kRows>;
template <class T>
struct alignas(32) Padded {
  std::array<T, kRows + 2 * kPad> v;
  explicit Padded(const std::array<T, kRows>& of) noexcept {
    std::fill_n(v.begin(), kPad, of.front());
    std::copy(of.begin(), of.end(), v.begin() + kPad);
    std::fill_n(v.end() - kPad, kPad, of.back());
  }
  const T* at(int off) const noexcept { return v.data() + kPad + off; }
};

float step(float a, float b, float x) noexcept {
  const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}
template <class F>
void eachEight(F&& f) noexcept {
  for (uint32_t r = 0; r < kRows; r += 8) f(r);
}
// RowHeights::levelDb and heightOf, eight rows at a time: dB over the foot. Nothing is 0 to the last bit: what an EQ does (TurnView::slice) lifts all else.
__m256 overFoot(const RowHeights& law, const float* foot, uint32_t r, __m256 height) noexcept {
  const __m256 perDb = _mm256_set1_ps(kHeightPerDb), dBs = _mm256_set1_ps(1.0f / kHeightPerDb), full = _mm256_set1_ps(kFullHeight), room = _mm256_set1_ps(kOverHeight);
  const __m256 ground = _mm256_load_ps(law.ground.data() + r), black = _mm256_load_ps(law.black.data() + r), apart = _mm256_sub_ps(black, ground);
  const __m256 more = _mm256_min_ps(_mm256_max_ps(_mm256_sub_ps(height, full), _mm256_setzero_ps()), _mm256_set1_ps(0.999f * kOverHeight));
  const __m256 way = _mm256_add_ps(_mm256_min_ps(height, full), _mm256_div_ps(_mm256_mul_ps(room, more), _mm256_sub_ps(room, more)));
  const __m256 root = _mm256_sqrt_ps(_mm256_fmadd_ps(apart, apart, _mm256_mul_ps(height, _mm256_set1_ps(4.0f * kSettleDb / kHeightPerDb))));
  const __m256 settling = _mm256_mul_ps(_mm256_add_ps(_mm256_add_ps(black, ground), root), _mm256_set1_ps(0.5f));
  const __m256 settled = _mm256_cmp_ps(height, _mm256_mul_ps(_mm256_add_ps(apart, _mm256_set1_ps(kSettleDb)), perDb), _CMP_GE_OQ);
  const __m256 over = _mm256_sub_ps(_mm256_blendv_ps(settling, _mm256_fmadd_ps(way, dBs, ground), settled), _mm256_load_ps(foot + r));
  return _mm256_and_ps(over, _mm256_cmp_ps(height, _mm256_setzero_ps(), _CMP_GT_OQ));
}
__m256 heightOver(const RowHeights& law, const float* foot, uint32_t r, __m256 over) noexcept {
  const __m256 zero = _mm256_setzero_ps(), full = _mm256_set1_ps(kFullHeight), room = _mm256_set1_ps(kOverHeight), dB = _mm256_add_ps(over, _mm256_load_ps(foot + r));
  const __m256 way = _mm256_max_ps(_mm256_mul_ps(_mm256_sub_ps(dB, _mm256_load_ps(law.ground.data() + r)), _mm256_set1_ps(kHeightPerDb)), zero);
  const __m256 more = _mm256_max_ps(_mm256_sub_ps(way, full), zero);
  const __m256 there = _mm256_min_ps(_mm256_max_ps(_mm256_mul_ps(_mm256_sub_ps(dB, _mm256_load_ps(law.black.data() + r)), _mm256_set1_ps(1.0f / kSettleDb)), zero), _mm256_set1_ps(1.0f));
  return _mm256_mul_ps(there, _mm256_add_ps(_mm256_min_ps(way, full), _mm256_div_ps(_mm256_mul_ps(room, more), _mm256_add_ps(room, more))));
}
__m256 tintsAt(const uint32_t* p) noexcept { return _mm256_castsi256_ps(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p))); }
// The mean of the rows around each, the nearer the more.
void around(const Row& of, int by, Row& to) noexcept {
  const Padded<float> p(of);
  const float share = 1.0f / static_cast<float>((by + 1) * (by + 1));
  eachEight([&](uint32_t r) {
    __m256 sum = _mm256_mul_ps(_mm256_set1_ps(static_cast<float>(by + 1)), _mm256_loadu_ps(p.at(static_cast<int>(r))));
    for (int j = 1; j <= by; ++j)
      sum = _mm256_fmadd_ps(_mm256_set1_ps(static_cast<float>(by + 1 - j)),
                            _mm256_add_ps(_mm256_loadu_ps(p.at(static_cast<int>(r) - j)), _mm256_loadu_ps(p.at(static_cast<int>(r) + j))), sum);
    _mm256_storeu_ps(to.data() + r, _mm256_mul_ps(sum, _mm256_set1_ps(share)));
  });
}

}  // namespace

LandEase::Part LandEase::near(const Part& p, int64_t slice, int64_t per) noexcept {
  return {p.first > (slice - kSlices) * per - kReach ? p.first : 0};
}

bool LandEase::set(const RowHeights& law, int64_t per, double seconds) {
  if (law.slope() != slope_ || per_ == 0) {
    slope_ = law.slope();
    for (uint32_t r = 0; r < kRows; ++r) foot_[r] = std::max(law.black[r], law.ground[r]);
    made_.assign(kKept, Made{});
  }
  seconds = std::exp2(0.5 * std::round(2.0 * std::log2(seconds)));  // (a tempo that moves doesn't make all of it anew every frame)
  if (per == per_ && seconds == seconds_) return false;
  per_ = per, seconds_ = seconds;
  for (uint32_t r = 0; r < kRows; ++r) {
    // (dsp/source_analyzer.h: its two windows, 7.8 and 23.4 Hz a bin at 48 kHz, change over at 400 … 600 Hz)
    const float hz = dsp::sourceRowHz(static_cast<float>(r) + 0.5f), row = dsp::sourceRowHz(static_cast<float>(r) + 1.0f) - dsp::sourceRowHz(static_cast<float>(r));
    const float bin = (hz < 500.0f ? 7.8f : 23.4f) / row, oct = std::log2(hz);
    low_[r] = 1.0f - step(std::log2(400.0f), std::log2(600.0f), oct);
    high_[r] = step(std::log2(300.0f), std::log2(1200.0f), oct);
    across_[r] = std::max(40.0f / (bin * bin), 0.35f);
  }
  const double tenth = seconds / 0.0104;
  const double nearer = std::max(1.0, kNear / static_cast<double>(per));
  skirt_ = static_cast<float>(0.5 * tenth * tenth * nearer * nearer * nearer);
  kept_.resize(kKept * kRows), keptTints_.resize(kKept * kRows);
  made_.assign(kKept, Made{});
  return true;
}

void LandEase::forget(int64_t from, int64_t to) {
  for (Made& m : made_)
    if (m.slice >= 0 && (m.slice + 1) * per_ > from && std::max(m.slice * per_ - kReach, m.part.first) < to) m = {};
}

// A slice by itself, dB over the foot.
LandEase::Alone LandEase::alone(const PrintPicture& picture, int64_t n, const Part& part) {
  const auto at = static_cast<size_t>(n) % kKept;
  float* to = kept_.data() + at * kRows;
  uint32_t* const tints = keptTints_.data() + at * kRows;
  if (made_[at].slice == n && made_[at].part == part) return {to, tints};
  made_[at] = {n, part};

  const int per = static_cast<int>(per_), all = kReach + per;
  dB_.resize(static_cast<size_t>(all) * kRows);
  const auto column = [&](int c) { return dB_.data() + static_cast<size_t>(c) * kRows; };
  const auto over = [](Tints& of, uint32_t r, __m256 where, __m256 with) {
    _mm256_store_ps(reinterpret_cast<float*>(of.data() + r), _mm256_blendv_ps(tintsAt(of.data() + r), with, where));
  };
  alignas(32) Row most{}, noise{}, stands, flat, scratch;
  alignas(32) Tints tint{};
  colours_.assign(static_cast<size_t>(all), nullptr);
  for (int c = 0; c < all; ++c) {
    const int64_t of = n * per_ - kReach + c;
    const uint16_t* h = of >= std::max<int64_t>(part.first, 0) ? picture.heights(of) : nullptr;
    float* d = column(c);
    if (h == nullptr) {
      std::fill_n(d, kRows, 0.0f);
      continue;
    }
    colours_[static_cast<size_t>(c)] = picture.colours(of);
    eachEight([&](uint32_t r) {
      const __m256 v = _mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(h + r))));
      _mm256_storeu_ps(d + r, overFoot(picture.high(), foot_.data(), r, _mm256_mul_ps(v, _mm256_set1_ps(1.0f / 65535.0f))));
    });
  }
  // Its peaks, and what noise there is: the mean of the power, once the holes between two rows are gone, and of that in dB over more rows
  // (a tone, narrow as it is, hardly moves it).
  for (int c = kReach; c < kReach + per; ++c) {
    const float* d = column(c);
    const uint32_t* rgb = colours_[static_cast<size_t>(c)];
    eachEight([&](uint32_t r) {
      const __m256 v = _mm256_loadu_ps(d + r), had = _mm256_load_ps(most.data() + r);
      _mm256_store_ps(most.data() + r, _mm256_max_ps(had, v));
      if (rgb != nullptr) over(tint, r, _mm256_cmp_ps(v, had, _CMP_GT_OQ), tintsAt(rgb + r));
      _mm256_store_ps(noise.data() + r, _mm256_add_ps(_mm256_load_ps(noise.data() + r), fastExp2(_mm256_mul_ps(v, _mm256_set1_ps(1.0f / kDbPerOct)))));
    });
  }
  around(noise, 2, scratch);
  eachEight([&](uint32_t r) {
    const __m256 mean = _mm256_mul_ps(_mm256_load_ps(scratch.data() + r), _mm256_set1_ps(1.0f / static_cast<float>(per)));
    _mm256_store_ps(scratch.data() + r, _mm256_mul_ps(fastLog2(mean), _mm256_set1_ps(kDbPerOct)));
  });
  around(scratch, kNoise, noise);
  // How far a row stands out for a while, in the best of the windows that lie over the slice.
  stands.fill(-1e3f);
  const auto standing = [&](int a, int b, float share) {
    alignas(32) Row sum{};
    for (int c = a; c <= b; ++c) {
      const float* d = column(c);
      eachEight([&](uint32_t r) {
        const __m256 v = _mm256_max_ps(_mm256_loadu_ps(d + r), _mm256_sub_ps(_mm256_load_ps(noise.data() + r), _mm256_set1_ps(kHole)));
        _mm256_store_ps(sum.data() + r, _mm256_add_ps(_mm256_load_ps(sum.data() + r), v));
      });
    }
    around(sum, kAround, scratch);
    const __m256 one = _mm256_set1_ps(share / static_cast<float>(b - a + 1));
    eachEight([&](uint32_t r) {
      const __m256 up = _mm256_mul_ps(_mm256_sub_ps(_mm256_load_ps(sum.data() + r), _mm256_load_ps(scratch.data() + r)), one);
      _mm256_store_ps(stands.data() + r, _mm256_max_ps(_mm256_load_ps(stands.data() + r), up));
    });
  };
  const int by = std::max(kSpan, per / 4);
  for (int b = all - 1; b >= kReach; b -= by) standing(std::max(b - 2 * by, 0), b, 1.0f), standing(std::max(b - by, 0), b, kShort);
  eachEight([&](uint32_t r) {
    const __m256 zero = _mm256_setzero_ps(), full = _mm256_set1_ps(1.0f), m = _mm256_load_ps(most.data() + r), low = _mm256_load_ps(noise.data() + r);
    const __m256 up = _mm256_max_ps(_mm256_sub_ps(m, low), zero);
    const __m256 lasts = _mm256_mul_ps(_mm256_sub_ps(_mm256_load_ps(stands.data() + r), _mm256_set1_ps(kLasts)), _mm256_set1_ps(1.0f / kSure));
    const __m256 once = _mm256_mul_ps(_mm256_sub_ps(up, _mm256_set1_ps(kOnce)), _mm256_set1_ps(1.0f / 3.0f));
    const __m256 t = _mm256_min_ps(_mm256_max_ps(_mm256_max_ps(lasts, once), zero), full);
    const __m256 eased = _mm256_mul_ps(_mm256_mul_ps(t, t), _mm256_fnmadd_ps(_mm256_set1_ps(2.0f), t, _mm256_set1_ps(3.0f)));
    const __m256 keep = _mm256_fmadd_ps(up, eased, low);
    _mm256_store_ps(flat.data() + r, _mm256_fmadd_ps(_mm256_sub_ps(keep, m), _mm256_load_ps(high_.data() + r), m));
  });
  // The lows: how what was there before falls away.
  for (int c = 0; c < kReach; ++c) {
    const float less = skirt_ * static_cast<float>((kReach - c) * (kReach - c));
    const uint32_t* rgb = colours_[static_cast<size_t>(c)];
    if (less > 80.0f || rgb == nullptr) continue;
    const float* d = column(c);
    for (uint32_t r = 0; r < kRows && low_[r] > 0.0f; r += 8) {
      const __m256 v = _mm256_mul_ps(_mm256_sub_ps(_mm256_loadu_ps(d + r), _mm256_set1_ps(less)), _mm256_load_ps(low_.data() + r));
      const __m256 had = _mm256_load_ps(flat.data() + r);
      _mm256_store_ps(flat.data() + r, _mm256_max_ps(had, v));
      over(tint, r, _mm256_cmp_ps(v, had, _CMP_GT_OQ), tintsAt(rgb + r));
    }
  }
  const Padded<float> p(flat);
  const Padded<uint32_t> q(tint);
  eachEight([&](uint32_t r) {
    __m256 v = _mm256_load_ps(flat.data() + r), c = tintsAt(tint.data() + r);
    for (int j = 1; j <= kSkirt; ++j)
      for (const int o : {static_cast<int>(r) - j, static_cast<int>(r) + j}) {
        const __m256 beside = _mm256_fnmadd_ps(_mm256_load_ps(across_.data() + r), _mm256_set1_ps(static_cast<float>(j * j)), _mm256_loadu_ps(p.at(o)));
        // (what noise there is on average stands over its holes, too: they have the colour of the cell next to them)
        const __m256 none = _mm256_castsi256_ps(_mm256_cmpeq_epi32(_mm256_castps_si256(c), _mm256_setzero_si256()));
        c = _mm256_blendv_ps(c, tintsAt(q.at(o)), _mm256_or_ps(_mm256_cmp_ps(beside, v, _CMP_GT_OQ), none));
        v = _mm256_max_ps(v, beside);
      }
    _mm256_storeu_ps(to + r, v);
    _mm256_storeu_ps(reinterpret_cast<float*>(tints + r), c);
  });
  return {to, tints};
}

void LandEase::slice(const PrintPicture& picture, int64_t n, const Part& part, float* out) {
  const Part own = near(part, n, per_);
  const int64_t first = (own.first + per_ - 1) / per_;
  Alone s[kSlices + 1];
  for (int64_t j = 0; j <= kSlices; ++j) s[j] = alone(picture, std::max(n - j, std::min(first, n)), own);
  const __m256 rest = _mm256_set1_ps(0.4f), most = _mm256_set1_ps(0.6f), dip = _mm256_set1_ps(kDip);
  eachEight([&](uint32_t r) {
    __m256 x = _mm256_loadu_ps(s[kSlices].dB + r), c = tintsAt(s[kSlices].tints + r);
    for (int64_t j = kSlices - 1; j >= 0; --j) {
      const __m256 now = _mm256_loadu_ps(s[j].dB + r), old = _mm256_mul_ps(_mm256_sub_ps(x, dip), rest), here = _mm256_mul_ps(now, most);
      c = _mm256_blendv_ps(tintsAt(s[j].tints + r), c, _mm256_cmp_ps(old, here, _CMP_GT_OQ));  // (whose the larger part of it is)
      x = _mm256_max_ps(now, _mm256_add_ps(old, here));
    }
    _mm256_store_ps(reinterpret_cast<float*>(tints_.data() + r), c);
    _mm256_storeu_ps(out + r, heightOver(picture.high(), foot_.data(), r, x));
  });
}

}  // namespace pq::views::visualizer
