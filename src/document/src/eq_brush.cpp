// VS.5: the EQ brush: a stroke's mask, and the bells that play it (pq/document/eq_brush.h).
#include "pq/document/eq_brush.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <utility>

#include "pq/core/automation_curve.h"
#include "pq/document/edit_clips.h"
#include "pq/document/eq_eraser.h"
#include "pq/document/paint_eq.h"

namespace pq::doc {

namespace {

constexpr double kLn2 = std::numbers::ln2, kLn10 = std::numbers::ln10;
constexpr size_t kMostNew = 6, kMostBells = BrushFitJob::kMostUnder + kMostNew;  // a multiple of 4
constexpr size_t kMostBeside = 2;  // where the most there may be is about reached: what is still missing is no more than its rim
constexpr double kMinQ = 0.1, kMaxQ = 40.0, kMaxDb = 24.0;
constexpr double kDbPerLn = 10.0 / kLn10;      // 10 · log10(x) = kDbPerLn · ln(x)
constexpr double kPeakPerDb = kLn10 / 20.0;    // a bell's a = e^(kPeakPerDb · dB): |H|² = (y + a) / (y + 1 / a), a² at the peak
constexpr double kMinRamp = 0.15;
constexpr double kZeroPosition = 0.01 / 48.0;  // of a gain, from the middle: nothing that a fit would have to follow

double octaves() noexcept { return std::log2(BrushMask::kHighHz / BrushMask::kLowHz); }
double octOf(double hz) noexcept { return std::log2(std::clamp(hz, BrushMask::kLowHz, BrushMask::kHighHz) / BrushMask::kLowHz); }

// The share of its dB a dab has `x` radii away in time.
double fade(double x, double ramp) noexcept {
  if (x >= 1.0) return 0.0;
  const double y = (x - (1.0 - ramp)) / ramp;
  return y <= 0.0 ? 1.0 : 0.5 * (1.0 + std::cos(std::numbers::pi * y));
}

// Natural logarithm of 8 positive normal floats (Cephes logf, about 1 ulp).
inline __m256 ln8(__m256 x) noexcept {
  const __m256i bits = _mm256_castps_si256(x);
  // x = m · 2^e with m in [√½, √2)
  const __m256i shifted = _mm256_sub_epi32(bits, _mm256_set1_epi32(0x3F3504F3));
  const __m256 e = _mm256_cvtepi32_ps(_mm256_srai_epi32(shifted, 23));
  const __m256 m = _mm256_castsi256_ps(_mm256_sub_epi32(bits, _mm256_and_si256(shifted, _mm256_set1_epi32(static_cast<int>(0xFF800000u)))));
  const __m256 f = _mm256_sub_ps(m, _mm256_set1_ps(1.0f));
  __m256 p = _mm256_set1_ps(7.0376836292e-2f);
  for (const float c : {-1.1514610310e-1f, 1.1676998740e-1f, -1.2420140846e-1f, 1.4249322787e-1f, -1.6668057665e-1f, 2.0000714765e-1f,
                        -2.4999993993e-1f, 3.3333331174e-1f})
    p = _mm256_fmadd_ps(p, f, _mm256_set1_ps(c));
  const __m256 z = _mm256_mul_ps(f, f);
  __m256 y = _mm256_mul_ps(_mm256_mul_ps(p, f), z);
  y = _mm256_fmadd_ps(e, _mm256_set1_ps(-2.12194440e-4f), y);
  y = _mm256_fnmadd_ps(_mm256_set1_ps(0.5f), z, y);
  return _mm256_fmadd_ps(e, _mm256_set1_ps(0.693359375f), _mm256_add_ps(f, y));
}

// ---- the frequency control's position -----------------------------------------------------------------------------------
// X = its knob position · log2(2001) (paint_eq.h: f = 10 Hz · (2^X − 1)): octaves but for the lowest ones, and what a lane is
// straight in. V = ln Q, straight in Q's position.
constexpr double kMinX = 1.0;  // 10 Hz
double maxX() noexcept { return std::log2(BrushMask::kHighHz / kBandAxisHz + 1.0); }
double hzOfX(double x) noexcept { return kBandAxisHz * (std::exp2(x) - 1.0); }
double xOfOct(double oct) noexcept { return std::log2(BrushMask::kLowHz * std::exp2(oct) / kBandAxisHz + 1.0); }
double octPerX(double x) noexcept {
  const double p = std::exp2(x);
  return p / (p - 1.0);
}

// ---- turns ----------------------------------------------------------------------------------------------------------------
// The fit can stop and go on between any two of its small steps: what takes long asks after each whether its turn is over.
struct Turn {
  std::chrono::steady_clock::time_point until;
  bool endless = false;
  bool over() const noexcept { return !endless && std::chrono::steady_clock::now() >= until; }
};

// ---- lines over the slices ----------------------------------------------------------------------------------------------

struct Line {
  std::vector<int> at;     // slices, ascending
  std::vector<double> y;   // held before the first and after the last
  double value(double i) const noexcept {
    if (at.size() == 1 || i <= at.front()) return y.front();
    if (i >= at.back()) return y.back();
    const auto b = static_cast<size_t>(std::upper_bound(at.begin(), at.end(), i, [](double v, int a) { return v < a; }) - at.begin());
    const double w = (i - at[b - 1]) / (at[b] - at[b - 1]);
    return y[b - 1] + (y[b] - y[b - 1]) * w;
  }
};

// The line with the fewest points that stays within e of y: one value if there is one; else a point is added where it is
// furthest off until none is, each is moved to where it serves best, and what is not needed is taken out again. The values are
// the least squares' (weights 1 / e²). Sums over any stretch are the difference of two running sums, so trying a point
// elsewhere costs the same however long the stroke is.
class Fewest {
public:
  void start(std::vector<double> y, std::vector<double> e) {
    y_ = std::move(y), e_ = std::move(e);
    const size_t n = y_.size();
    sums_.assign(n + 1, {});
    double lo = -std::numeric_limits<double>::infinity(), hi = -lo;
    for (size_t i = 0; i < n; ++i) {
      const double w = 1.0 / (e_[i] * e_[i]), x = static_cast<double>(i);
      const Sums& s = sums_[i];
      sums_[i + 1] = {s.w + w, s.wx + w * x, s.wxx + w * x * x, s.wy + w * y_[i], s.wxy + w * x * y_[i]};
      lo = std::max(lo, y_[i] - e_[i]), hi = std::min(hi, y_[i] + e_[i]);
    }
    const double mean = sums_[n].wy / sums_[n].w;
    last_ = static_cast<int>(n) - 1;
    at_ = {0}, v_ = {mean};
    stage_ = Stage::Done;
    if (lo <= hi) v_[0] = std::clamp(mean, lo, hi);
    if (lo <= hi || last_ < 1) return;
    at_ = {0, last_}, v_ = {mean, mean};
    refit(0, 1);
    off_ = {offOf(0)};
    most_ = std::min(1200, last_ / 2 + 2);
    next_ = 1;
    stage_ = Stage::Add;
  }
  bool step(const Turn& turn) {
    while (stage_ != Stage::Done) {
      if (stage_ == Stage::Add) add();
      else takeOut();
      if (turn.over()) break;
    }
    return stage_ == Stage::Done;
  }
  Line take() { return {std::move(at_), std::move(v_)}; }

private:
  enum class Stage : uint8_t { Add, TakeOut, Done };
  struct Sums {
    double w = 0.0, wx = 0.0, wxx = 0.0, wy = 0.0, wxy = 0.0;
  };
  struct Part {  // Σ over a segment's slices with t = 0 … 1 along it: (1 − t)², t (1 − t), t², (1 − t) y, t y
    double ll, lr, rr, ly, ry;
  };
  struct Off {
    double worst = 0.0;
    int at = 0;
  };
  int points() const noexcept { return static_cast<int>(at_.size()); }
  static size_t z(int i) noexcept { return static_cast<size_t>(i); }

  Part part(int k) const noexcept {  // the slices after its first point up to its second; the first segment: from its first point
    const double a = at_[z(k)], len = at_[z(k + 1)] - a;
    const Sums &p = sums_[k == 0 ? 0 : z(at_[z(k)] + 1)], &q = sums_[z(at_[z(k + 1)] + 1)];
    const double w = q.w - p.w, wx = q.wx - p.wx, wy = q.wy - p.wy;
    const double t = (wx - a * w) / len, rr = std::max(0.0, ((q.wxx - p.wxx) - 2.0 * a * wx + a * a * w) / (len * len));
    const double ry = ((q.wxy - p.wxy) - a * wy) / len;
    return {std::max(0.0, w - 2.0 * t + rr), t - rr, rr, wy - ry, ry};
  }
  // The best values of the points j0 … j1, the ones beside them as they are. Returns what is left of the squares over the
  // segments they touch (but for a constant).
  double refit(int j0, int j1) {
    const int n = points(), k0 = std::max(0, j0 - 1), k1 = std::min(n - 2, j1), m = j1 - j0 + 1;
    d_.assign(z(m), 1e-9 * sums_.back().w), o_.assign(z(m), 0.0), b_.resize(z(m));
    for (int j = 0; j < m; ++j) b_[z(j)] = d_[z(j)] * v_[z(j0 + j)];  // (a point nothing asks for stays)
    parts_.resize(z(k1 - k0 + 1));
    for (int k = k0; k <= k1; ++k) {
      const Part& p = parts_[z(k - k0)] = part(k);
      const bool left = k >= j0, right = k + 1 <= j1;
      if (left) d_[z(k - j0)] += p.ll, b_[z(k - j0)] += p.ly - (right ? 0.0 : p.lr * v_[z(k + 1)]);
      if (right) d_[z(k + 1 - j0)] += p.rr, b_[z(k + 1 - j0)] += p.ry - (left ? 0.0 : p.lr * v_[z(k)]);
      if (left && right) o_[z(k - j0)] = p.lr;
    }
    for (int j = 1; j < m; ++j) {
      const double f = o_[z(j - 1)] / d_[z(j - 1)];
      d_[z(j)] -= f * o_[z(j - 1)];
      b_[z(j)] -= f * b_[z(j - 1)];
    }
    for (int j = m; j-- > 0;) v_[z(j0 + j)] = (b_[z(j)] - (j + 1 < m ? o_[z(j)] * v_[z(j0 + j + 1)] : 0.0)) / d_[z(j)];
    double left = 0.0;
    for (int k = k0; k <= k1; ++k) {
      const Part& p = parts_[z(k - k0)];
      const double l = v_[z(k)], r = v_[z(k + 1)];
      left += l * (p.ll * l + 2.0 * p.lr * r - 2.0 * p.ly) + r * (p.rr * r - 2.0 * p.ry);
    }
    return left;
  }
  // Where the line is furthest from y on segment k, in units of e.
  Off offOf(int k) const noexcept {
    Off out;
    const int a = at_[z(k)], b = at_[z(k + 1)];
    const double by = (v_[z(k + 1)] - v_[z(k)]) / (b - a);
    for (int i = a; i <= b; ++i)
      if (const double r = std::fabs(v_[z(k)] + by * (i - a) - y_[z(i)]) / e_[z(i)]; r > out.worst) out = {r, i};
    return out;
  }
  void lookAt(int k0, int k1) {
    for (int k = std::max(0, k0); k <= std::min(points() - 2, k1); ++k) off_[z(k)] = offOf(k);
  }
  // Point j to where the squares are least, its neighbours' values with it.
  void shift(int j) {
    const int j0 = j - 1, j1 = j + 1;
    std::array<double, 3> kept{};
    const auto keep = [&] { std::copy_n(v_.begin() + j0, 3, kept.begin()); };
    const auto back = [&] { std::copy_n(kept.begin(), 3, v_.begin() + j0); };
    double best = refit(j0, j1);
    keep();
    for (int by = std::max(1, (at_[z(j + 1)] - at_[z(j - 1)]) / 4); by >= 1; by /= 2)
      for (const int s : {-by, by}) {
        const int was = at_[z(j)], to = was + s;
        if (to <= at_[z(j - 1)] || to >= at_[z(j + 1)]) continue;
        at_[z(j)] = to;
        if (const double sum = refit(j0, j1); sum < best - 1e-9 * (std::fabs(best) + 1.0)) {
          best = sum;
          keep();
        } else {
          at_[z(j)] = was;
          back();
        }
      }
  }
  void add() {
    size_t worst = 0;
    for (size_t k = 1; k < off_.size(); ++k)
      if (off_[k].worst > off_[worst].worst) worst = k;
    const auto done = [&] { stage_ = Stage::TakeOut; };
    if (off_[worst].worst <= 1.0 || points() >= most_) return done();
    int k = static_cast<int>(worst), at = off_[worst].at;
    if (at == at_[z(k)] || at == at_[z(k + 1)]) {  // at a point itself: into the middle of its wider side
      if (at == at_[z(k)] && k > 0 && at_[z(k)] - at_[z(k - 1)] > at_[z(k + 1)] - at_[z(k)]) --k;
      else if (at == at_[z(k + 1)] && k + 2 < points() && at_[z(k + 2)] - at_[z(k + 1)] > at_[z(k + 1)] - at_[z(k)]) ++k;
      at = (at_[z(k)] + at_[z(k + 1)]) / 2;
    }
    if (at <= at_[z(k)] || at >= at_[z(k + 1)]) return done();  // (nothing between them)
    const double w = static_cast<double>(at - at_[z(k)]) / (at_[z(k + 1)] - at_[z(k)]), y = v_[z(k)] + (v_[z(k + 1)] - v_[z(k)]) * w;
    at_.insert(at_.begin() + k + 1, at);
    v_.insert(v_.begin() + k + 1, y);
    off_.insert(off_.begin() + k + 1, Off{});
    // The points around it follow; while there are few, all of them.
    const int n = points(), reach = n < 24 ? n : 2, j0 = std::max(1, k + 1 - reach), j1 = std::min(n - 2, k + 1 + reach);
    if (n < 24) (void)refit(0, n - 1);
    for (int j = j0; j <= j1; ++j) shift(j);
    if (n < 24) (void)refit(0, n - 1);
    lookAt(j0 - 2, j1 + 1);
  }
  void takeOut() {  // one point, if it can be spared
    if (next_ + 1 >= points()) {
      stage_ = Stage::Done;
      return;
    }
    const std::vector<int> at = at_;
    const std::vector<double> v = v_;
    at_.erase(at_.begin() + next_);
    v_.erase(v_.begin() + next_);
    const int j0 = std::max(0, next_ - 2), j1 = std::min(points() - 1, next_ + 1);
    (void)refit(j0, j1);
    for (int k = std::max(0, j0 - 1); k <= std::min(points() - 2, j1); ++k)
      if (offOf(k).worst > 1.0) {
        at_ = at, v_ = v;
        ++next_;
        return;
      }
  }

  std::vector<double> y_, e_, v_, d_, o_, b_;
  std::vector<int> at_;
  std::vector<Sums> sums_;
  std::vector<Part> parts_;
  std::vector<Off> off_;  // per segment
  int last_ = 0, most_ = 0, next_ = 1;
  Stage stage_ = Stage::Done;
};

// ---- symmetric positive definite systems whose rows reach back a different way ----------------------------------------------
// Four neighbouring rows are a block: they begin at the same column, their values in a column lie side by side, and they are
// worked out together.

class Skyline {
public:
  void shape(const std::vector<int>& first) {  // first[i] ≤ i: the first column row i has something in
    const size_t blocks = (first.size() + 3) / 4;
    first_.resize(blocks), start_.resize(blocks + 1);
    start_[0] = 0;
    for (size_t b = 0; b < blocks; ++b) {
      first_[b] = *std::min_element(first.begin() + static_cast<std::ptrdiff_t>(4 * b), first.begin() + static_cast<std::ptrdiff_t>(std::min(4 * b + 4, first.size())));
      start_[b + 1] = start_[b] + (4 * b + 4 - static_cast<size_t>(first_[b])) * 4;
    }
    a_.resize(start_.back()), l_.resize(start_.back());
    inverse_.resize(4 * blocks);
  }
  void clear() { std::fill(a_.begin(), a_.end(), 0.0); }
  int blocks() const noexcept { return static_cast<int>(first_.size()); }
  int width(int block) const noexcept { return 4 * block + 4 - first_[static_cast<size_t>(block)]; }
  double& at(int i, int j) noexcept {  // j ≤ i
    const auto b = static_cast<size_t>(i) / 4;
    return a_[start_[b] + static_cast<size_t>(j - first_[b]) * 4 + static_cast<size_t>(i) % 4];
  }
  // A block of the factor (the ones before are done), `diagonal` in place of the matrix's own, and b's values there forward (both
  // as long as there are rows in blocks). The matrix stays as it is. False: not positive definite.
  bool factor(int block, const std::vector<double>& diagonal, std::vector<double>& b) noexcept {
    const auto at = static_cast<size_t>(block);
    const int i = 4 * block, fi = first_[at];
    const double* a = a_.data() + start_[at];
    double* l = l_.data() + start_[at];
    for (int j = fi; j < i; ++j) {
      const auto c = static_cast<size_t>(j) / 4;
      const int from = std::max(fi, first_[c]);
      const double* p = l + (from - fi) * 4;                                                     // these four rows, …
      const double* q = l_.data() + start_[c] + static_cast<size_t>(j) % 4 + (from - first_[c]) * 4;  // … and row j
      __m256d s0 = _mm256_setzero_pd(), s1 = s0, s2 = s0, s3 = s0;
      int n = j - from;
      for (; n >= 4; n -= 4, p += 16, q += 16) {
        s0 = _mm256_fmadd_pd(_mm256_loadu_pd(p), _mm256_broadcast_sd(q), s0);
        s1 = _mm256_fmadd_pd(_mm256_loadu_pd(p + 4), _mm256_broadcast_sd(q + 4), s1);
        s2 = _mm256_fmadd_pd(_mm256_loadu_pd(p + 8), _mm256_broadcast_sd(q + 8), s2);
        s3 = _mm256_fmadd_pd(_mm256_loadu_pd(p + 12), _mm256_broadcast_sd(q + 12), s3);
      }
      if (n > 0) s0 = _mm256_fmadd_pd(_mm256_loadu_pd(p), _mm256_broadcast_sd(q), s0);
      if (n > 1) s1 = _mm256_fmadd_pd(_mm256_loadu_pd(p + 4), _mm256_broadcast_sd(q + 4), s1);
      if (n > 2) s2 = _mm256_fmadd_pd(_mm256_loadu_pd(p + 8), _mm256_broadcast_sd(q + 8), s2);
      const __m256d sum = _mm256_add_pd(_mm256_add_pd(s0, s1), _mm256_add_pd(s2, s3));
      _mm256_storeu_pd(l + (j - fi) * 4, _mm256_mul_pd(_mm256_sub_pd(_mm256_loadu_pd(a + (j - fi) * 4), sum), _mm256_broadcast_sd(&inverse_[static_cast<size_t>(j)])));
    }
    // The square on the diagonal.
    __m256d s[4] = {_mm256_setzero_pd(), _mm256_setzero_pd(), _mm256_setzero_pd(), _mm256_setzero_pd()}, f = s[0];
    for (int k = fi; k < i; ++k) {
      const double* p = l + (k - fi) * 4;
      const __m256d y = _mm256_loadu_pd(p);
      for (int c = 0; c < 4; ++c) s[c] = _mm256_fmadd_pd(y, _mm256_broadcast_sd(p + c), s[c]);
      f = _mm256_fmadd_pd(y, _mm256_broadcast_sd(&b[static_cast<size_t>(k)]), f);
    }
    alignas(32) double left[4][4], forward[4];
    const double* own = a + (i - fi) * 4;
    double* to = l + (i - fi) * 4;
    for (int c = 0; c < 4; ++c) _mm256_store_pd(left[c], _mm256_sub_pd(_mm256_loadu_pd(own + c * 4), s[c]));
    _mm256_store_pd(forward, f);
    for (int r = 0; r < 4; ++r) {
      const auto row = static_cast<size_t>(i + r);
      double d = left[r][r] - own[r * 4 + r] + diagonal[row], y = b[row] - forward[r];
      for (int c = 0; c < r; ++c) {
        double v = left[c][r];
        for (int k = 0; k < c; ++k) v -= to[k * 4 + r] * to[k * 4 + c];
        v *= inverse_[static_cast<size_t>(i + c)];
        to[c * 4 + r] = v;
        d -= v * v;
        y -= v * b[static_cast<size_t>(i + c)];
      }
      if (!(d > 0.0)) return false;
      to[r * 4 + r] = std::sqrt(d);
      inverse_[row] = 1.0 / to[r * 4 + r];
      b[row] = y * inverse_[row];
    }
    return true;
  }
  void back(std::vector<double>& b) const noexcept {
    for (int block = blocks(); block-- > 0;) {
      const auto at = static_cast<size_t>(block);
      const int i = 4 * block, fi = first_[at];
      const double *l = l_.data() + start_[at], *own = l + (i - fi) * 4;
      double x[4];
      for (int r = 3; r >= 0; --r) {
        double y = b[static_cast<size_t>(i + r)];
        for (int k = r + 1; k < 4; ++k) y -= own[r * 4 + k] * x[k];
        b[static_cast<size_t>(i + r)] = x[r] = y * inverse_[static_cast<size_t>(i + r)];
      }
      for (int k = fi; k < i; ++k, l += 4) b[static_cast<size_t>(k)] -= l[0] * x[0] + l[1] * x[1] + l[2] * x[2] + l[3] * x[3];
    }
  }

private:
  std::vector<int> first_;      // per block
  std::vector<size_t> start_;
  std::vector<double> a_, l_;
  std::vector<double> inverse_;  // 1 / the factor's diagonal
};

// ---- the paint as the fit sees it -----------------------------------------------------------------------------------------

struct Bell {
  Line x, v, g;        // the frequency (X), ln Q, dB (≥ 0)
  double sign = 1.0;   // −1: it does the opposite of what is painted now (a cut that a boost is painted over)
  int under = -1;      // the band that goes on in it (Canvas::under) …
  bool first = false, last = false;  // … and where: there it stays as it is
};
constexpr double kFromGiven = 4.0;  // what it costs to be off what it was where that is given (Canvas::nearGiven), against missing paint
struct Error {
  double worst = 0.0, sum = 0.0;  // dB; Σ (dB / the brush's)² over the picture, per half width and radius
  int at = 0;                     // the slice of the worst
};

// What a fit is of, slice by slice: the paint, and over others (BrushUnder) what they do there as well. It counts as positive in the
// direction of what is painted. Alone it has the mask's own slices and rows. Over others it begins a step of the mask earlier, ends
// one to four later (where there is no paint: brushWindow), further out where one of them ends a little beyond, and is as much finer
// as the others need.
class Canvas {
public:
  static constexpr int kFinest = 16, kMostSlices = 4096;  // times finer than the mask, but no more slices than this
  static constexpr double kLeastRow = 1.0 / 64.0, kPointsApart = 2.0;  // octaves; slices from one point of a lane to the next

  struct Under {
    BrushUnder is;
    std::vector<double> x, v, g;  // at every slice; dB as painted now
    bool alike = true;            // BrushBeside
    double peak = 0.0;            // dB, the most of them
  };

  // `erase`: BrushFitOptions::erase.
  Canvas(const BrushMask& mask, const BrushWindow& window, std::vector<BrushUnder> under, BrushRest rest = {}, std::vector<BrushBeside> beside = {}, bool dynamic = false, double erase = 0.0) : mask_(mask), rest_(std::move(rest)), dynamic_(dynamic), over_(!under.empty()), erase_(erase), sign_(mask.brush().db < 0.0 ? -1.0 : 1.0), slices_(mask.slices()), rows_(mask.rows()), step_(mask.step()), rowStep_(mask.rowStep()) {
    peak_ = std::fabs(mask.most());
    half_ = mask.brush().halfWidthOct();
    if (mask.empty()) return;
    if (erase_ > 0.0) {  // (nothing is painted: the way that most of what is there goes, and no more than that)
      double boosts = 0.0, cuts = 0.0;
      sign_ = 1.0;
      for (const BrushUnder& u : under) boosts = std::max(boosts, loudest(u));
      sign_ = -1.0;
      for (const BrushUnder& u : under) cuts = std::max(cuts, loudest(u));
      sign_ = boosts > cuts ? 1.0 : -1.0, peak_ = 0.1;  // (read() has the rest)
    }
    origin_ = mask.sliceTick(0);
    if (!rest_.empty() && !over_) over_ = rest_.within(mask.from(), mask.to());
    // (Strokes beside it matter where all of it together could be more than there may be.)
    double alike = peak_, all = peak_;
    for (const BrushUnder& u : under) alike += loudest(u), all += loudest(u);
    for (const BrushBeside& b : beside) (b.alike ? alike : all) += loudest(b.is), all += b.alike ? loudest(b.is) : 0.0;
    if (!beside.empty() && (alike > kMaxDb || all > most())) over_ = true;
    else beside.clear();
    if (!over_) return;
    window_ = window.steps > 0 ? window : brushWindow(mask);
    double apart = std::numeric_limits<double>::infinity(), narrow = erase_ > 0.0 ? apart : half_;
    for (BrushUnder& u : under) {
      apart = std::min(apart, quickest(u, window_));
      const double a = static_cast<double>(std::max(window_.from, u.from)), b = static_cast<double>(std::min(window_.to, u.to));
      const auto wide = [&](double tick) { narrow = std::min(narrow, bellHalfWidth(paintUnits(BandRole::Q, u.q.at(tick)))); };
      wide(a), wide(b);
      if (u.q.lane)
        for (const Breakpoint& p : u.q.lane->points)
          if (const auto t = static_cast<double>(p.tick); t > a && t < b) wide(t);
      under_.push_back({std::move(u), {}, {}, {}});
    }
    if (erase_ > 0.0 && std::isfinite(narrow)) half_ = narrow;  // (the bells it makes are like those that are there)
    for (BrushBeside& b : beside) beside_.push_back({std::move(b.is), {}, {}, {}, b.alike});
    const int finest = finestOf(window_.steps);
    while (finer_ < finest && apart < kPointsApart * step_ / finer_) finer_ *= 2;
    while (step_ > 0.0 && rowStep_ / (2 * rowsFiner_) >= kLeastRow && rowStep_ / rowsFiner_ > narrow / 4.0) rowsFiner_ *= 2;
    origin_ -= window_.before * step_;
    slices_ = window_.steps * finer_ + 1, rows_ = (rows_ - 1) * rowsFiner_ + 1;
    step_ /= finer_, rowStep_ /= rowsFiner_;
    for (std::vector<Under>* each : {&under_, &beside_})
      for (Under& u : *each) u.x.resize(z(slices_)), u.v.resize(z(slices_)), u.g.resize(z(slices_));
  }
  // The lanes of the others at every slice.
  bool read(const Turn& turn) {
    while (!(under_.empty() && beside_.empty()) && read_ < slices_) {
      for (const int to = std::min(slices_, read_ + 32); read_ < to; ++read_) {
        const double tick = std::clamp(sliceTick(read_), static_cast<double>(window_.from), static_cast<double>(window_.to));
        for (Under& u : under_) u.peak = std::max(u.peak, std::fabs(readAt(u, read_, tick))), peak_ = std::max(peak_, u.peak);
        for (Under& u : beside_) (void)readAt(u, read_, tick);
      }
      if (read_ < slices_ && turn.over()) return false;
    }
    return true;
  }

  bool over() const noexcept { return over_; }
  double erase() const noexcept { return erase_; }
  double halfWidth() const noexcept { return half_; }  // octaves: of the brush's bell; erasing: of the narrowest there
  double brushQ() const noexcept { return erase_ > 0.0 ? bellQ(half_) : mask_.brush().q(); }
  // Over others the gains are given at both ends: those of the bells that go on there, 0 of the rest. Not where the song begins.
  bool startsInSong() const noexcept { return origin_ >= 0.0; }
  // A bell that goes on beyond an end of this comes from what it was there, over the brush's fall-off (kFromGiven): 1 at the end, 0 past
  // that. Else another could do its work up to the end and leave it a leap there. And the gain it had.
  double nearGiven(const Bell& b, int i) const noexcept {
    const double fall = std::max(1.0, mask_.brush().ramp() * mask_.brush().radiusTicks / step_), out = std::max(b.first ? 1.0 - i / fall : 0.0, b.last ? 1.0 - (slices_ - 1 - i) / fall : 0.0);
    return out > 0.0 ? out * out : 0.0;
  }
  double was(const Bell& b, int i) const noexcept { return b.under < 0 ? 0.0 : std::max(0.0, b.sign * under_[z(b.under)].g[z(i)]); }
  const std::vector<Under>& under() const noexcept { return under_; }
  const std::vector<Under>& beside() const noexcept { return beside_; }  // (empty where they make no difference)
  bool dynamic() const noexcept { return dynamic_; }
  double most() const noexcept { return sign_ > 0.0 ? kMaxDb : kMostCutDb; }  // THE CEILING, as it is aimed at
  const BrushWindow& window() const noexcept { return window_; }
  const BrushMask& mask() const noexcept { return mask_; }
  double sign() const noexcept { return sign_; }
  // What earlier fits left at slice n, for rows · rowStride of it: added to `out`. False: nothing.
  bool rest(int n, int rowStride, std::span<float> out) const noexcept { return !rest_.empty() && rest_.add(sliceTick(n), rowStep_ * rowStride, sign_, out); }
  bool rests() const noexcept { return over_ && !rest_.empty(); }
  double peak() const noexcept { return peak_; }  // about the most there is, dB
  int slices() const noexcept { return slices_; }
  int rows() const noexcept { return rows_; }
  double step() const noexcept { return step_; }
  double rowStep() const noexcept { return rowStep_; }
  double sliceTick(int i) const noexcept { return origin_ + i * step_; }
  double maskSlice(int i) const noexcept { return static_cast<double>(i) / finer_ - window_.before; }  // over others: where slice i is in the mask
  int rowsFiner() const noexcept { return rowsFiner_; }

  // The mask has this many steps around its slices, a multiple of 4 or, when there are many, of the stride of the quickest fit's grid (so
  // every grid has its last slice).
  static int around(int slices) noexcept {
    const int by = std::max(4, kQuickest * coarse(slices + 1));
    return (slices + 1 + by - 1) / by * by;
  }
  static constexpr int kQuick = 128;  // moments a quick fit finds the bells by, up to twice as many (or half, a quarter: BrushFitOptions::quick)
  static constexpr int kQuickest = 4;
  static int coarse(int slices) noexcept {
    int stride = 1;
    while (slices / (2 * stride) >= kQuick) stride *= 2;
    return stride;
  }
  static int finestOf(int steps) noexcept {
    int k = 1;
    while (k < kFinest && 2 * k * steps <= kMostSlices) k *= 2;
    return k;
  }
  static BrushWindow windowOf(const BrushMask& mask, double lo, double hi) noexcept {
    const double step = mask.step(), first = mask.sliceTick(0), last = first + mask.slices() * step;
    const auto beyond = [&](double ticks) { return static_cast<int>(std::clamp(std::ceil(ticks / step), 0.0, 1.0 * BrushMask::kMaxSlices)); };
    BrushWindow out;
    out.before = 1 + beyond(first - step - lo);
    out.steps = around(mask.slices() + out.before - 1 + beyond(hi - last));
    const double from = first - out.before * step;
    out.from = std::max<Ticks>(0, static_cast<Ticks>(std::floor(from))), out.to = std::max<Ticks>(0, static_cast<Ticks>(std::ceil(from + out.steps * step)));
    return out;
  }

  // The shortest way within `w` from one point of its lanes to the next that makes a difference.
  static double quickest(const BrushUnder& u, const BrushWindow& w) noexcept {
    constexpr double kGain = 0.5 / 48.0, kElse = 0.01;  // positions: half a dB, a tenth of an octave
    double out = std::numeric_limits<double>::infinity();
    const Ticks from = std::max(w.from, u.from), to = std::min(w.to, u.to);
    for (const BrushUnder::Control* c : {&u.gain, &u.frequency, &u.q}) {
      if (!c->lane) continue;
      const std::vector<Breakpoint>& p = c->lane->points;
      const double least = c == &u.gain ? kGain : kElse;
      const auto first = std::upper_bound(p.begin(), p.end(), from, [](Ticks t, const Breakpoint& b) { return t < b.tick; }) - p.begin();
      for (auto i = static_cast<size_t>(std::max<std::ptrdiff_t>(first, 1)); i < p.size() && p[i - 1].tick < to; ++i)
        if (p[i].tick > p[i - 1].tick && std::fabs(static_cast<double>(p[i].value) - p[i - 1].value) > least) out = std::min(out, static_cast<double>(p[i].tick - p[i - 1].tick));
    }
    return out;
  }

private:
  static size_t z(int i) noexcept { return static_cast<size_t>(i); }
  double loudest(const BrushUnder& u) const noexcept {  // dB, anywhere, the way that is painted now
    double away = u.gain.lane && !u.gain.lane->points.empty() ? 0.0 : std::max(0.0, sign_ * (u.gain.position - 0.5));
    if (u.gain.lane)
      for (const Breakpoint& p : u.gain.lane->points) away = std::max(away, sign_ * (static_cast<double>(p.value) - 0.5));
    return 2.0 * kMaxDb * away;
  }
  double readAt(Under& u, int i, double tick) const noexcept {  // its gain there
    u.x[z(i)] = std::log2(paintUnits(BandRole::Frequency, u.is.frequency.at(tick)) / kBandAxisHz + 1.0);
    u.v[z(i)] = std::log(paintUnits(BandRole::Q, u.is.q.at(tick)));
    const double g = tick < static_cast<double>(u.is.from) || tick > static_cast<double>(u.is.to) ? 0.5 : u.is.gain.at(tick);
    return u.g[z(i)] = std::fabs(g - 0.5) <= kZeroPosition ? 0.0 : sign_ * paintUnits(BandRole::Gain, g);
  }

  const BrushMask& mask_;
  BrushRest rest_;
  std::vector<Under> under_, beside_;
  bool dynamic_ = false, over_ = false;
  double erase_ = 0.0, half_ = 0.1;
  BrushWindow window_;
  double sign_ = 1.0, peak_ = 0.0;
  int slices_ = 0, rows_ = 0, finer_ = 1, rowsFiner_ = 1, read_ = 0;
  double origin_ = 0.0, step_ = 1.0, rowStep_ = 0.1;
};

// dB at every stride-th slice and every rowStride-th row of the canvas. Rows are padded to eights: a bell is 0 dB there.
class Grid {
public:
  struct Rows {
    int lo = 0, hi = 0;  // multiples of 8
    bool empty() const noexcept { return lo >= hi; }
  };

  Grid(const Canvas& canvas, int stride, int rowStride) : canvas_(canvas), mask_(canvas.mask()), stride_(stride), rowStride_(rowStride) {
    slices_ = (canvas.slices() - 1) / stride + 1;
    rows_ = (canvas.rows() - 1) / rowStride + 1;
    pad_ = (rows_ + 7) & ~7;
    rowStep_ = canvas.rowStep() * rowStride;
    db_ = canvas.peak();
    half_ = canvas.halfWidth();
    perRadius_ = mask_.brush().radiusTicks / (canvas.step() * stride);
    cell_ = rowStep_ / half_ / perRadius_ / (db_ * db_);
    up_.resize(static_cast<size_t>(pad_), 1e6f);
    down_.resize(static_cast<size_t>(pad_), 0.0f);
    for (int r = 0; r < rows_; ++r) {
      up_[static_cast<size_t>(r)] = static_cast<float>(std::exp2(r * rowStep_));
      down_[static_cast<size_t>(r)] = static_cast<float>(std::exp2(-r * rowStep_));
    }
    window_.resize(static_cast<size_t>(slices_));
    target_.resize(static_cast<size_t>(slices_) * static_cast<size_t>(pad_));
    if (canvas.over()) painted_.resize(2 * static_cast<size_t>((mask_.rows() + 7) & ~7));
    if (!canvas.beside().empty()) beside_.resize(3 * static_cast<size_t>(pad_));
    if (canvas.rests()) kept_.resize(static_cast<size_t>(rows_)), own_.resize(static_cast<size_t>(rows_)), bell_.resize(static_cast<size_t>(pad_));
    if (canvas.erase() > 0.0) bell_.resize(static_cast<size_t>(pad_)), leaves_.resize(static_cast<size_t>(pad_));
  }
  bool read(const Turn& turn) {
    while (read_ < slices_) {
      for (const int to = std::min(slices_, read_ + 16); read_ < to; ++read_)
        window_[static_cast<size_t>(read_)] = paint(read_ * stride_, &target_[static_cast<size_t>(read_) * static_cast<size_t>(pad_)]);
      if (turn.over()) break;
    }
    return read_ == slices_;
  }

  int slices() const noexcept { return slices_; }
  int stride() const noexcept { return stride_; }
  bool givenAtStart() const noexcept { return canvas_.over() && canvas_.startsInSong(); }  // the gains there
  bool givenAtEnd() const noexcept { return canvas_.over(); }
  double nearGiven(const Bell& b, int i) const noexcept { return canvas_.nearGiven(b, i * stride_); }
  double was(const Bell& b, int i) const noexcept { return canvas_.was(b, i * stride_); }
  int rows() const noexcept { return rows_; }
  int pad() const noexcept { return pad_; }
  double rowStep() const noexcept { return rowStep_; }
  double halfWidth() const noexcept { return half_; }
  double brushDb() const noexcept { return db_; }
  double brushQ() const noexcept { return canvas_.brushQ(); }
  double perRadius() const noexcept { return perRadius_; }
  double cell() const noexcept { return cell_; }  // what one place adds to Error::sum
  Rows window(int i) const noexcept { return window_[static_cast<size_t>(i)]; }  // where there is paint
  const float* target(int i) const noexcept { return &target_[static_cast<size_t>(i) * static_cast<size_t>(pad_)]; }

  // The dB at slice n OF THE CANVAS (all rows of this grid), and where there are any.
  Rows paint(int n, float* out) noexcept {
    if (canvas_.over()) return both(n, out);
    const float* power = mask_.slice(n).data();
    const __m256 c = _mm256_set1_ps(static_cast<float>(kDbPerLn)), floor = _mm256_set1_ps(static_cast<float>(0.004 * db_));
    Rows w{pad_, 0};
    for (int r = 0; r < pad_; r += 8) {
      alignas(32) float in[8] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
      for (int k = 0; k < std::min(8, rows_ - r); ++k) in[k] = power[(r + k) * rowStride_];
      const __m256 y = _mm256_mul_ps(c, ln8(_mm256_load_ps(in)));
      _mm256_storeu_ps(out + r, y);
      if (_mm256_movemask_ps(_mm256_cmp_ps(y, floor, _CMP_GT_OQ)) != 0) w = {std::min(w.lo, r), r + 8};
    }
    return w.empty() ? Rows{} : w;
  }

  // What earlier fits left at the slice that was painted last and is none of this one's business, dB a row (empty: there is nothing).
  std::span<const float> kept() const noexcept { return kept_; }

  // The paint and what is under it. (All rows count: also where the two take each other away, or where nothing is any more.)
  Rows both(int n, float* out) noexcept {
    std::fill_n(out, pad_, 0.0f);
    const double at = canvas_.maskSlice(n);
    const int a = static_cast<int>(std::floor(at)), R = mask_.rows();
    const auto w = static_cast<float>(at - a);
    float* const db = painted_.data();
    const auto add = [&](int slice, float share) {
      if (slice < 0 || slice >= mask_.slices() || !(share > 0.0f)) return false;
      const float* power = mask_.slice(slice).data();
      const __m256 c = _mm256_set1_ps(share * static_cast<float>(kDbPerLn));
      for (int r = 0; r < R; r += 8) {  // (a slice of the mask is a multiple of 8 long)
        const __m256 y = _mm256_mul_ps(c, ln8(_mm256_loadu_ps(power + r)));
        _mm256_storeu_ps(db + r, _mm256_add_ps(_mm256_loadu_ps(db + r), y));
      }
      return true;
    };
    std::fill(painted_.begin(), painted_.end(), 0.0f);
    if (const bool one = add(a, 1.0f - w), two = add(a + 1, w); one || two) {
      const int finer = canvas_.rowsFiner();
      for (int r = 0; r < rows_; ++r) {
        const int row = r * rowStride_, i = row / finer;
        if (row % finer == 0) {
          out[r] = db[i];
          continue;
        }
        const float f = static_cast<float>(row % finer) / static_cast<float>(finer);
        const float p1 = db[i], p2 = db[i + 1], p0 = i > 0 ? db[i - 1] : 2.0f * p1 - p2, p3 = i + 2 < R ? db[i + 2] : 2.0f * p2 - p1;
        out[r] = p1 + 0.5f * f * (p2 - p0 + f * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + f * (3.0f * (p1 - p2) + p3 - p0)));
      }
    }
    const Rows all{0, pad_};
    // What earlier fits left is made good where this stroke is, from a tenth of its dB on: where it is painted, and where the bells are that are found
    // anew with it. (One at 12 kHz has no bells at 500 Hz, which would be moved and removed with it.) Elsewhere it stays what it is, for a
    // stroke that comes there (kept()).
    const bool rests = !kept_.empty() && (std::fill(kept_.begin(), kept_.end(), 0.0f), canvas_.rest(n, rowStride_, kept_));
    const auto reaches = [&](const float* what, double top) {
      const auto per = static_cast<float>(1.0 / (kOwn * top));
      for (size_t r = 0; r < own_.size(); ++r) own_[r] = std::max(own_[r], per * std::fabs(what[r]) - 1.0f);
    };
    if (rests) std::fill(own_.begin(), own_.end(), 0.0f), reaches(out, std::fabs(mask_.most()));
    const auto lay = [&](const Canvas::Under& u, double g, float* to) { bell<Slopes::None>(all, u.x[static_cast<size_t>(n)], u.v[static_cast<size_t>(n)], std::fabs(g), g < 0.0 ? 1.0 : -1.0, to); };
    if (canvas_.erase() > 0.0) {  // VS.41: `out` says how often the eraser went there; wanted is what it leaves of each bell
      for (size_t r = 0; r < leaves_.size(); ++r) leaves_[r] = static_cast<float>(eraserLeaves(static_cast<double>(out[r]), canvas_.erase()));
      std::fill_n(out, pad_, 0.0f);
      for (const Canvas::Under& u : canvas_.under()) {
        const double g = u.g[static_cast<size_t>(n)];
        if (g == 0.0) continue;
        std::fill(bell_.begin(), bell_.end(), 0.0f);
        lay(u, g, bell_.data());
        (void)eraseBell(bell_, leaves_);
        for (size_t r = 0; r < bell_.size(); ++r) out[r] += bell_[r];
      }
      return all;
    }
    // What stays beside it: of its kind, and of the other one (THE CEILING).
    float *const alike = beside_.data(), *const others = alike + pad_, *const was = others + pad_;
    const bool any = !canvas_.beside().empty();
    if (any) std::fill_n(alike, 2 * pad_, 0.0f);
    for (const Canvas::Under& u : canvas_.beside())
      if (const double g = u.g[static_cast<size_t>(n)]; g != 0.0) lay(u, g, u.alike ? alike : others);
    if (any) std::fill_n(was, pad_, 0.0f);
    for (const Canvas::Under& u : canvas_.under())
      if (const double g = u.g[static_cast<size_t>(n)]; g != 0.0) {
        lay(u, g, out);
        if (any) lay(u, g, was);
        if (rests) std::fill(bell_.begin(), bell_.end(), 0.0f), lay(u, g, bell_.data()), reaches(bell_.data(), std::max(u.peak, std::fabs(g)));
      }
    if (rests)
      for (size_t r = 0; r < own_.size(); ++r) {
        const float now = std::min(own_[r], 1.0f) * kept_[r];
        out[r] += now, kept_[r] -= now;
      }
    const __m256 most = _mm256_set1_ps(static_cast<float>(kMaxDb)), least = _mm256_set1_ps(static_cast<float>(-kMaxDb));
    const __m256 altogether = _mm256_set1_ps(static_cast<float>(canvas_.most())), none = _mm256_setzero_ps();
    for (int r = 0; r < pad_; r += 8) {
      __m256 hi = most;
      if (any) {  // (Beyond it already: the paint adds nothing. What was there stays.)
        const __m256 o = _mm256_loadu_ps(others + r), left = canvas_.dynamic() ? _mm256_max_ps(none, _mm256_sub_ps(altogether, o)) : _mm256_sub_ps(altogether, _mm256_max_ps(none, o));
        const __m256 room = _mm256_sub_ps(_mm256_min_ps(most, left), _mm256_loadu_ps(alike + r));
        hi = _mm256_min_ps(most, _mm256_max_ps(room, _mm256_loadu_ps(was + r)));
      }
      _mm256_storeu_ps(out + r, _mm256_max_ps(least, _mm256_min_ps(hi, _mm256_loadu_ps(out + r))));
    }
    return all;
  }

  // miss −= the bell (`sign` −1: +=); and what its dB change by with the dB, or with the frequency (per X) and ln Q too.
  enum class Slopes : uint8_t { None, Gain, All };
  template <Slopes kSlopes>
  void bell(Rows w, double x, double v, double g, double sign, float* miss, float* dg = nullptr, float* dx = nullptr, float* dv = nullptr) const noexcept {
    const double p = std::exp2(x), above = (p - 1.0) * (kBandAxisHz / BrushMask::kLowHz);  // hzOfX(x) in units of the lowest row
    const double peak = std::exp(kPeakPerDb * g), q2 = std::exp(2.0 * v);
    const auto all = [](double y) { return _mm256_set1_ps(static_cast<float>(y)); };
    const __m256 to = all(1.0 / above), from = all(above), q = all(q2), a = all(peak), ia = all(1.0 / peak), c = all(sign * kDbPerLn);
    const __m256 half = all(0.5 * sign), one = all(1.0), perX = all(-2.0 * kLn2 * (p / (p - 1.0)) * q2);
    for (int r = w.lo; r < w.hi; r += 8) {
      const __m256 s1 = _mm256_mul_ps(_mm256_loadu_ps(&up_[static_cast<size_t>(r)]), to);
      const __m256 s2 = _mm256_mul_ps(_mm256_loadu_ps(&down_[static_cast<size_t>(r)]), from);
      const __m256 s = _mm256_sub_ps(s1, s2);
      const __m256 y = _mm256_mul_ps(q, _mm256_mul_ps(s, s));
      const __m256 d = _mm256_div_ps(one, _mm256_add_ps(y, ia));
      _mm256_storeu_ps(miss + r, _mm256_fnmadd_ps(c, ln8(_mm256_mul_ps(_mm256_add_ps(y, a), d)), _mm256_loadu_ps(miss + r)));
      if constexpr (kSlopes != Slopes::None) {
        const __m256 n = _mm256_div_ps(one, _mm256_add_ps(y, a));
        _mm256_storeu_ps(dg + r, _mm256_mul_ps(half, _mm256_fmadd_ps(a, n, _mm256_mul_ps(ia, d))));
        if constexpr (kSlopes != Slopes::All) continue;
        const __m256 dy = _mm256_mul_ps(c, _mm256_sub_ps(n, d));
        _mm256_storeu_ps(dx + r, _mm256_mul_ps(_mm256_mul_ps(dy, perX), _mm256_mul_ps(s, _mm256_add_ps(s1, s2))));
        _mm256_storeu_ps(dv + r, _mm256_mul_ps(dy, _mm256_add_ps(y, y)));
      }
    }
  }
  // The paint at slice i without what `bells` do.
  Rows missing(const std::vector<Bell>& bells, int i, float* out) const noexcept {
    const Rows w = window(i);
    std::copy(target(i) + w.lo, target(i) + w.hi, out + w.lo);
    if (w.empty()) return w;
    for (const Bell& b : bells)
      if (const double g = b.g.value(i); g > 0.0) bell<Slopes::None>(w, b.x.value(i), b.v.value(i), g, b.sign, out);
    return w;
  }

private:
  const Canvas& canvas_;
  const BrushMask& mask_;
  static constexpr double kOwn = 0.1;        // of the most the paint, or a bell, gives: where it is (kept())
  std::vector<float> kept_, own_, bell_;     // … how much a row is that, 0 … 1; one bell
  std::vector<float> leaves_;                // … what an eraser leaves in each row
  std::vector<float> painted_, beside_;  // the mask's rows at a slice, dB; what is beside it there: of its kind, of the other, and what it is fitted over
  int stride_, rowStride_, slices_ = 0, rows_ = 0, pad_ = 0, read_ = 0;
  double rowStep_ = 0.0, db_ = 0.0, half_ = 0.0, perRadius_ = 0.0, cell_ = 0.0;
  std::vector<float> up_, down_;  // 2^±octave of each row
  std::vector<Rows> window_;
  std::vector<float> target_;
};

// m² (never so small that it is a denormal number: those are slow).
inline __m256 squareOf(__m256 m) noexcept {
  const __m256 a = _mm256_max_ps(_mm256_andnot_ps(_mm256_set1_ps(-0.0f), m), _mm256_set1_ps(1e-12f));
  return _mm256_mul_ps(a, a);
}
inline float sumOf(__m256 s) noexcept {
  const __m128 h = _mm_add_ps(_mm256_castps256_ps128(s), _mm256_extractf128_ps(s, 1));
  const __m128 q = _mm_add_ps(h, _mm_movehl_ps(h, h));
  return _mm_cvtss_f32(_mm_add_ss(q, _mm_movehdup_ps(q)));
}
inline float dot(const float* a, const float* b, Grid::Rows w) noexcept {
  __m256 s = _mm256_setzero_ps();
  for (int r = w.lo; r < w.hi; r += 8) s = _mm256_fmadd_ps(_mm256_loadu_ps(a + r), _mm256_loadu_ps(b + r), s);
  return sumOf(s);
}
// a · each of four rows of b, `apart` floats from one to the next.
inline void dots(const float* a, const float* b, size_t apart, Grid::Rows w, float* out) noexcept {
  __m256 s0 = _mm256_setzero_ps(), s1 = s0, s2 = s0, s3 = s0;
  const float *b1 = b + apart, *b2 = b1 + apart, *b3 = b2 + apart;
  for (int r = w.lo; r < w.hi; r += 8) {
    const __m256 y = _mm256_loadu_ps(a + r);
    s0 = _mm256_fmadd_ps(y, _mm256_loadu_ps(b + r), s0);
    s1 = _mm256_fmadd_ps(y, _mm256_loadu_ps(b1 + r), s1);
    s2 = _mm256_fmadd_ps(y, _mm256_loadu_ps(b2 + r), s2);
    s3 = _mm256_fmadd_ps(y, _mm256_loadu_ps(b3 + r), s3);
  }
  const __m256 t = _mm256_hadd_ps(_mm256_hadd_ps(s0, s1), _mm256_hadd_ps(s2, s3));
  _mm_storeu_ps(out, _mm_add_ps(_mm256_castps256_ps128(t), _mm256_extractf128_ps(t, 1)));
}

// ---- the bells that come closest: Gauss-Newton (damped) on every point of every line together --------------------------------
// What it makes small is Σ m² · (1 + stress · m²) over what is missing (m, dB): a little of the worst places as well as the whole.
// Moments far apart have next to nothing to do with each other: where a step went too far, only what acts there is held back
// for the next one.

class Solver {
public:
  struct Hold {
    double x = 0.0, v = 0.0, g = 0.0;  // how much a change over time costs
  };
  // From where `bells` are (they stay the caller's, and are the result).
  void start(const Grid& grid, std::vector<Bell>& bells, int rounds, const Hold& hold, double stress) {
    grid_ = &grid;
    stress_ = static_cast<float>(stress);
    rounds_ = rounds, round_ = 0;
    K_ = static_cast<int>(bells.size()), P_ = 3 * K_;
    lines_.resize(z(P_));
    bells_ = &bells;
    for (int k = 0; k < K_; ++k) lines_[z(3 * k)].line = &bells[z(k)].x, lines_[z(3 * k + 1)].line = &bells[z(k)].v, lines_[z(3 * k + 2)].line = &bells[z(k)].g;
    const double h = grid.halfWidth(), db = grid.brushDb();
    holds_ = {hold.x / (h * h), hold.v, hold.g / (db * db)};
    number();
    const auto pad = z(grid.pad());
    jac_.assign(z(P_ + 3) * pad, 0.0f), miss_.resize(pad), weight_.resize(pad), weighted_.resize(pad), at_.resize(z(P_)), taps_.resize(z(P_));
    stage_ = Stage::First;
    sweep();
  }
  bool step(const Turn& turn) {
    while (stage_ != Stage::Done) {
      switch (stage_) {
        case Stage::First:
          if (!pass<false>(turn)) return false;
          cost_ = ofPaint_ + regular(false);
          is_ = now_;
          was_ = isAt_;
          build();
          break;
        case Stage::Build:
          if (!pass<true>(turn)) return false;
          (void)regular(true);
          hold();
          break;
        case Stage::Factor:
          if (!factor(turn)) return false;
          break;
        case Stage::Cost:
          if (!pass<false>(turn)) return false;
          weigh(ofPaint_ + regular(false));
          break;
        case Stage::Done: break;
      }
      if (turn.over()) break;
    }
    return stage_ == Stage::Done;
  }
  const Error& error() const noexcept { return is_; }  // of the bells as they are, on the grid

private:
  enum class Stage : uint8_t { First, Build, Factor, Cost, Done };
  static constexpr double kNothing = 2e-3;   // of the cost
  struct Ref {
    Line* line = nullptr;
    std::vector<int> id;       // of each point: its place in the system
    std::vector<double> kept;  // its values before the step
  };
  struct Part {  // which points a line's value at a slice is made of: a · (1 − w) + b · w
    int a = 0, b = 0;
    double w = 0.0;
  };
  struct Tap {  // … as unknowns
    int id[2];
    double w[2];
    int n;
  };
  static size_t z(int i) noexcept { return static_cast<size_t>(i); }

  // The unknowns in the order they stop mattering: so a row of the system reaches back only over what lives as long.
  void number() {
    const int n = grid_->slices();
    std::vector<int> from(z(n + 2), 0);
    const auto until = [&](const Line& l, size_t j) { return j + 1 < l.at.size() ? l.at[j + 1] : n; };
    int N = 0;
    for (const Ref& r : lines_)
      for (size_t j = 0; j < r.line->at.size(); ++j) ++from[z(until(*r.line, j) + 1)], ++N;
    for (size_t i = 1; i < from.size(); ++i) from[i] += from[i - 1];
    for (Ref& r : lines_) {
      r.id.resize(r.line->at.size());
      for (size_t j = 0; j < r.id.size(); ++j) r.id[j] = from[z(until(*r.line, j))]++;
    }
    parts_.resize(z(n) * z(P_));
    for (int l = 0; l < P_; ++l) {
      const std::vector<int>& at = lines_[z(l)].line->at;
      const int m = static_cast<int>(at.size());
      for (int i = 0, k = 0; i < n; ++i) {
        while (k + 1 < m && i >= at[z(k + 1)]) ++k;
        parts_[z(i) * z(P_) + z(l)] = k + 1 < m && i > at[z(k)] ? Part{k, k + 1, static_cast<double>(i - at[z(k)]) / (at[z(k + 1)] - at[z(k)])} : Part{k, k, 0.0};
      }
    }
    std::vector<int> first(z(N));
    for (int i = 0; i < N; ++i) first[z(i)] = i;
    for (int i = 0; i < n; ++i) {
      const Part* p = &parts_[z(i) * z(P_)];
      int low = N;
      for (int l = 0; l < P_; ++l) low = std::min(low, lines_[z(l)].id[z(p[l].a)]);  // (a line's ids rise)
      for (int l = 0; l < P_; ++l)
        for (const int j : {p[l].a, p[l].b}) {
          int& f = first[z(lines_[z(l)].id[z(j)])];
          f = std::min(f, low);
        }
    }
    for (const Ref& r : lines_)
      for (size_t j = 1; j < r.id.size(); ++j) first[z(r.id[j])] = std::min(first[z(r.id[j])], r.id[j - 1]);
    matrix_.shape(first);
    const size_t rows = z(4 * matrix_.blocks());  // (up to three with nothing in them)
    N_ = N;
    b_.assign(rows, 0.0), diagonal_.assign(rows, 1.0), damped_.resize(rows);
    damp_.assign(rows, 1e-3);
    was_.assign(z(n), 0.0), isAt_.assign(z(n), 0.0);
  }

  // What holds the lines together over time; and a Q nothing asks for is the brush's.
  double regular(bool build) {
    const double v0 = std::log(grid_->brushQ());
    double cost = 0.0;
    for (size_t l = 0; l < lines_.size(); ++l) {
      const Ref& r = lines_[l];
      const Line& line = *r.line;
      for (size_t j = 1; j < line.at.size(); ++j) {
        const double w = holds_[l % 3] * grid_->perRadius() / (line.at[j] - line.at[j - 1]), d = line.y[j] - line.y[j - 1];
        cost += w * d * d;
        if (!build) continue;
        const int p = r.id[j - 1], q = r.id[j];
        matrix_.at(p, p) += w, matrix_.at(q, q) += w, matrix_.at(q, p) -= w;
        b_[z(p)] += w * d, b_[z(q)] -= w * d;
      }
      if (l % 3 == 2) {
        const Bell& bell = (*bells_)[l / 3];
        const double each = kFromGiven / (grid_->brushDb() * grid_->brushDb() * grid_->perRadius());
        for (size_t j = 0; j < line.at.size(); ++j) {
          const double w = each * grid_->nearGiven(bell, line.at[j]);
          if (w == 0.0) continue;
          const double d = grid_->was(bell, line.at[j]) - line.y[j];
          cost += w * d * d;
          if (build) matrix_.at(r.id[j], r.id[j]) += w, b_[z(r.id[j])] += w * d;
        }
      }
      if (l % 3 != 1) continue;
      for (size_t j = 0; j < line.at.size(); ++j) {
        constexpr double w = 1e-4;
        const double d = v0 - line.y[j];
        cost += w * d * d;
        if (build) matrix_.at(r.id[j], r.id[j]) += w, b_[z(r.id[j])] += w * d;
      }
    }
    return cost;
  }

  void sweep() noexcept { slice_ = 0, now_ = {}, ofPaint_ = 0.0; }
  // The error over all slices; with kBuild the system too.
  template <bool kBuild>
  bool pass(const Turn& turn) {
    const int n = grid_->slices();
    while (slice_ < n) {
      for (const int to = std::min(n, slice_ + 8); slice_ < to; ++slice_)
        if (!grid_->window(slice_).empty()) slice<kBuild>(slice_);
      if (slice_ < n && turn.over()) return false;
    }
    return true;
  }
  template <bool kBuild>
  void slice(int i) {
    const Grid::Rows w = grid_->window(i);
    const auto pad = z(grid_->pad());
    const Part* part = &parts_[z(i) * z(P_)];
    for (int l = 0; l < P_; ++l) {
      const std::vector<double>& y = lines_[z(l)].line->y;
      at_[z(l)] = y[z(part[l].a)] + (y[z(part[l].b)] - y[z(part[l].a)]) * part[l].w;
    }
    float* miss = miss_.data();
    std::copy(grid_->target(i) + w.lo, grid_->target(i) + w.hi, miss + w.lo);
    int lines[3 * kMostBells], n = 0;  // (a silent bell has no frequency and no Q to be better at)
    float* j = jac_.data();
    for (int k = 0; k < K_; ++k) {
      const double x = at_[z(3 * k)], v = at_[z(3 * k + 1)], g = at_[z(3 * k + 2)], sign = (*bells_)[z(k)].sign;
      if constexpr (kBuild) {
        if (g > 1e-3 * grid_->brushDb()) {
          grid_->bell<Grid::Slopes::All>(w, x, v, g, sign, miss, j + 2 * pad, j, j + pad);
          lines[n++] = 3 * k, lines[n++] = 3 * k + 1, lines[n++] = 3 * k + 2;
          j += 3 * pad;
        } else {
          grid_->bell<Grid::Slopes::Gain>(w, x, v, g, sign, miss, j);
          lines[n++] = 3 * k + 2;
          j += pad;
        }
      } else if (g > 0.0) {
        grid_->bell<Grid::Slopes::None>(w, x, v, g, sign, miss);
      }
    }
    const __m256 one = _mm256_set1_ps(1.0f), stress = _mm256_set1_ps(stress_);
    if constexpr (!kBuild) {
      __m256 sum = _mm256_setzero_ps(), more = sum, worst = sum;
      for (int r = w.lo; r < w.hi; r += 8) {
        const __m256 y = squareOf(_mm256_loadu_ps(miss + r));
        sum = _mm256_add_ps(sum, y);
        more = _mm256_fmadd_ps(y, _mm256_fmadd_ps(stress, y, one), more);
        worst = _mm256_max_ps(worst, y);
      }
      alignas(32) float f[8];
      _mm256_store_ps(f, worst);
      if (const double y = std::sqrt(static_cast<double>(*std::max_element(f, f + 8))); y > now_.worst) now_.worst = y, now_.at = i;
      now_.sum += static_cast<double>(sumOf(sum)) * grid_->cell();
      ofPaint_ += isAt_[z(i)] = static_cast<double>(sumOf(more)) * grid_->cell();
    } else {
      for (int s = 0; s < n; ++s) {
        const int l = lines[s];
        const Part& p = part[l];
        const std::vector<int>& id = lines_[z(l)].id;
        taps_[z(s)] = p.a == p.b ? Tap{{id[z(p.a)], 0}, {1.0, 0.0}, 1} : Tap{{id[z(p.a)], id[z(p.b)]}, {1.0 - p.w, p.w}, 2};
      }
      float* weight = weight_.data();
      for (int r = w.lo; r < w.hi; r += 8) _mm256_storeu_ps(weight + r, _mm256_fmadd_ps(_mm256_add_ps(stress, stress), squareOf(_mm256_loadu_ps(miss + r)), one));
      float* js = weighted_.data();
      for (int s = 0; s < n; ++s) {
        const float* own = jac_.data() + z(s) * pad;
        for (int r = w.lo; r < w.hi; r += 8) _mm256_storeu_ps(js + r, _mm256_mul_ps(_mm256_loadu_ps(own + r), _mm256_loadu_ps(weight + r)));
        const Tap& a = taps_[z(s)];
        const double grad = static_cast<double>(dot(js, miss, w)) * grid_->cell();
        for (int e = 0; e < a.n; ++e) b_[z(a.id[e])] += a.w[e] * grad;
        alignas(32) float h[3 * kMostBells];
        for (int t = 0; t <= s; t += 4) dots(js, jac_.data() + z(t) * pad, pad, w, h + t);
        for (int t = 0; t <= s; ++t) {
          const Tap& c = taps_[z(t)];
          const double y = static_cast<double>(h[t]) * grid_->cell();
          for (int e = 0; e < a.n; ++e)
            for (int f = 0; f < c.n; ++f)
              if (const int p = a.id[e], q = c.id[f]; s != t || f <= e) matrix_.at(std::max(p, q), std::min(p, q)) += y * a.w[e] * c.w[f];
        }
      }
    }
  }

  void build() {
    if (round_ == rounds_) {
      stage_ = Stage::Done;
      return;
    }
    matrix_.clear();
    std::fill(b_.begin(), b_.end(), 0.0);
    sweep();
    stage_ = Stage::Build;
  }
  // The system is there: what a step starts from.
  void hold() {
    for (int i = 0; i < N_; ++i) diagonal_[z(i)] = matrix_.at(i, i);
    for (size_t l = 0; l < lines_.size(); ++l) {
      Ref& r = lines_[l];
      r.kept = r.line->y;
      // Where a band goes on it stays as it is.
      const auto stay = [&](size_t j) { diagonal_[z(r.id[j])] = 1e12, b_[z(r.id[j])] = 0.0; };
      const Bell& bell = (*bells_)[l / 3];
      if (bell.first || (bell.last && r.id.size() == 1)) stay(0);
      if (bell.last) stay(r.id.size() - 1);
      if (l % 3 != 2) continue;
      if (grid_->givenAtStart()) stay(0);
      if (grid_->givenAtEnd()) stay(r.id.size() - 1);
      for (size_t j = 0; j < r.id.size(); ++j)  // a gain of 0 that would go below stays there
        if (r.kept[j] <= 0.0 && b_[z(r.id[j])] <= 0.0) diagonal_[z(r.id[j])] = 1e12, b_[z(r.id[j])] = 0.0;
    }
    tries_ = 0;
    again();
  }
  void again() {
    step_ = b_;
    for (size_t i = 0; i < damped_.size(); ++i) damped_[i] = diagonal_[i] * (1.0 + damp_[i]) + 1e-9;
    block_ = 0;
    stage_ = Stage::Factor;
  }
  bool factor(const Turn& turn) {
    while (block_ < matrix_.blocks()) {
      for (int work = 0; block_ < matrix_.blocks() && work < 1000; ++block_) {
        if (!matrix_.factor(block_, damped_, step_)) {
          for (double& d : damp_) d *= 10.0;
          refuse();
          return true;
        }
        work += 10 + matrix_.width(block_);
      }
      if (block_ < matrix_.blocks() && turn.over()) return false;
    }
    matrix_.back(step_);
    // What the step gains if the bells are as straight as it takes them to be: at the end that is next to nothing.
    double gain = 0.0;
    for (size_t i = 0; i < step_.size(); ++i) gain += step_[i] * b_[i];
    if (gain < kNothing * cost_) {
      if (tries_ > 0)
        for (Ref& r : lines_) r.line->y = r.kept;
      stage_ = Stage::Done;
      return true;
    }
    const double half = grid_->halfWidth(), db = grid_->brushDb();
    const double most[3] = {0.7 * half, 0.5, db};  // (the bells are not linear further away)
    const double lo[3] = {kMinX, std::log(kMinQ), 0.0}, hi[3] = {maxX(), std::log(kMaxQ), kMaxDb};
    for (size_t l = 0; l < lines_.size(); ++l) {
      const size_t kind = l % 3;
      const Ref& r = lines_[l];
      for (size_t j = 0; j < r.id.size(); ++j)
        r.line->y[j] = std::clamp(r.kept[j] + std::clamp(step_[z(r.id[j])], -most[kind], most[kind]), lo[kind], hi[kind]);
    }
    sweep();
    stage_ = Stage::Cost;
    return true;
  }
  void refuse() {
    if (++tries_ < 5) return again();
    for (Ref& r : lines_) r.line->y = r.kept;
    stage_ = Stage::Done;
  }
  void weigh(double next) {
    // What each unknown did to the moments it acts on.
    since_.resize(was_.size() + 1);
    since_[0] = 0.0;
    for (size_t i = 0; i < was_.size(); ++i) since_[i + 1] = since_[i] + isAt_[i] - was_[i];
    const bool refused = !(next < cost_);
    for (const Ref& r : lines_) {
      const std::vector<int>& at = r.line->at;
      for (size_t j = 0; j < at.size(); ++j) {
        const size_t from = j > 0 ? z(at[j - 1] + 1) : 0, to = j + 1 < at.size() ? z(at[j + 1]) : was_.size();
        double& d = damp_[z(r.id[j])];
        if (since_[to] > since_[from]) d = std::max(1e-3, d * 10.0);
        else if (!refused) d = std::max(1e-6, d * 0.2);
      }
    }
    if (refused) return refuse();
    was_ = isAt_;
    const double gained = cost_ - next;
    cost_ = next;
    is_ = now_;
    ++round_;
    if (gained < kNothing * next) stage_ = Stage::Done;
    else build();
  }

  const Grid* grid_ = nullptr;
  int K_ = 0, P_ = 0, rounds_ = 0, round_ = 0, tries_ = 0, slice_ = 0, block_ = 0, N_ = 0;
  double cost_ = 0.0;
  std::array<double, 3> holds_{};
  Error is_, now_;
  const std::vector<Bell>* bells_ = nullptr;
  std::vector<Ref> lines_;     // x, v, g of each bell
  std::vector<Part> parts_;    // slices × lines
  std::vector<Tap> taps_;
  Skyline matrix_;
  std::vector<double> b_, diagonal_, damp_, damped_, step_;  // per unknown
  std::vector<double> was_, isAt_, since_;                  // per slice: its part of the error, before and after a step
  std::vector<double> at_;
  std::vector<float> jac_, miss_, weight_, weighted_;
  float stress_ = 0.0f;
  double ofPaint_ = 0.0;
  Stage stage_ = Stage::Done;
};

// ---- a new bell -----------------------------------------------------------------------------------------------------------------
// Where the most is missing at every moment, moving no more than it must: the path r(i) with the largest
// Σ missing(i, r(i)) − kMove · |r(i) − r(i − 1)|, forward over the slices (what a row can be reached for from below and from
// above, one sweep each), then back along what was chosen.
class Seeder {
public:
  // `sign`: of what it looks for.
  void start(const Grid& grid, double sign) {
    grid_ = &grid;
    sign_ = static_cast<float>(sign);
    slice_ = 0;
    const auto cells = static_cast<size_t>(grid.slices()) * static_cast<size_t>(grid.rows());
    left_.resize(cells), from_.resize(cells);
    best_.assign(static_cast<size_t>(grid.rows()), 0.0f);
    miss_.resize(static_cast<size_t>(grid.pad()));
    sum_.resize(static_cast<size_t>(grid.rows()) + 1);
    reach_ = std::max(1, static_cast<int>(std::lround(0.5 * grid.halfWidth() / grid.rowStep())));
  }
  bool step(const std::vector<Bell>& bells, const Turn& turn) {
    while (slice_ < grid_->slices()) {
      for (const int to = std::min(grid_->slices(), slice_ + 8); slice_ < to; ++slice_) forward(bells, slice_);
      if (turn.over()) break;
    }
    return slice_ == grid_->slices();
  }
  // (`first`: nothing else is there yet)
  Bell take(bool first) const;

private:
  void forward(const std::vector<Bell>& bells, int i) {
    const auto R = static_cast<size_t>(grid_->rows());
    const auto row = static_cast<size_t>(i) * R;
    const Grid::Rows w = grid_->missing(bells, i, miss_.data());
    float* l = &left_[row];
    std::fill(l, l + R, 0.0f);
    for (int r = w.lo; r < std::min(w.hi, grid_->rows()); ++r) l[r] = std::max(0.0f, sign_ * miss_[static_cast<size_t>(r)]);
    if (i > 0) {
      const auto move = static_cast<float>(0.3 * grid_->rowStep() / grid_->halfWidth());
      uint16_t* f = &from_[row];
      for (size_t r = 0; r < R; ++r) f[r] = static_cast<uint16_t>(r);
      for (size_t r = 1; r < R; ++r)
        if (best_[r - 1] - move > best_[r]) best_[r] = best_[r - 1] - move, f[r] = f[r - 1];
      for (size_t r = R - 1; r-- > 0;)
        if (best_[r + 1] - move > best_[r]) best_[r] = best_[r + 1] - move, f[r] = f[r + 1];
    }
    if (w.empty()) return;
    sum_[0] = 0.0;
    for (size_t r = 0; r < R; ++r) sum_[r + 1] = sum_[r] + l[r];
    const int rows = grid_->rows();
    const double share = 1.0 / ((2 * reach_ + 1) * grid_->brushDb());
    for (int r = std::max(0, w.lo - reach_); r < std::min(rows, w.hi + reach_); ++r)
      best_[static_cast<size_t>(r)] += static_cast<float>((sum_[static_cast<size_t>(std::min(rows, r + reach_ + 1))] - sum_[static_cast<size_t>(std::max(0, r - reach_))]) * share);
  }

  const Grid* grid_ = nullptr;
  int slice_ = 0, reach_ = 1;
  float sign_ = 1.0f;
  std::vector<float> left_, best_, miss_;
  std::vector<uint16_t> from_;
  std::vector<double> sum_;
};

Bell Seeder::take(bool first) const {
  const int rows = grid_->rows(), n = grid_->slices();
  const auto R = static_cast<size_t>(rows);
  std::vector<int> path(static_cast<size_t>(n));
  auto on = static_cast<size_t>(std::max_element(best_.begin(), best_.end()) - best_.begin());
  for (int i = n; i-- > 0;) {
    path[static_cast<size_t>(i)] = static_cast<int>(on);
    if (i > 0) on = from_[static_cast<size_t>(i) * R + on];
  }
  Bell out;
  out.sign = static_cast<double>(sign_);
  const double least = grid_->halfWidth(), db = grid_->brushDb();
  double oct = 0.0, wide = least;
  int known = -1;
  for (int i = 0; i < n; ++i) {
    const float* l = &left_[static_cast<size_t>(i) * R];
    int r = path[static_cast<size_t>(i)];
    for (int k = 0; k < reach_; ++k) {  // onto the top beside it
      if (r + 1 < rows && l[r + 1] > l[r]) ++r;
      else if (r > 0 && l[r - 1] > l[r]) --r;
      else break;
    }
    const float top = l[r];
    const bool good = top > 0.02 * db;
    if (good) {
      int a = r, b = r;
      while (a > 0 && l[a - 1] > 0.5f * top) --a;
      while (b + 1 < rows && l[b + 1] > 0.5f * top) ++b;
      const auto edge = [&](int in, int beyond) {  // where it crosses the half, between the two rows
        const double p = l[in], q = l[beyond];
        return in + (beyond - in) * (p - 0.5 * top) / std::max(1e-9, p - q);
      };
      const bool cutLow = a == 0, cutHigh = b == rows - 1;
      const double lo = cutLow ? 0.0 : edge(a, a - 1), hi = cutHigh ? rows - 1.0 : edge(b, b + 1);
      double centre = 0.5 * (lo + hi), h = 0.5 * (hi - lo);
      if (cutLow != cutHigh) {  // half of it is outside the picture: its top is its middle, unless it is a broad one
        const double beside = cutLow ? hi - r : r - lo;
        if (beside < 1.5 * least / grid_->rowStep()) centre = r, h = beside;
      }
      oct = centre * grid_->rowStep();
      wide = std::max(least, h * grid_->rowStep());
    }
    out.x.at.push_back(i), out.v.at.push_back(i), out.g.at.push_back(i);
    out.x.y.push_back(std::clamp(xOfOct(oct), kMinX, maxX()));
    out.v.y.push_back(std::log(bellQ(wide)));
    out.g.y.push_back(first ? top : 0.7 * top);
    if (good && known < 0) {  // (what came before has no place yet: here)
      known = i;
      for (int j = 0; j < i; ++j) out.x.y[static_cast<size_t>(j)] = out.x.y.back(), out.v.y[static_cast<size_t>(j)] = out.v.y.back();
    }
  }
  return out;
}

}  // namespace

// ---- the brush --------------------------------------------------------------------------------------------------------------

double bellQ(double octs) noexcept { return std::clamp(0.5 / std::sinh(kLn2 * std::max(octs, 1e-4)), kMinQ, kMaxQ); }
double bellHalfWidth(double q) noexcept { return std::asinh(0.5 / std::clamp(q, kMinQ, kMaxQ)) / kLn2; }
double bellDb(double hz, double q, double db, double atHz) noexcept {
  const double s = atHz / hz - hz / atHz, y = q * q * s * s, a = std::exp(kPeakPerDb * db);
  return kDbPerLn * std::log((y + a) / (y + 1.0 / a));
}

double EqBrush::q() const noexcept { return bellQ(radiusOct * (1.0 - 0.5 * std::clamp(softness, 0.0, 1.0))); }
double EqBrush::halfWidthOct() const noexcept { return bellHalfWidth(q()); }
double EqBrush::ramp() const noexcept { return std::clamp(softness, kMinRamp, 1.0); }

// ---- the mask ---------------------------------------------------------------------------------------------------------------

BrushMask::BrushMask(const EqBrush& brush) : brush_(brush) {
  brush_.radiusTicks = std::max(1.0, brush.radiusTicks);
  brush_.db = std::clamp(brush.db, -kMaxDb, kMaxDb);
  step_ = std::max(1.0, brush_.radiusTicks * std::clamp(brush_.softness, 0.25, 1.0) / 16.0);
  rows_ = static_cast<int>(std::ceil(octaves() / std::clamp(brush_.area ? brush_.radiusOct * brush_.ramp() / 4.0 : brush_.halfWidthOct() / 4.0, 1.0 / 64.0, 0.1))) + 1;
  rowStep_ = octaves() / (rows_ - 1);
  q2_ = brush_.q() * brush_.q();
  limit(kMaxDb);
  pad_ = (rows_ + 7) & ~7;
  y_.resize(2 * static_cast<size_t>(pad_));
}

void BrushMask::cover(int64_t first, int64_t last) {
  if (count_ == 0) first_ = first, front_ = 0;
  const int64_t from = count_ == 0 ? first : std::min(first, first_), to = count_ == 0 ? last : std::max(last, first_ + count_ - 1);
  const int before = static_cast<int>(first_ - from), after = static_cast<int>(to + 1 - (first_ + count_));
  const auto R = static_cast<size_t>(pad_);
  if (before > front_) {  // room in front, as much again as there is
    const int more = before - front_ + count_ + 32;
    each([&](std::vector<float>& c) { c.insert(c.begin(), static_cast<size_t>(more) * R, 1.0f); });
    front_ += more;
  }
  const size_t need = static_cast<size_t>(front_ + count_ + after) * R;
  if (cells_.size() < need) each([size = std::max(need, cells_.size() + cells_.size() / 2)](std::vector<float>& c) { c.resize(size, 1.0f); });
  first_ = from;
  front_ -= before;
  count_ += before + after;
}

void BrushMask::coarsen() {
  const auto R = static_cast<size_t>(pad_);
  const int64_t first = first_ >= 0 ? (first_ + 1) / 2 : -((-first_) / 2);  // the even ones stay where they are
  int64_t n = first;
  each([&](std::vector<float>& c) {
    std::vector<float> next;
    for (n = first; 2 * n < first_ + count_; ++n) {
      const float* s = c.data() + static_cast<size_t>(2 * n - first_ + front_) * R;
      next.insert(next.end(), s, s + R);
    }
    c = std::move(next);
  });
  first_ = first;
  count_ = static_cast<int>(n - first);
  front_ = 0;
  step_ *= 2.0;
}

// A place is given what the brush's dB rose there since it last went away. `given` follows them: up at once, down only as far as a
// brush that is EqBrush::back radii larger all round would (its shape moved outwards by that much), so one that goes back a little and comes again
// has not risen, at a hard rim either; where it has gone, it is at 0.
void BrushMask::dab(double tick, double oct, Pen& pen) {
  const double radius = brush_.radiusTicks, ramp = brush_.ramp(), peak = std::fabs(brush_.db), kept = brush_.back;
  const auto firstOf = [&](double at) { return static_cast<int64_t>(std::floor((at - radius - origin_) / step_)) + 1; };
  const auto lastOf = [&](double at) { return static_cast<int64_t>(std::ceil((at + radius - origin_) / step_)) - 1; };
  while (count_ > 0 && std::max(lastOf(tick), first_ + count_ - 1) - std::min(firstOf(tick), first_) >= kMaxSlices) coarsen();
  const int64_t first = firstOf(tick), last = lastOf(tick);
  if (first > last) return;
  cover(first, last);
  const auto sliceOf = [&](std::vector<float>& c, int64_t n) { return c.data() + static_cast<size_t>(n - first_ + front_) * static_cast<size_t>(pad_); };
  const auto back = static_cast<int64_t>(std::ceil(kept * radius / step_));
  const int64_t near0 = std::max(first_, first - back), near1 = std::min(first_ + count_ - 1, last + back);
  for (int64_t n = std::max(first_, firstOf(pen.dabbed) - back); n <= std::min(first_ + count_ - 1, lastOf(pen.dabbed) + back); ++n)
    if (n < near0 || n > near1) std::fill_n(sliceOf(pen.given, n), pad_, 1.0f);
  pen.dabbed = tick;
  // Rows whose response is more than a trace: past |S − 1/S| = 45 / Q less than 1/1000 of the dB is left.
  const double reach = brush_.area ? (1.0 + kept) * brush_.radiusOct : std::asinh(22.5 / brush_.q()) / kLn2;
  const int lo = std::max(0, static_cast<int>((oct - reach) / rowStep_)) & ~7, hi = std::min(pad_, (static_cast<int>((oct + reach) / rowStep_) + 2 + 7) & ~7);
  float *y = y_.data(), *z = y + pad_;  // z: of the larger one
  double w = std::exp2(lo * rowStep_ - oct);
  const double by = std::exp2(rowStep_), wide = std::exp2(kept * brush_.radiusOct);
  for (int r = lo; r < hi; ++r, w *= by) {
    const double s = w - 1.0 / w, v = w < 1.0 ? std::min(1.0, w * wide) : std::max(1.0, w / wide), u = v - 1.0 / v;
    y[r] = static_cast<float>(q2_ * s * s), z[r] = static_cast<float>(q2_ * u * u);
  }
  if (brush_.area) {  // (so that a row gets the share of the dB it is to have; past the rim nothing)
    const auto of = [&](double x) {
      const double f = fade(x, ramp);
      return static_cast<float>(f > 1e-6 ? 1.0 / f - 1.0 : 1e12);
    };
    for (int r = lo; r < hi; ++r) {
      const double x = std::fabs(r * rowStep_ - oct) / brush_.radiusOct;
      y[r] = of(x), z[r] = of(std::max(0.0, x - kept));
    }
  }
  const auto all = [](double v) { return _mm256_set1_ps(static_cast<float>(v)); };
  const __m256 limit = all(limit_), kMore = _mm256_set1_ps(1.0001f);  // (kMore: 0.0004 dB)
  __m256 top = _mm256_set1_ps(peak_);
  int64_t rose0 = last + 1, rose1 = first - 1;  // where there is more paint than before
  for (int64_t n = near0; n <= near1; ++n) {
    const double x = std::fabs(origin_ + static_cast<double>(n) * step_ - tick) / radius;
    const double b = std::exp(kPeakPerDb * peak * fade(std::max(0.0, x - kept), ramp));
    const __m256 b1 = all(b), b2 = all(1.0 / b);
    float *c = sliceOf(cells_, n), *near = sliceOf(pen.given, n);
    if (n < first || n > last) {  // (beside it: it gives nothing)
      for (int r = lo; r < hi; r += 8) {
        const __m256 at = _mm256_loadu_ps(z + r);
        _mm256_storeu_ps(near + r, _mm256_min_ps(_mm256_loadu_ps(near + r), _mm256_div_ps(_mm256_add_ps(at, b1), _mm256_add_ps(at, b2))));
      }
      continue;
    }
    const double a = std::exp(kPeakPerDb * peak * fade(x, ramp));
    const __m256 a1 = all(a), a2 = all(1.0 / a);
    // What the other pens gave this place and still remember.
    std::array<const float*, kPens - 1> others{};
    size_t many = 0;
    for (Pen& p : pens_)
      if (&p != &pen && p.down && std::fabs(origin_ + static_cast<double>(n) * step_ - p.dabbed) < (1.0 + kept) * radius) others[many++] = sliceOf(p.given, n);
    int more = 0;
    for (int r = lo; r < hi; r += 8) {
      const __m256 at = _mm256_loadu_ps(y + r), at2 = _mm256_loadu_ps(z + r);
      const __m256 gives = _mm256_div_ps(_mm256_add_ps(at, a1), _mm256_add_ps(at, a2));
      const __m256 stays = _mm256_div_ps(_mm256_add_ps(at2, b1), _mm256_add_ps(at2, b2));
      const __m256 was = _mm256_min_ps(_mm256_loadu_ps(near + r), stays), now = _mm256_max_ps(was, gives), had = _mm256_loadu_ps(c + r);
      __m256 before = was;
      for (size_t i = 0; i < many; ++i) before = _mm256_max_ps(before, _mm256_loadu_ps(others[i] + r));
      const __m256 has = _mm256_min_ps(limit, _mm256_mul_ps(had, _mm256_div_ps(_mm256_max_ps(now, before), before)));
      _mm256_storeu_ps(near + r, now);
      _mm256_storeu_ps(c + r, has);
      top = _mm256_max_ps(top, has);
      more |= _mm256_movemask_ps(_mm256_cmp_ps(has, _mm256_mul_ps(had, kMore), _CMP_GT_OQ));
    }
    if (more != 0) rose0 = std::min(rose0, n), rose1 = n;
  }
  alignas(32) float tops[8];
  _mm256_store_ps(tops, top);
  peak_ = *std::max_element(tops, tops + 8);
  if (rose0 > rose1) return;
  // (Between two moments it is a line: up to the next one.)
  const double from = origin_ + static_cast<double>(rose0 - 1) * step_, to = origin_ + static_cast<double>(rose1 + 1) * step_;
  changed_ = changed_.from < changed_.to ? Range{std::min(changed_.from, from), std::max(changed_.to, to)} : Range{from, to};
}

double BrushMask::most() const noexcept { return std::copysign(kDbPerLn * std::log(static_cast<double>(peak_)), brush_.db); }

void BrushMask::moveTo(double tick, double hz, int which) {
  if (!std::isfinite(tick) || !std::isfinite(hz)) return;
  const double oct = octOf(hz);
  Pen& pen = pens_[static_cast<size_t>(which)];
  if (!pen.down) {
    if (count_ == 0) origin_ = lo_ = hi_ = tick;
    pen.given.assign(std::max(cells_.size(), size_t{1}), 1.0f);  // (nothing yet, or it was gone in between)
    pen.down = true;
    pen.dabbed = pen.tick = tick, pen.oct = oct;
    lo_ = std::min(lo_, tick), hi_ = std::max(hi_, tick);
    dab(tick, oct, pen);
    return;
  }
  if (tick == pen.tick && oct == pen.oct) return;
  // A dab wherever the way crosses a slice or a row: at each cell on it the brush stood exactly above or beside it.
  const double t0 = pen.tick, o0 = pen.oct, dt = tick - t0, dOct = oct - o0;
  std::vector<double> at;
  const auto crossings = [&](double a, double b) {  // a → b in units of the grid
    const double lo = std::min(a, b), hi = std::max(a, b);
    for (double n = std::floor(lo) + 1.0; n < hi; n += 1.0) at.push_back((n - a) / (b - a));
  };
  crossings((t0 - origin_) / step_, (tick - origin_) / step_);
  crossings(o0 / rowStep_, oct / rowStep_);
  at.push_back(1.0);
  std::sort(at.begin(), at.end());
  double done = 0.0;
  const double nothing = 1e-3 / std::max({1.0, std::fabs(dt) / step_, std::fabs(dOct) / rowStep_});
  for (const double s : at) {
    if (s - done < nothing && s < 1.0) continue;
    dab(t0 + s * dt, o0 + s * dOct, pen);
    done = s;
  }
  pen.tick = tick;
  pen.oct = oct;
  lo_ = std::min(lo_, tick);
  hi_ = std::max(hi_, tick);
}

double BrushMask::db(double tick, double hz) const noexcept {
  if (empty() || !(hz > 0.0)) return 0.0;
  const double s = (tick - origin_) / step_ - static_cast<double>(first_), r = std::clamp(octOf(hz) / rowStep_, 0.0, rows_ - 1.0);
  const double si = std::floor(s);
  const int r0 = std::min(static_cast<int>(r), rows_ - 2);
  const auto at = [&](double n) {
    if (n < 0.0 || n >= count_) return 0.0;
    const std::span<const float> c = slice(static_cast<int>(n));
    const double a = kDbPerLn * std::log(c[static_cast<size_t>(r0)]), b = kDbPerLn * std::log(c[static_cast<size_t>(r0 + 1)]);
    return a + (b - a) * (r - r0);
  };
  const double a = at(si), b = at(si + 1.0);
  return std::copysign(a + (b - a) * (s - si), brush_.db);
}

void BrushMask::column(double tick, std::span<float> out) const noexcept {
  const double s = (tick - origin_) / step_ - static_cast<double>(first_), si = std::floor(s);
  if (empty() || si < -1.0 || si >= count_) {
    std::fill(out.begin(), out.end(), 0.0f);
    return;
  }
  const float* a = si >= 0.0 ? slice(static_cast<int>(si)).data() : nullptr;
  const float* b = si + 1.0 < count_ ? slice(static_cast<int>(si) + 1).data() : nullptr;
  const auto w = static_cast<float>(s - si);
  const auto c = static_cast<float>(std::copysign(kDbPerLn, brush_.db));
  const double per = (rows_ - 1.0) / static_cast<double>(out.size());
  for (size_t i = 0; i < out.size(); ++i) {
    const double r = (static_cast<double>(i) + 0.5) * per;
    const int r0 = std::min(static_cast<int>(r), rows_ - 2);
    const auto v = static_cast<float>(r - r0);
    const auto of = [&](const float* p) { return p == nullptr ? 1.0f : p[r0] + (p[r0 + 1] - p[r0]) * v; };
    const float pa = of(a), pb = of(b);
    out[i] = pa + pb <= 2.0f ? 0.0f : c * (std::log(pa) * (1.0f - w) + std::log(pb) * w);
  }
}

BrushMask::Range BrushMask::takeChanged() noexcept { return std::exchange(changed_, Range{}); }

void BrushMask::limit(double db) noexcept { limit_ = std::exp(2.0 * kPeakPerDb * std::clamp(db, 0.0, kMaxDb)); }

// ---- what fits left over ---------------------------------------------------------------------------------------------------------

void BrushRest::put(std::shared_ptr<const Patch> p) {
  if (!p || p->slices < 2 || p->rows < 2) return;
  std::erase_if(patches_, [&](const auto& o) { return o->from >= p->from && o->to() <= p->to(); });
  patches_.push_back(std::move(p));
  size_t cells = 0;
  for (size_t i = patches_.size(); i-- > 0;)
    if ((cells += patches_[i]->db.size()) > kMostCells && i + 1 < patches_.size()) {
      patches_.erase(patches_.begin(), patches_.begin() + static_cast<std::ptrdiff_t>(i) + 1);
      break;
    }
}
bool BrushRest::within(double from, double to) const noexcept {
  return std::any_of(patches_.begin(), patches_.end(), [&](const auto& p) { return p->from < to && p->to() > from; });
}
bool BrushRest::add(double tick, double rowStep, double sign, std::span<float> rows) const noexcept {
  const auto it = std::find_if(patches_.rbegin(), patches_.rend(), [&](const auto& p) { return tick >= p->from && tick <= p->to(); });
  if (it == patches_.rend()) return false;
  const Patch& p = **it;
  const double at = std::min((tick - p.from) / p.step, p.slices - 1.0);
  const int i = std::min(static_cast<int>(at), p.slices - 2);
  const auto w = static_cast<float>(at - i), s = static_cast<float>(sign);
  const float *a = &p.db[static_cast<size_t>(i) * static_cast<size_t>(p.rows)], *b = a + p.rows;
  const double by = rowStep / p.rowStep;
  for (size_t r = 0; r < rows.size(); ++r) {
    const double row = std::min(static_cast<double>(r) * by, p.rows - 1.0);
    const int k = std::min(static_cast<int>(row), p.rows - 2);
    const auto f = static_cast<float>(row - k);
    rows[r] += s * ((a[k] + (a[k + 1] - a[k]) * f) * (1.0f - w) + (b[k] + (b[k + 1] - b[k]) * f) * w);
  }
  return true;
}

// ---- the lanes --------------------------------------------------------------------------------------------------------------

double BrushUnder::Control::at(double tick) const noexcept { return lane ? evalAutomation(std::span<const Breakpoint>(lane->points), tick, position) : position; }

BrushWindow brushWindow(const BrushMask& mask, Ticks from, Ticks to) noexcept { return mask.empty() ? BrushWindow{} : Canvas::windowOf(mask, static_cast<double>(from), static_cast<double>(to)); }
BrushWindow brushWindow(const BrushMask& mask) noexcept { return brushWindow(mask, std::numeric_limits<Ticks>::max(), 0); }
bool brushFollows(const BrushMask& mask, const BrushUnder& under) noexcept {
  return !mask.empty() && Canvas::quickest(under, brushWindow(mask)) * Canvas::finestOf(Canvas::around(mask.slices())) >= Canvas::kPointsApart * mask.step();
}

double BrushFit::db(double tick, double hz) const noexcept {
  double sum = 0.0;
  for (const BrushTrack& t : tracks) {
    if (t.gain.empty() || tick < static_cast<double>(t.gain.front().tick) || tick > static_cast<double>(t.gain.back().tick)) continue;
    const double g = paintUnits(BandRole::Gain, evalAutomation(std::span<const Breakpoint>(t.gain), tick, 0.5));
    if (g == 0.0) continue;
    sum += bellDb(paintUnits(BandRole::Frequency, evalAutomation(std::span<const Breakpoint>(t.frequency), tick)),
                  paintUnits(BandRole::Q, evalAutomation(std::span<const Breakpoint>(t.q), tick)), g, hz);
  }
  return sum;
}

// ---- the ceiling ------------------------------------------------------------------------------------------------------------

namespace {

// Moment by moment: where the tracks and those that stay are too much together, the place where it is the most, and there the least that has
// to be taken off, from each bell as it adds to it; again until there is none. Where there is too much boost the boosts give way: a cut that
// is fitted beside one, for its shape, does not become deeper by it. Only where none reaches (a cut over what somebody boosted beyond the
// ceiling came out a little weaker than it was) the cut does.
class Ceiling {
public:
  Ceiling(std::vector<BrushTrack*> tracks, std::vector<BrushBeside> stay, std::vector<BrushUnder> gone, bool dynamic, bool uncovers) : dynamic_(dynamic), uncovers_(uncovers), tracks_(std::move(tracks)), stay_(std::move(stay)), gone_(std::move(gone)) {
    std::erase_if(tracks_, [](const BrushTrack* t) { return t->gain.size() < 2; });
    if (tracks_.empty() && (uncovers_ || gone_.empty())) return;
    read();
    begin();
    done_ = false;
  }
  // … and for `strongest`: bells as they are.
  Ceiling(std::span<const BrushUnder> stroke, std::vector<BrushBeside> stay, bool dynamic) : dynamic_(dynamic), uncovers_(true), stay_(std::move(stay)), gone_(stroke.begin(), stroke.end()), scales_(true) {
    for (const BrushUnder& u : gone_) own_.push_back(voiceOf(u));
    voices();
  }

  bool step(const Turn& turn) {
    while (!done_) {
      if (at_ < ticks_.size()) {
        stretch();
        if (++at_ % 8 == 0 && turn.over()) return false;
        continue;
      }
      // (A round more looks between the points there are now.)
      if (!much_) {
        done_ = true;
        break;
      }
      lower();
      lowered_ = true;
      if (++round_ == kRounds) {
        done_ = true;
        break;
      }
      read();
      begin();
    }
    return true;
  }
  bool lowered() const noexcept { return lowered_; }
  double left() const noexcept { return left_; }  // dB beyond it that the tracks cannot take off

  double strongest(double factor) {
    const double sign = factor < 0.0 ? -1.0 : 1.0;
    double most = std::fabs(factor);
    least_ = sign > 0.0 ? std::min(1.0, most) : 0.0;  // (as strong as it is it may be)
    begin();
    for (; at_ < ticks_.size(); ++at_) {
      by_ = sign * most;
      const size_t before = seen_.size();
      stretch();
      for (size_t i = before; i < seen_.size(); ++i) most = std::min(most, seen_[i].most);
    }
    return sign * most;
  }

private:
  static constexpr int kRounds = 6;
  static constexpr double kAim = 0.4, kMuch = 0.25, kStill = 0.01;  // dB under the ceiling: where it is lowered to, and what is too much (between two
                                                                    // of the places that are looked at it may be a little more); what was there already, about
  static constexpr double kLeastInside = 0.02;                      // dB: a stroke goes on, and is not two
  static constexpr double kSame = 0.15;                             // dB, of all bells together: two moments that are one
  static constexpr double kNear = 1.0;                              // dB under the aim: where it is looked at closely
  static constexpr double kWorth = 0.03;                            // dB of a bell: another round
  static constexpr int kCoarse = 6, kFine = 24;                     // rows an octave
  static constexpr double kFar = 0.02;                              // what a bell's dB are where it is no use to change it
  static constexpr int kApart = 256;                                // moments looked at, of the whole stroke
  static constexpr double kThin = 0.02 / (2.0 * kMaxDb);

  struct Voice {  // a bell over the song, as positions
    std::span<const Breakpoint> frequency, q, gain;
    double frequency0 = 0.5, q0 = 0.5, gain0 = 0.5;
    double from = 0.0, to = 0.0;
    bool alike = true;
    double db(double tick) const noexcept {
      if (tick < from || tick > to) return 0.0;
      const double g = evalAutomation(gain, tick, gain0);
      return std::fabs(g - 0.5) <= kZeroPosition ? 0.0 : paintUnits(BandRole::Gain, g);
    }
  };
  struct Tone {
    double hz, q2, db;  // db > 0: the way that is looked at
    size_t voice;
    bool alike;
  };
  struct Moment {
    Ticks tick;
    double most;  // strongest(): the factor it allows
    std::array<bool, 2> looked;
  };
  static Voice voiceOf(const BrushUnder& u, bool alike = true) {
    const auto of = [](const BrushUnder::Control& c) { return c.lane ? std::span<const Breakpoint>(c.lane->points) : std::span<const Breakpoint>(); };
    return {of(u.frequency), of(u.q), of(u.gain), u.frequency.position, u.q.position, u.gain.position, static_cast<double>(u.from), static_cast<double>(u.to), alike};
  }
  void read() {
    own_.clear();
    for (const BrushTrack* t : tracks_)
      own_.push_back({t->frequency, t->q, t->gain, 0.5, 0.5, 0.5, static_cast<double>(t->gain.front().tick), static_cast<double>(t->gain.back().tick)});
    voices();
  }
  void voices() {
    stayed_.clear(), went_.clear();
    for (const BrushBeside& b : stay_) stayed_.push_back(voiceOf(b.is, b.alike));
    for (const BrushUnder& u : gone_) went_.push_back(voiceOf(u));
  }
  // The moments where a line has a corner, from the first of the tracks' to the last; and where those were that they are there instead of: one
  // that held others down may have nothing in its place.
  void begin() {
    double from = std::numeric_limits<double>::infinity(), to = 0.0;
    for (const Voice& v : own_) from = std::min(from, v.from), to = std::max(to, v.to);
    if (!uncovers_)
      for (const Voice& v : went_) from = std::min(from, v.from), to = std::max(to, v.to);
    ticks_.clear(), seen_.clear(), factors_.clear();
    at_ = 0, much_ = false;
    if (!(to > from)) return;
    const auto a = static_cast<Ticks>(from), b = static_cast<Ticks>(to);
    const auto add = [&](Ticks t) {
      if (t >= a && t <= b) ticks_.push_back(t);
    };
    add(a), add(b);
    for (const std::vector<Voice>* all : {&own_, &stayed_, &went_})
      for (const Voice& v : *all) {
        add(static_cast<Ticks>(v.from)), add(static_cast<Ticks>(v.to));
        const Ticks own = std::max(a, static_cast<Ticks>(v.from)), last = std::min(b, static_cast<Ticks>(v.to));
        for (const std::span<const Breakpoint>& line : {v.frequency, v.q, v.gain}) {
          const auto first = std::lower_bound(line.begin(), line.end(), own, [](const Breakpoint& p, Ticks t) { return p.tick < t; });
          for (auto p = first; p != line.end() && p->tick <= last; ++p) {
            add(p->tick);
            if (p != line.begin() && (p - 1)->tick == p->tick) add(p->tick - 1);  // (a jump: both sides of it)
          }
        }
      }
    std::sort(ticks_.begin(), ticks_.end());
    ticks_.erase(std::unique(ticks_.begin(), ticks_.end()), ticks_.end());
    apart_ = std::max(1.0, (to - from) / kApart);
    lookedAt_ = -1;
    next_ = 0;
  }
  // From the corner before to this one. (A line goes one way between two of them: at most it does what it does at one of its ends.)
  void stretch() {
    const Ticks tick = ticks_[at_];
    if (at_ > 0 && round_ > 0 && !changed(ticks_[at_ - 1], tick)) return;
    levels(tick, now_);
    if (at_ == 0) {
      moment(tick, beyond(now_, now_), now_);
      std::swap(was_, now_), wasAt_ = tick;
      return;
    }
    const Ticks from = ticks_[at_ - 1];
    if (wasAt_ != from) levels(from, was_);
    const std::array<bool, 2> which = beyond(was_, now_);
    if (which[0] || which[1]) {
      const auto parts = std::clamp<Ticks>(std::llround(std::ceil(static_cast<double>(tick - from) / apart_)), round_ > 0 ? 2 : 1, kApart);
      moment(from, which, was_);
      for (Ticks i = 1; i < parts; ++i)
        if (const Ticks t = from + (tick - from) * i / parts; t > from && t < tick) levels(t, then_), moment(t, which, then_);
    }
    moment(tick, which, now_);
    std::swap(was_, now_), wasAt_ = tick;
  }
  void levels(Ticks tick, std::vector<double>& out) const {
    out.clear();
    for (const std::vector<Voice>* all : {&own_, &stayed_, &went_})
      for (const Voice& v : *all) out.push_back(v.db(static_cast<double>(tick)));
  }
  // Whether the round before changed a line there.
  bool changed(Ticks a, Ticks b) {
    while (next_ < changed_.size() && changed_[next_].second <= a) ++next_;
    return next_ < changed_.size() && changed_[next_].first < b;
  }
  // Whether all the peaks there are in one place could be too much: as boosts, as cuts.
  std::array<bool, 2> beyond(const std::vector<double>& a, const std::vector<double>& b) const noexcept {
    std::array<bool, 2> out{};
    for (const int way : {0, 1}) {
      double sum = 0.0;
      bool own = false;
      const size_t stay = own_.size(), went = stay + stayed_.size();
      for (size_t i = 0; i < a.size(); ++i) {
        const double by = (way == 0 ? 1.0 : -1.0) * (i < stay ? by_ : 1.0);
        if (i < went) sum += std::max({0.0, by * a[i], by * b[i]});
        own = own || ((i < stay || (i >= went && !uncovers_)) && (a[i] != 0.0 || b[i] != 0.0));
      }
      out[static_cast<size_t>(way)] = own && sum > (way == 0 ? kMostBoostDb : kMostCutDb) - kAim;
    }
    return out;
  }
  void moment(Ticks tick, const std::array<bool, 2>& which, const std::vector<double>& does) {
    if (seen_.empty() || seen_.back().tick < tick) {
      const Moment before = seen_.empty() ? Moment{} : seen_.back();
      seen_.push_back({tick, std::numeric_limits<double>::infinity(), {}});
      if (!scales_) factors_.resize(factors_.size() + own_.size(), 1.0f);
      // Much the same as the one that was looked at last: what is right there is right here.
      if ((which[0] || which[1]) && lookedAt_ >= 0 && static_cast<double>(tick - lookedAt_) < 0.5 * apart_ && before.looked == which) {
        double off = 0.0;
        for (size_t i = 0; i < does.size(); ++i) off += std::fabs(does[i] - looked_[i]);
        if (off < kSame) {
          seen_.back() = {tick, before.most, which};
          if (!scales_) std::copy_n(factors_.end() - 2 * static_cast<std::ptrdiff_t>(own_.size()), own_.size(), factors_.end() - static_cast<std::ptrdiff_t>(own_.size()));
          return;
        }
      }
    }
    for (const int way : {0, 1})
      if (which[static_cast<size_t>(way)] && !std::exchange(seen_.back().looked[static_cast<size_t>(way)], true)) {
        lookedAt_ = tick, looked_ = does;
        look(way);
      }
  }
  // `at`: where their dB are in looked_.
  void tones(const std::vector<Voice>& voices, size_t at, double sign, std::vector<Tone>& out) const {
    out.clear();
    const auto tick = static_cast<double>(seen_.back().tick);
    for (size_t i = 0; i < voices.size(); ++i)
      if (const double db = sign * looked_[at + i]; db != 0.0) {
        const Voice& v = voices[i];
        const double q = std::clamp(paintUnits(BandRole::Q, evalAutomation(v.q, tick, v.q0)), kMinQ, kMaxQ);
        out.push_back({std::max(1.0, paintUnits(BandRole::Frequency, evalAutomation(v.frequency, tick, v.frequency0))), q * q, db, i, v.alike});
      }
  }
  // (No division: it is done for every bell in every row of every moment.)
  static double yOf(const Tone& t, double perT, double hz, double perHz) noexcept {
    const double s = hz * perT - t.hz * perHz;
    return t.q2 * s * s;
  }
  // The last of seen_: by how much its tracks have to be less.
  void look(int way) {
    const double sign = way == 0 ? 1.0 : -1.0, ceiling = way == 0 ? kMostBoostDb : kMostCutDb;
    tones(own_, 0, by_ < 0.0 ? -sign : sign, mine_);
    tones(stayed_, own_.size(), sign, others_), tones(went_, own_.size() + stayed_.size(), sign, before_);
    // Where to look: the middles of those that do it, half-way between neighbours, and evenly from the first to the last; and then closely where
    // that is near it.
    rows_.clear();
    for (const std::vector<Tone>* all : {&mine_, &others_})
      for (const Tone& t : *all)
        if (t.db > 0.0) rows_.push_back(t.hz);
    if (rows_.empty()) return;
    std::sort(rows_.begin(), rows_.end());
    const size_t middles = rows_.size();
    const double low = 0.7 * rows_.front(), high = 1.4 * rows_[middles - 1];
    for (size_t i = 0; i + 1 < middles; ++i) rows_.push_back(std::sqrt(rows_[i] * rows_[i + 1]));
    for (int i = 0; low * std::exp2(static_cast<double>(i) / kCoarse) <= high; ++i) rows_.push_back(low * std::exp2(static_cast<double>(i) / kCoarse));
    size_t R = rows_.size();
    // What those of one kind do together there: ratios of power, one after the other.
    const auto times = [&](const std::vector<Tone>& from, bool alike, std::vector<double>& to) {
      for (const Tone& t : from) {
        if (t.alike != alike) continue;
        const double a = std::exp(kPeakPerDb * t.db), ia = 1.0 / a, per = 1.0 / t.hz;
        for (size_t r = 0; r < R; ++r) {
          const double y = yOf(t, per, rows_[r], perRow_[r]);
          to[r] *= (y + a) / (y + ia);
        }
      }
    };
    // … and with the other kind, at the most there can be to hear.
    const auto heard = [&](double alike, double other) { return dynamic_ ? other * std::max(1.0, alike) : alike * std::max(1.0, other); };
    const auto K = mine_.size();
    peaks_.resize(K);
    const auto together = [&](double by) {
      std::fill(does_.begin(), does_.end(), 1.0);
      for (size_t k = 0; k < K; ++k) {
        const double a = std::exp(kPeakPerDb * std::clamp(by * mine_[k].db, -kMaxDb, kMaxDb)), ia = 1.0 / a, *const y = &ys_[k * R];
        peaks_[k] = a;
        for (size_t r = 0; r < R; ++r) does_[r] *= (y[r] + a) / (y[r] + ia);
      }
      for (size_t r = 0; r < R; ++r) does_[r] = heard(does_[r] * stays_[r], rests_[r]);
    };
    const double all = scales_ ? std::fabs(by_) : 1.0;
    const auto ratio = [](double db) { return std::exp(db / kDbPerLn); };
    const double aim = ratio(ceiling - kAim), much = ratio(ceiling - kMuch), still = ratio(kStill);
    const auto there = [&] {
      R = rows_.size();
      perRow_.resize(R);
      for (size_t r = 0; r < R; ++r) perRow_[r] = 1.0 / rows_[r];
      stays_.assign(R, 1.0), rests_.assign(R, 1.0), ys_.resize(K * R), does_.resize(R);
      times(others_, true, stays_), times(others_, false, rests_);
      for (size_t k = 0; k < K; ++k)
        for (size_t r = 0, i = k * R; r < R; ++r) ys_[i + r] = yOf(mine_[k], 1.0 / mine_[k].hz, rows_[r], perRow_[r]);
      together(all);
    };
    there();
    const double nearly = ratio(ceiling - kAim - kNear);
    size_t kept = 0;
    fine_.clear();
    for (size_t r = 0; r < R; ++r) {
      if (!(does_[r] > nearly)) continue;
      const int at = static_cast<int>(std::lround(kFine * std::log2(rows_[r] / low)));
      for (int i = at - kFine / kCoarse; i <= at + kFine / kCoarse; ++i) fine_.push_back(i);
      rows_[kept++] = rows_[r];
    }
    if (kept == 0) return;
    rows_.resize(kept);
    std::sort(fine_.begin(), fine_.end());
    fine_.erase(std::unique(fine_.begin(), fine_.end()), fine_.end());
    for (const int i : fine_) rows_.push_back(low * std::exp2(static_cast<double>(i) / kFine));
    there();
    if (std::all_of(does_.begin(), does_.end(), [&](double d) { return d <= aim; })) return;
    had_.assign(R, 1.0);
    times(before_, true, had_);
    for (size_t r = 0; r < R; ++r) had_[r] = std::max(heard(had_[r] * stays_[r], rests_[r]), uncovers_ ? heard(stays_[r], rests_[r]) : 0.0);
    const auto tooMuch = [&] {
      for (size_t r = 0; r < R; ++r)
        if (does_[r] > std::max(much, had_[r] * still)) return true;
      return false;
    };
    if (scales_) {
      if (!tooMuch()) return;
      double lo = least_, hi = all;
      for (int i = 0; i < 16; ++i) {
        const double mid = 0.5 * (lo + hi);
        together(mid);
        (tooMuch() ? hi : lo) = mid;
      }
      seen_.back().most = std::min(seen_.back().most, lo);
      return;
    }
    const bool isMuch = tooMuch();
    const auto leaves = [&](bool some) {
      for (size_t r = 0; some && r < R; ++r) left_ = std::max(left_, kDbPerLn * std::log(does_[r] / std::max(much, had_[r] * still)));
    };
    leaves(isMuch && round_ + 1 == kRounds);  // (what one place asks for another does not allow: it swings to and fro)
    // What a dB of a bell is there. (At 0 dB it is at its end.)
    const auto slopeOf = [&](size_t k, size_t r) {
      const double a = peaks_[k], y = ys_[k * R + r];
      return mine_[k].db != 0.0 ? 0.5 * (a / (y + a) + 1.0 / (a * y + 1.0)) : 0.0;
    };
    const auto reached = [&](size_t r, bool byBoost) {
      for (size_t k = 0; k < K; ++k)
        if ((mine_[k].db > 0.0 || !byBoost) && slopeOf(k, r) > kFar) return true;
      return false;
    };
    float* const factor = factors_.data() + (factors_.size() - own_.size());
    slope_.resize(K);
    for (int n = 0; n < 60; ++n) {
      double most = 1.0002;  // (a thousandth of a dB)
      size_t at = R;
      for (size_t r = 0; r < R; ++r)
        if (const double e = does_[r] / std::max(aim, had_[r]); e > most && reached(r, false)) most = e, at = r;
      if (at == R) break;
      const bool boosts = reached(at, true);
      double squares = 0.0;
      for (size_t k = 0; k < K; ++k) slope_[k] = mine_[k].db > 0.0 || !boosts ? slopeOf(k, at) : 0.0, squares += slope_[k] * slope_[k];
      const double less = kDbPerLn * std::log(most) / squares;
      for (size_t k = 0; k < K; ++k) mine_[k].db = std::max(mine_[k].db > 0.0 ? 0.0 : -kMaxDb, mine_[k].db - less * slope_[k]);
      together(1.0);
    }
    leaves(isMuch);
    const auto tick = static_cast<double>(seen_.back().tick);
    for (const Tone& t : mine_) {
      const Voice& v = own_[t.voice];
      const double was = sign * v.db(tick);
      if (const BrushTrack& track = *tracks_[t.voice]; (track.before && tick == v.from) || (track.after && tick == v.to)) continue;  // (it goes on there as it is)
      const double is = was > 0.0 ? std::max(std::min(was, kLeastInside), t.db) : t.db;
      if (is != was) factor[t.voice] = static_cast<float>(is / was);
      much_ = much_ || (isMuch && std::fabs(is - was) > kWorth);
    }
  }
  // The gains as the factors say: the segments that have a moment in them where they are less.
  void lower() {
    changed_.clear();
    for (size_t k = 0; k < tracks_.size(); ++k) {
      const auto factor = [&](size_t m) { return static_cast<double>(factors_[m * own_.size() + k]); };
      const std::vector<Breakpoint> old = tracks_[k]->gain;
      std::vector<Breakpoint> out;
      size_t m = 0;
      // (Those of a jump have one moment.)
      const auto by = [&](Ticks t) {
        const auto it = std::lower_bound(seen_.begin(), seen_.end(), t, [](const Moment& x, Ticks y) { return x.tick < y; });
        return it != seen_.end() && it->tick == t ? factor(static_cast<size_t>(it - seen_.begin())) : 1.0;
      };
      const auto less = [](double position, double f) { return static_cast<float>(std::clamp(0.5 + (position - 0.5) * f, 0.0, 1.0)); };
      for (size_t j = 0; j < old.size(); ++j) {
        Breakpoint p = old[j];
        p.value = less(p.value, by(p.tick));
        out.push_back(p);
        if (j + 1 == old.size() || old[j + 1].tick <= p.tick) continue;
        const Breakpoint& next = old[j + 1];
        while (m < seen_.size() && seen_[m].tick < p.tick) ++m;
        size_t end = m;
        bool touched = false;
        for (; end < seen_.size() && seen_[end].tick <= next.tick; ++end) touched = touched || factor(end) != 1.0;
        if (!touched) continue;
        changed_.push_back({p.tick, next.tick});
        // (Part of a curved segment is one of the same kind.)
        const auto curve = [&](Ticks a, Ticks b) { return static_cast<float>(static_cast<double>(old[j].curve) * static_cast<double>(b - a) / static_cast<double>(next.tick - old[j].tick)); };
        const std::array<Breakpoint, 2> was{old[j], next};
        line_.assign(1, p);
        for (size_t i = m; i < end; ++i)
          if (const Ticks t = seen_[i].tick; t > p.tick && t < next.tick) line_.push_back({t, less(evalAutomation(std::span<const Breakpoint>(was), static_cast<double>(t)), factor(i)), 0.0f, {}});
        line_.push_back({next.tick, less(next.value, by(next.tick)), 0.0f, {}});
        // Of these the fewest that still say so.
        for (size_t a = 0; a + 1 < line_.size();) {
          size_t b = a + 1;
          for (; b + 1 < line_.size() && b - a < 24; ++b) {
            const std::array<Breakpoint, 2> to{Breakpoint{line_[a].tick, line_[a].value, curve(line_[a].tick, line_[b + 1].tick), {}}, line_[b + 1]};
            bool same = true;
            for (size_t i = a + 1; same && i <= b; ++i) same = std::fabs(evalAutomation(std::span<const Breakpoint>(to), static_cast<double>(line_[i].tick)) - static_cast<double>(line_[i].value)) <= kThin;
            if (!same) break;
          }
          out.back().curve = curve(line_[a].tick, line_[b].tick);
          if (b + 1 < line_.size()) out.push_back(line_[b]);
          a = b;
        }
      }
      tracks_[k]->gain = std::move(out);
    }
    // (One after the other, for `changed`.)
    std::sort(changed_.begin(), changed_.end());
    size_t n = 0;
    for (const auto& c : changed_)
      if (n > 0 && c.first <= changed_[n - 1].second) changed_[n - 1].second = std::max(changed_[n - 1].second, c.second);
      else changed_[n++] = c;
    changed_.resize(n);
  }

  bool dynamic_ = false;
  bool uncovers_ = false;  // the stroke is moved or changed as a whole: what the others do where it is not any more stays as it is
  std::vector<BrushTrack*> tracks_;
  std::vector<BrushBeside> stay_;
  std::vector<BrushUnder> gone_;
  std::vector<Voice> own_, stayed_, went_;
  std::vector<Ticks> ticks_;  // the corners
  size_t at_ = 0;             // … how far they are looked at
  double apart_ = 1.0;
  std::vector<double> was_, now_, then_, looked_;  // dB of the tracks, of those that stay and of those that went: at the corner before, at this one, at a moment, where it was looked last
  Ticks wasAt_ = -1, lookedAt_ = -1;
  std::vector<Moment> seen_;
  std::vector<float> factors_;  // of each: every track's
  std::vector<Breakpoint> line_;
  std::vector<std::pair<Ticks, Ticks>> changed_;  // by the last lower(), in order
  size_t next_ = 0;
  std::vector<Tone> mine_, others_, before_;
  std::vector<double> rows_, perRow_, stays_, rests_, had_, ys_, does_, peaks_, slope_;
  std::vector<int> fine_;
  bool scales_ = false;            // strongest() …
  double by_ = 1.0, least_ = 0.0;  // … that many times the bells
  int round_ = 0;
  double left_ = 0.0;
  bool much_ = false, lowered_ = false, done_ = true;
};

}  // namespace

bool holdToCeiling(std::span<BrushTrack* const> tracks, std::span<const BrushBeside> stay, std::span<const BrushUnder> gone, bool dynamic) {
  Ceiling c({tracks.begin(), tracks.end()}, {stay.begin(), stay.end()}, {gone.begin(), gone.end()}, dynamic, true);
  (void)c.step({{}, true});
  return c.lowered();
}
double strongest(std::span<const BrushUnder> stroke, std::span<const BrushBeside> stay, bool dynamic, double factor) {
  if ((factor >= 0.0 && factor <= 1.0) || stroke.empty()) return factor;  // (no more than it was)
  return Ceiling(stroke, {stay.begin(), stay.end()}, dynamic).strongest(factor);
}

// ---- the fit ----------------------------------------------------------------------------------------------------------------

namespace {

// The samples a straight line between their neighbours gives as well (within `tolerance`) left out: never many in a row nor a
// way up or down, so a curve that goes through what is left goes through all of them.
std::vector<Breakpoint> sparse(std::span<const Breakpoint> s, double tolerance) {
  std::vector<Breakpoint> out{s.front()};
  for (size_t a = 0; a + 1 < s.size();) {
    const auto rise = [&](size_t i) { return static_cast<double>(s[i].value) - s[a].value; };
    const auto run = [&](size_t i) { return static_cast<double>(s[i].tick - s[a].tick); };
    double lo = -std::numeric_limits<double>::infinity(), hi = -lo;  // the slopes that pass everything skipped
    size_t b = a + 1;
    for (; b + 1 < s.size() && b + 1 - a <= 16; ++b) {
      lo = std::max(lo, (rise(b) - tolerance) / run(b)), hi = std::min(hi, (rise(b) + tolerance) / run(b));
      const double slope = rise(b + 1) / run(b + 1);
      if (slope < lo || slope > hi || std::fabs(rise(b + 1)) > 8.0 * tolerance) break;
    }
    out.push_back(s[b]);
    a = b;
  }
  return out;
}

}  // namespace

class BrushFitJob::Work {
public:
  Work(const BrushMask& mask, const BrushFitOptions& options, std::vector<BrushUnder> under, BrushRest rest, std::vector<BrushBeside> beside)
      : mask_(mask), options_(options), under_(under), beside_(beside), canvas_(mask, options.window, std::move(under), std::move(rest), std::move(beside), options.dynamic, options.erase), most_(std::min<size_t>(options.maxBands, options.quick > 0 ? kQuickNew : kMostNew)) {
    if (!canvas_.beside().empty()) most_ = std::min(most_, kMostBeside);
    out.boost = mask.brush().db > 0.0;
    if (mask.empty() || mask.brush().db == 0.0) return;
    out.window = canvas_.window();
    out.boost = canvas_.sign() > 0.0;
    double from = mask.from(), to = mask.to();
    // (Erasing paints nothing: where nothing was there is nothing after it.)
    if (options.erase > 0.0 && std::none_of(canvas_.under().begin(), canvas_.under().end(), [](const Canvas::Under& u) { return u.is.before || u.is.after; })) std::swap(from, to);
    for (const Canvas::Under& u : canvas_.under()) {
      if (u.is.before || u.is.after) ++most_;
      else from = std::min(from, static_cast<double>(u.is.from)), to = std::max(to, static_cast<double>(u.is.to));
    }
    out.from = std::max<Ticks>(0, std::llround(from));
    out.to = std::llround(to);
    if (canvas_.over()) out.from = std::max(out.from, out.window.from), out.to = std::min(out.to, out.window.to);
    if (out.to <= out.from) return;
    stage_ = Stage::Read;
  }

  bool step(const Turn& turn) {
    while (stage_ != Stage::Done && some(turn))
      if (turn.over()) break;
    return stage_ == Stage::Done;
  }
  BrushFit out;

private:
  enum class Stage : uint8_t { Read, Seed, Free, Thin, Few, Close, Gains, Lanes, Hold, Rest, Done };
  static constexpr int kLong = 1500;  // slices
  static constexpr int kMend = 2;
  static constexpr size_t kQuickNew = 3;
  static constexpr double kBandPrice = 0.3, kAllTheWhile = 1.0;  // of audible_; what is heard all the while, against the worst moment
  static constexpr double kNear = 0.8;  // of the limit (between the moments and rows of the grid it is a little further off)

  // One stage, or as much of it as the turn allows (false: it goes on there).
  bool some(const Turn& turn) {
    switch (stage_) {
      case Stage::Read:
        if (!grid_) {
          if (!canvas_.read(turn)) return false;
          measures();
          // Every second moment and row is enough to find the bells by; of a stroke longer than some ninety radii every fourth moment.
          const int n = canvas_.slices(), usual = n > kLong ? 4 : n > 16 ? 2 : 1;
          grid_.emplace(canvas_, options_.quick > 0 ? std::max(usual, std::min(options_.quick, Canvas::kQuickest) * Canvas::coarse(n - 1)) : usual, 2);
        }
        if (!grid_->read(turn)) return false;
        if (canvas_.over()) goOn();
        else another(1.0);
        break;
      case Stage::Seed:
        if (!seeder_.step(loose_, turn)) return false;
        loose_.push_back(seeder_.take(loose_.empty()));
        if (Line& g = loose_.back().g; canvas_.over()) {
          if (grid_->givenAtStart()) g.y.front() = 0.0;
          g.y.back() = 0.0;
        }
        solver_.start(*grid_, loose_, options_.quick > 0 ? 5 : 14, {0.002, 0.004, 0.0005}, 0.0);
        stage_ = Stage::Free;
        break;
      case Stage::Free:
        if (!solver_.step(turn) || !hear(turn)) return false;  // (without any bell: nothing to solve)
        weighFree();
        break;
      case Stage::Thin:
        if (!fewest_.step(turn)) return false;
        lineOf(trial_, line_) = fewest_.take();
        given(trial_[line_ / 2], line_);
        if (++line_ < 2 * trial_.size()) {
          thinLine();
        } else {
          solver_.start(*grid_, trial_, options_.quick > 0 ? 4 : 10, {1e-4, 1e-4, 1e-4}, 0.0);
          stage_ = Stage::Few;
        }
        break;
      case Stage::Few:
        if (!solver_.step(turn)) return false;
        weighFew();
        break;
      case Stage::Close:
        if (!closer_->read(turn)) return false;
        if (!closing_) {
          solver_.start(*closer_, best_, 3, {1e-4, 1e-4, 1e-4}, stress());
          closing_ = true;
        }
        if (!solver_.step(turn)) return false;
        // A point more where it is furthest off, a few times over; what does not help is not kept.
        if (closed_.empty() || solver_.error().worst < closedError_.worst) closed_ = best_, closedError_ = solver_.error();
        if (closedError_.worst > kNear * limit_ && mended_++ < kMend && mend(solver_.error().at)) {
          solver_.start(*closer_, best_, 3, {1e-4, 1e-4, 1e-4}, stress());
          break;
        }
        best_ = std::move(closed_);
        gains();
        break;
      case Stage::Gains:
        while (slice_ < canvas_.slices()) {
          for (int n = 0; n < 8 && slice_ < canvas_.slices(); ++n) {
            gainsAt(slice_);
            between(slice_ - every_, slice_);
            slice_ = slice_ + 1 < canvas_.slices() ? std::min(slice_ + every_, canvas_.slices() - 1) : canvas_.slices();
          }
          if (slice_ < canvas_.slices() && turn.over()) return false;
        }
        band_ = 0;
        samples();
        break;
      case Stage::Lanes: lanePart(); break;
      case Stage::Hold:
        if (!ceiling_->step(turn)) return false;
        out.overDb = ceiling_->left();
        ceiling_.reset();
        order();
        break;
      case Stage::Rest: return leave(turn);
      case Stage::Done: break;
    }
    return true;
  }

  // What counts is one pass of the brush: a place that was gone over once beside others that were many times is not lost. Or what a
  // cut and a boost left of each other, when that is less; but not a trace.
  void measures() {
    peak_ = canvas_.peak();
    const double pass = canvas_.erase() > 0.0 ? kErased : std::fabs(mask_.brush().db), one = std::clamp(peak_, 0.25 * pass, pass);
    limit_ = std::max({options_.toleranceDb, options_.tolerance * one, kBeside * peak_});
    // (Of a weak stroke audibleDb may be all there is, and of a thin one its average over a third of an octave (hear) is small: no part
    // of it is left out for that.)
    const double share = std::min(1.0, wholeBell(canvas_.brushQ(), one) / 0.8), whole = share * one;
    audible_ = std::max({std::min(options_.audibleDb, 0.4 * whole), options_.tolerance * whole, kBeside * share * peak_});
  }
  // The average of a whole bell over the third of an octave round it, of its peak: near 1 for a wide one.
  static double wholeBell(double q, double db) noexcept {
    constexpr int kSteps = 32;
    double sum = 0.0;
    for (int i = 0; i < kSteps; ++i) sum += bellDb(1.0, q, db, std::exp2((i + 0.5) / (6.0 * kSteps)));
    return sum / (kSteps * db);
  }

  // ---- how many bells, and where: all moments free (`loose_`), then on few points (`trial_`) ------------------------------------

  double stress() const noexcept { return 1.0 / (limit_ * limit_); }
  void another(double sign) {
    seeder_.start(*grid_, sign);
    stage_ = Stage::Seed;
  }
  // Over others: from the bells that go on, as they are. Erasing: from all of them.
  void goOn() {
    const int n = grid_->slices(), stride = grid_->stride();
    for (size_t k = 0; k < canvas_.under().size(); ++k) {
      const Canvas::Under& u = canvas_.under()[k];
      const bool goesOn = u.is.before || u.is.after;
      if (!goesOn && !(canvas_.erase() > 0.0)) continue;
      Bell& b = loose_.emplace_back();
      b.under = goesOn ? static_cast<int>(k) : -1, b.first = u.is.before, b.last = u.is.after;
      // (It is a cut or a boost, never both: edit_eq_brush.cpp goesOn. It may be 0 where the window begins or ends.)
      b.sign = *std::max_element(u.g.begin(), u.g.end(), [](double x, double y) { return std::fabs(x) < std::fabs(y); }) < 0.0 ? -1.0 : 1.0;
      for (int i = 0; i < n; ++i) {
        const auto at = static_cast<size_t>(i * stride);
        for (const auto& [line, y] : {std::pair{&b.x, u.x[at]}, std::pair{&b.v, u.v[at]}, std::pair{&b.g, std::max(0.0, b.sign * u.g[at])}}) line->at.push_back(i), line->y.push_back(y);
      }
    }
    if (!loose_.empty()) solver_.start(*grid_, loose_, options_.quick > 0 ? 5 : 14, {0.002, 0.004, 0.0005}, 0.0);
    stage_ = Stage::Free;
  }
  // The frequency or Q of a bell that goes on is given where it does.
  void given(Bell& b, size_t line) const {
    Line& l = line % 2 == 0 ? b.x : b.v;
    const Line& was = line % 2 == 0 ? loose_[line / 2].x : loose_[line / 2].v;
    if (b.last) l.y.back() = was.y.back();
    if (b.first) l.y.front() = was.y.front();
  }
  // What one hears of the difference: its average over a third of an octave where that is most (a peak or a dent between two
  // bells is narrower than that and is not heard).
  static int third(const Grid& grid) noexcept { return std::clamp(static_cast<int>(std::lround(1.0 / 3.0 / grid.rowStep())), 1, grid.rows()); }
  struct Heard {
    double less = 0.0, more = 0.0;  // ≤ 0 ≤
    double most() const noexcept { return more >= -less ? more : less; }
  };
  static Heard heardOf(const float* db, const Grid::Rows& w, int third) noexcept {
    double sum = 0.0;
    Heard out;
    for (int r = w.lo; r < w.hi; ++r) {
      sum += static_cast<double>(db[r]);
      if (r - w.lo >= third) sum -= static_cast<double>(db[r - third]);
      out = {std::min(out.less, sum), std::max(out.more, sum)};
    }
    return {out.less / third, out.more / third};
  }
  bool hear(const Turn& turn) {
    if (heardTo_ == 0) heard_ = often_ = 0.0;
    miss_.resize(static_cast<size_t>(grid_->pad()));
    while (heardTo_ < grid_->slices()) {
      for (const int to = std::min(grid_->slices(), heardTo_ + 8); heardTo_ < to; ++heardTo_) {
        const Grid::Rows w = grid_->missing(loose_, heardTo_, miss_.data());
        const double most = heardOf(miss_.data(), w, third(*grid_)).most(), much = std::fabs(most);
        if (much > heard_) heard_ = much, missing_ = most < 0.0 ? -1.0 : 1.0;
        often_ += std::max(0.0, much / audible_ - 1.0) / grid_->slices();
      }
      if (heardTo_ < grid_->slices() && turn.over()) return false;
    }
    heardTo_ = 0;
    return true;
  }
  // Which way the next bell goes, over others: where most is missing, if anything that one hears is to be there that way at all. Too much of
  // a cut is for its own bells to mend, not for a boost among them that nobody painted.
  double way() {
    if (!wanted_) {
      wanted_.emplace();
      for (int i = 0; i < grid_->slices(); ++i) {
        const Heard h = heardOf(grid_->target(i), grid_->window(i), third(*grid_));
        *wanted_ = {std::min(wanted_->less, h.less), std::max(wanted_->more, h.more)};
      }
    }
    const bool less = -wanted_->less > audible_, more = wanted_->more > audible_;
    return less == more ? missing_ : more ? 1.0 : -1.0;
  }
  // A band is worth it when it takes away something one hears: kBandPrice of what may stay, at the worst moment or all the while (a limb of
  // the stroke that is there now, though it is still wrong where the two meet).
  void weighFree() {
    const double cost = std::max(1.0, heard_ / audible_) + kAllTheWhile * often_ + kBandPrice * static_cast<double>(loose_.size());
    if (!weighed_ || cost < freeCost_) free_ = loose_, freeCost_ = cost, freeError_ = solver_.error();
    weighed_ = true;
    if (loose_.size() < most_ && 1.0 + kBandPrice * static_cast<double>(loose_.size() + 1) < freeCost_) return another(canvas_.over() ? way() : 1.0);
    loose_ = std::move(free_);
    if (loose_.empty()) return finish();  // (the paint took away what was there)
    looseError_ = freeError_;
    share_ = 0.10;
    thinAgain();
  }
  // Frequency and Q on as few points as they need: within `share_` of the brush's response.
  void thinAgain() {
    trial_ = loose_;
    line_ = 0;
    thinLine();
    stage_ = Stage::Thin;
  }
  static Line& lineOf(std::vector<Bell>& bells, size_t line) noexcept { return line % 2 == 0 ? bells[line / 2].x : bells[line / 2].v; }
  void thinLine() {
    const Bell& b = loose_[line_ / 2];
    const bool x = line_ % 2 == 0;
    std::vector<double> e(b.g.y.size());
    for (size_t i = 0; i < e.size(); ++i) {
      // What a shift by e does: at the steepest place about 0.7 · the gain · e / half width; a change of ln Q by e: 0.5 · the gain · e.
      const double loud = std::max(b.g.y[i] / peak_, 0.02);
      if ((i == 0 && b.first) || (i + 1 == e.size() && b.last)) {
        e[i] = 1e-3;
        continue;
      }
      e[i] = x ? share_ / 0.7 * bellHalfWidth(std::exp(b.v.y[i])) / octPerX(b.x.y[i]) / loud : share_ / 0.5 / loud;
    }
    fewest_.start(x ? b.x.y : b.v.y, std::move(e));
  }
  void weighFew() {
    const Error e = solver_.error();
    // More points where they are worth it, or where they make it good enough.
    if (kept_.empty() || e.worst < 0.8 * keptError_.worst || e.sum < 0.6 * keptError_.sum || (e.worst <= kNear * limit_ && keptError_.worst > kNear * limit_)) kept_ = std::move(trial_), keptError_ = e;
    share_ *= 0.5;
    if (e.worst > std::max(kNear * limit_, 1.1 * looseError_.worst) && share_ > (options_.quick > 0 ? 0.03 : 0.01)) return thinAgain();
    best_ = std::move(kept_);
    closer();
  }

  // ---- the bells found, once more on twice the moments (most often the mask itself) and every row --------------------------------

  void closer() {
    if (grid_->stride() < 2 || options_.quick > 0) return gains();
    closer_.emplace(canvas_, grid_->stride() / 2, 1);
    const int k = grid_->stride() / closer_->stride();
    for (Bell& b : best_) {
      for (Line* l : {&b.x, &b.v})
        for (int& a : l->at) a *= k;
      const Line g = std::move(b.g);
      b.g = {};
      for (int i = 0; i < closer_->slices(); ++i) b.g.at.push_back(i), b.g.y.push_back(g.value(static_cast<double>(i) / k));
    }
    stage_ = Stage::Close;
  }

  // A point more at slice i for the bells that sound there, or beside it (a bell that goes from one place to another within a
  // moment). False: they all have them.
  bool mend(int i) { return mendAt(i) || int{mendAt(std::max(i - 1, 0))} + int{mendAt(std::min(i + 1, closer_->slices() - 1))} > 0; }
  bool mendAt(int i) {
    bool any = false;
    for (Bell& b : best_) {
      if (b.g.value(i) < 0.05 * peak_) continue;
      for (Line* l : {&b.x, &b.v}) {
        const auto next = std::lower_bound(l->at.begin(), l->at.end(), i);
        if (next != l->at.end() && *next == i) continue;
        const double y = l->value(i);
        l->y.insert(l->y.begin() + (next - l->at.begin()), y);
        l->at.insert(next, i);
        any = true;
      }
    }
    return any;
  }

  // ---- the gains at every slice of the canvas, the bells standing where they are now --------------------------------------------
  // (quick: at some of them, straight lines between)

  void between(int a, int b) {
    if (every_ < 2 || b == 0) return;
    a = b % every_ == 0 ? a : b / every_ * every_;  // (the last one may be nearer)
    for (std::vector<double>& g : gains_)
      for (int i = a + 1; i < b; ++i) g[static_cast<size_t>(i)] = std::lerp(g[static_cast<size_t>(a)], g[static_cast<size_t>(b)], static_cast<double>(i - a) / (b - a));
  }

  void gains() {
    if (const int stride = closer_ ? closer_->stride() : grid_->stride(); stride > 1)
      for (Bell& b : best_)
        for (Line* l : {&b.x, &b.v, &b.g})
          for (int& a : l->at) a *= stride;
    gains_.assign(best_.size(), std::vector<double>(static_cast<size_t>(canvas_.slices()), 0.0));
    const auto pad = static_cast<size_t>(grid_->pad());
    paint_.resize(pad), miss_.resize(pad), slopes_.resize(pad * best_.size());
    between_ = bellDb(1.0, canvas_.brushQ(), peak_, std::exp2(0.5 * grid_->rowStep())) / peak_;
    slice_ = 0;
    every_ = options_.quick > 0 ? every() : 1;
    stage_ = Stage::Gains;
  }
  void gainsAt(int i) {
    const Grid::Rows w = grid_->paint(i, paint_.data());
    if (w.empty()) return;
    const size_t K = best_.size(), pad = static_cast<size_t>(grid_->pad());
    if ((i == 0 && grid_->givenAtStart()) || (i + 1 == canvas_.slices() && grid_->givenAtEnd())) {
      for (size_t k = 0; k < K; ++k) gains_[k][static_cast<size_t>(i)] = best_[k].g.value(i);
      return;
    }
    std::array<double, kMostBells> x{}, v{}, g{}, near{}, was{}, given{}, rhs{};
    std::array<std::array<double, kMostBells>, kMostBells> h{};
    for (size_t k = 0; k < K; ++k) x[k] = best_[k].x.value(i), v[k] = best_[k].v.value(i), g[k] = near[k] = best_[k].g.value(i), was[k] = canvas_.was(best_[k], i), given[k] = canvas_.nearGiven(best_[k], i);
    for (int round = 0; round < 2; ++round) {
      std::copy(paint_.data() + w.lo, paint_.data() + w.hi, miss_.data() + w.lo);
      for (size_t k = 0; k < K; ++k) grid_->bell<Grid::Slopes::Gain>(w, x[k], v[k], g[k], best_[k].sign, miss_.data(), &slopes_[k * pad]);
      double trace = 0.0;
      const __m256 one = _mm256_set1_ps(1.0f), stress2 = _mm256_set1_ps(static_cast<float>(2.0 * stress()));
      for (int r = w.lo; r < w.hi; r += 8) {  // (the places that are far off count more: Solver)
        const __m256 m = _mm256_loadu_ps(&miss_[static_cast<size_t>(r)]);
        const __m256 much = _mm256_sqrt_ps(_mm256_fmadd_ps(stress2, squareOf(m), one));
        _mm256_storeu_ps(&miss_[static_cast<size_t>(r)], _mm256_mul_ps(m, much));
        for (size_t k = 0; k < K; ++k) {
          float* y = &slopes_[k * pad + static_cast<size_t>(r)];
          _mm256_storeu_ps(y, _mm256_mul_ps(_mm256_loadu_ps(y), much));
        }
      }
      for (size_t k = 0; k < K; ++k) {
        for (size_t m = 0; m <= k; ++m) h[k][m] = h[m][k] = static_cast<double>(dot(&slopes_[k * pad], &slopes_[m * pad], w));
        rhs[k] = static_cast<double>(dot(&slopes_[k * pad], miss_.data(), w));
        trace += h[k][k];
      }
      // Two bells in one place share it as they did (`near`): a little goes a long way.
      const double hold = 2e-3 * trace + 1e-9;
      const double from = kFromGiven * trace / static_cast<double>(K);
      for (size_t k = 0; k < K; ++k) {
        for (size_t m = 0; m < K; ++m) rhs[k] += h[k][m] * g[m];
        rhs[k] += hold * near[k] + from * given[k] * was[k];
      }
      for (int sweep = 0; sweep < 24; ++sweep) {
        double moved = 0.0;
        for (size_t k = 0; k < K; ++k) {
          double r = rhs[k];
          for (size_t m = 0; m < K; ++m)
            if (m != k) r -= h[k][m] * g[m];
          const double to = std::clamp(r / (h[k][k] + hold + from * given[k]), 0.0, kMaxDb);
          moved = std::max(moved, std::fabs(to - g[k]));
          g[k] = to;
        }
        if (moved < 1e-3 * peak_) break;
      }
    }
    capAt(i, w, g);
    for (size_t k = 0; k < K; ++k) gains_[k][static_cast<size_t>(i)] = g[k];
  }
  // The bells of moment i (its paint: `paint_`, rows w) overlap, and on the way to the next moment they pass each other: together they
  // never do much more than the most that is wanted there, on either side of 0 (looked at where each has its middle, and half-way between
  // neighbours). What is too much goes from those that make it, each by its part.
  void capAt(int i, const Grid::Rows& w, std::array<double, kMostBells>& g) const {
    const size_t K = best_.size();
    const auto [least, most] = std::minmax_element(paint_.data() + w.lo, paint_.data() + w.hi);
    // (The top of a thin brush lies between two rows: `between_` of its dB is there at least.)
    const double over = std::clamp(kOver * peak_, kLeastOver, kMostOver);
    const auto top = [&](double wanted) { return std::min(kMaxDb, std::max(0.0, wanted) / between_) + over; };
    const double up = top(static_cast<double>(*most)), down = top(-static_cast<double>(*least));
    double ups = 0.0, downs = 0.0;
    for (size_t k = 0; k < K; ++k) (best_[k].sign > 0.0 ? ups : downs) += g[k];
    if (ups <= up && downs <= down) return;
    for (const double at : {i - 0.5, static_cast<double>(i), i + 0.5}) {
      std::array<double, kMostBells> hz{}, q{}, slope{};
      for (size_t k = 0; k < K; ++k) hz[k] = hzOfX(best_[k].x.value(at)), q[k] = std::exp(best_[k].v.value(at));
      std::array<double, 2 * kMostBells> look{};
      std::copy_n(hz.begin(), K, look.begin());
      std::sort(look.begin(), look.begin() + static_cast<std::ptrdiff_t>(K));
      for (size_t k = 0; k + 1 < K; ++k) look[K + k] = std::sqrt(look[k] * look[k + 1]);
      for (int round = 0; round < 6; ++round) {
        double much = 0.0, squares = 0.0;  // how far it is beyond
        for (size_t k = 0; k + 1 < 2 * K; ++k) {
          std::array<double, kMostBells> does{};
          double sum = 0.0;
          for (size_t m = 0; m < K; ++m)
            if (g[m] > 0.0) sum += does[m] = best_[m].sign * bellDb(hz[m], q[m], g[m], look[k]);
          const double beyond = sum > 0.0 ? sum - up : -sum - down;
          if (beyond <= much) continue;
          much = beyond, squares = 0.0;
          for (size_t m = 0; m < K; ++m) {
            slope[m] = does[m] * sum > 0.0 ? std::fabs(does[m]) / g[m] : 0.0;
            squares += slope[m] * slope[m];
          }
        }
        if (squares == 0.0) break;
        for (size_t m = 0; m < K; ++m) g[m] = std::max(0.0, g[m] - much * slope[m] / squares);
      }
    }
  }

  // ---- the lanes ------------------------------------------------------------------------------------------------------------

  double tolerance() const noexcept { return (options_.quick > 0 ? 2.0 : 1.0) * (canvas_.erase() > 0.0 ? std::clamp(0.06 * peak_, 0.04, 0.4) : std::clamp(0.05 * std::fabs(mask_.brush().db), 0.04, 0.25)) / (2.0 * kMaxDb); }  // of the gain, as a position
  // From where to where a band's track goes.
  BrushWindow reach(const Bell& b) const noexcept { return b.under >= 0 ? out.window : BrushWindow{out.from, out.to}; }
  template <class Position>
  std::vector<Breakpoint> lane(const Line& l, const BrushWindow& over, Position&& position) const {
    std::vector<Breakpoint> pts;
    const auto add = [&](Ticks t, double y) {
      if (pts.empty() || t > pts.back().tick) pts.push_back({t, static_cast<float>(position(y)), 0.0f, {}});
    };
    if (l.at.size() == 1) {
      add(over.from, l.y.front());
      return pts;
    }
    int i = 0;
    while (i + 1 < canvas_.slices() && canvas_.sliceTick(i) < static_cast<double>(over.from)) ++i;
    add(over.from, l.value(i));
    for (size_t j = 0; j < l.at.size(); ++j)
      if (l.at[j] > i && canvas_.sliceTick(l.at[j]) < static_cast<double>(over.to)) add(tickOf(l.at[j], over), l.y[j]);
    add(over.to, canvas_.over() ? l.value((static_cast<double>(over.to) - canvas_.sliceTick(0)) / canvas_.step()) : l.y.back());
    return pts;
  }
  Ticks tickOf(int i, const BrushWindow& over) const noexcept { return std::clamp<Ticks>(std::llround(canvas_.sliceTick(i)), over.from, over.to); }
  // A band's frequency and Q; its gain's samples, cut at its tops and valleys: each way up or down is fitted for itself
  // (lanePart), so a point stands on the top.
  void samples() {
    // (Over others one may have nothing to do in the end.)
    while (band_ < best_.size() && canvas_.over() && best_[band_].under < 0 && *std::max_element(gains_[band_].begin(), gains_[band_].end()) < kNoBand) ++band_;
    if (band_ == best_.size()) return finish();
    stage_ = Stage::Lanes;
    const Bell& b = best_[band_];
    const BrushWindow over = reach(b);
    const BrushUnder* is = b.under >= 0 ? &canvas_.under()[static_cast<size_t>(b.under)].is : nullptr;
    BrushTrack& t = out.tracks.emplace_back();
    t.frequency = lane(b.x, over, [](double x) { return paintPosition(BandRole::Frequency, hzOfX(x)); });
    t.q = lane(b.v, over, [](double v) { return paintPosition(BandRole::Q, std::exp(v)); });
    if (is != nullptr) {  // (at its ends exactly what is beside it)
      t.band = is->band, t.before = b.first, t.after = b.last;
      for (const auto& [points, control] : {std::pair{&t.frequency, &is->frequency}, std::pair{&t.q, &is->q}}) {
        if (b.last) points->back().value = static_cast<float>(control->at(static_cast<double>(over.to)));
        if (b.first) points->front().value = static_cast<float>(control->at(static_cast<double>(over.from)));
      }
    }
    const std::vector<double>& g = gains_[band_];
    const int n = canvas_.slices();
    std::vector<Breakpoint>& s = samples_;
    s.clear();
    // Never quite 0 dB within a stroke (there it would end); a band that goes on may have several, and an eraser cuts one in two.
    const bool several = is != nullptr || canvas_.erase() > 0.0;
    const double sign = b.sign * canvas_.sign(), least = several ? 0.0 : kLeast;
    const auto position = [&](double db) { return static_cast<float>(several && db < kLeast ? 0.5 : 0.5 + std::copysign(std::clamp(db, least, kMaxDb), sign) / (2.0 * kMaxDb)); };
    s.push_back({over.from, b.first ? static_cast<float>(is->gain.at(static_cast<double>(over.from))) : 0.5f, 0.0f, {}});
    if (canvas_.over() ? over.from == 0 && !canvas_.startsInSong() : mask_.from() < 0.0) {  // painted over the song's start: it is there at once
      const double at = std::clamp(-canvas_.sliceTick(0) / canvas_.step(), 0.0, n - 1.0);
      const auto i = static_cast<size_t>(at), j = std::min(i + 1, static_cast<size_t>(n - 1));
      s.push_back({over.from, position(g[i] + (g[j] - g[i]) * (at - static_cast<double>(i))), 0.0f, {}});
    }
    for (int i = 0; i < n; i = i + 1 < n ? std::min(i + every_, n - 1) : n) {
      const Ticks tick = tickOf(i, over);
      if (canvas_.sliceTick(i) < static_cast<double>(over.from) || tick >= over.to) continue;
      if (tick > s.back().tick) s.push_back({tick, position(g[static_cast<size_t>(i)]), 0.0f, {}});
    }
    s.push_back({over.to, b.last ? static_cast<float>(is->gain.at(static_cast<double>(over.to))) : 0.5f, 0.0f, {}});
    cuts_.assign(1, 0);
    if (s.size() > 1 && s[1].tick == s[0].tick) cuts_.push_back(1);
    const auto away = [&](size_t i) { return std::fabs(static_cast<double>(s[i].value) - 0.5); };
    const double wave = 2.0 * tolerance();
    size_t low = cuts_.back(), high = low;
    int way = 0;
    for (size_t i = cuts_.back() + 1; i < s.size(); ++i) {
      if (away(i) > away(high)) high = i;
      if (away(i) < away(low)) low = i;
      if (way >= 0 && away(high) - away(i) > wave) {
        if (high > cuts_.back()) cuts_.push_back(high);
        way = -1, low = high = i;
      } else if (way <= 0 && away(i) - away(low) > wave) {
        if (low > cuts_.back()) cuts_.push_back(low);
        way = 1, low = high = i;
      }
    }
    if (cuts_.back() + 1 < s.size()) cuts_.push_back(s.size() - 1);
    cut_ = 1;
    t.gain.push_back(s.front());
  }
  void lanePart() {
    if (cut_ == cuts_.size()) {
      ++band_;
      return samples();
    }
    std::vector<Breakpoint>& gain = out.tracks.back().gain;
    const size_t from = cuts_[cut_ - 1], to = cuts_[cut_];
    ++cut_;
    if (samples_[to].tick == samples_[from].tick) {
      gain.push_back(samples_[to]);
      return;
    }
    const std::vector<Breakpoint> part = ops::fitAutomation(sparse(std::span<const Breakpoint>(samples_).subspan(from, to - from + 1), 0.15 * tolerance()), tolerance());
    gain.back().curve = part.front().curve;
    gain.insert(gain.end(), part.begin() + 1, part.end());
  }
  void finish() {
    std::vector<BrushTrack*> tracks;
    for (BrushTrack& t : out.tracks) tracks.push_back(&t);
    ceiling_.emplace(std::move(tracks), std::move(beside_), std::move(under_), options_.dynamic, false);
    stage_ = Stage::Hold;
  }
  void order() {
    // (What the ceiling left nothing of is no band.)
    std::erase_if(out.tracks, [](const BrushTrack& t) {
      return !t.band.valid() && std::all_of(t.gain.begin(), t.gain.end(), [](const Breakpoint& p) { return std::fabs(paintUnits(BandRole::Gain, static_cast<double>(p.value))) < kNoBand; });
    });
    // From low to high, where they are loudest.
    const auto loudest = [&](const BrushTrack& t) {
      const auto top = std::max_element(t.gain.begin(), t.gain.end(), [](const Breakpoint& a, const Breakpoint& b) { return std::fabs(a.value - 0.5f) < std::fabs(b.value - 0.5f); });
      return evalAutomation(std::span<const Breakpoint>(t.frequency), static_cast<double>(top->tick));
    };
    std::stable_sort(out.tracks.begin(), out.tracks.end(), [&](const BrushTrack& a, const BrushTrack& b) { return loudest(a) < loudest(b); });
    auto left = std::make_shared<BrushRest::Patch>();
    Grid& grid = closer_ ? *closer_ : *grid_;
    leaves_ = every();
    left->from = canvas_.sliceTick(0), left->step = canvas_.step() * leaves_, left->rowStep = grid.rowStep();
    left->slices = (canvas_.slices() - 1) / leaves_ + 1, left->rows = grid.rows();
    left->db.resize(static_cast<size_t>(left->slices) * static_cast<size_t>(left->rows));
    paint_.resize(static_cast<size_t>(grid.pad()));
    left_ = std::move(left);
    slice_ = 0;
    stage_ = Stage::Rest;
  }
  // What the lanes, as they are now, do not play of it.
  bool leave(const Turn& turn) {
    Grid& grid = closer_ ? *closer_ : *grid_;
    const Grid::Rows all{0, grid.pad()};
    for (; slice_ < left_->slices; ++slice_) {
      const int n = slice_ * leaves_;
      std::fill(paint_.begin(), paint_.end(), 0.0f);
      (void)grid.paint(n, paint_.data());
      const double tick = std::max(0.0, canvas_.sliceTick(n));
      for (const BrushTrack& t : out.tracks) {
        if (tick < static_cast<double>(t.gain.front().tick) || tick > static_cast<double>(t.gain.back().tick)) continue;
        const auto at = [&](const std::vector<Breakpoint>& p) { return evalAutomation(std::span<const Breakpoint>(p), tick); };
        const double db = canvas_.sign() * paintUnits(BandRole::Gain, at(t.gain));
        if (std::fabs(db) > 1e-3)
          grid.bell<Grid::Slopes::None>(all, std::log2(paintUnits(BandRole::Frequency, at(t.frequency)) / kBandAxisHz + 1.0), std::log(paintUnits(BandRole::Q, at(t.q))), std::fabs(db), db < 0.0 ? -1.0 : 1.0, paint_.data());
      }
      float* to = &left_->db[static_cast<size_t>(slice_) * static_cast<size_t>(left_->rows)];
      const std::span<const float> kept = grid.kept();
      for (int k = 0; k < left_->rows; ++k) to[k] = static_cast<float>(canvas_.sign()) * (paint_[static_cast<size_t>(k)] + (kept.empty() ? 0.0f : kept[static_cast<size_t>(k)]));
      out.heardDb = std::max(out.heardDb, std::fabs(heardOf(paint_.data(), {0, left_->rows}, third(grid)).most()));
      if (slice_ % 8 == 7 && turn.over()) return ++slice_, false;
    }
    out.rest = std::move(left_);
    out.poor = out.heardDb > std::max(limit_, audible_);
    stage_ = Stage::Done;
    return true;
  }

  static constexpr double kBeside = 0.03;                // of the most there is: what is lost beside it
  static constexpr double kErased = 6.0;                 // dB: as exact as over strokes of so many
  static constexpr double kNoBand = 0.05, kLeast = 0.02;  // dB
  static constexpr double kOver = 0.15, kLeastOver = 0.1, kMostOver = 0.25;  // of the most there is; dB (capAt)
  // Slices from one moment of BrushFit::rest, and of a quick fit's gains, to the next.
  int every() const noexcept { return std::max(1, (canvas_.slices() - 1) / (options_.quick > 0 ? 4 * Canvas::kQuick / options_.quick : kLeaves)); }
  static constexpr int kLeaves = 1024;                    // moments of BrushFit::rest, up to twice as many

  const BrushMask& mask_;
  const BrushFitOptions options_;
  std::vector<BrushUnder> under_;    // (Ceiling)
  std::vector<BrushBeside> beside_;
  std::optional<Ceiling> ceiling_;
  Canvas canvas_;
  size_t most_;
  double peak_ = 0.0, limit_ = 0.0, audible_ = 0.0, between_ = 1.0;
  std::shared_ptr<BrushRest::Patch> left_;
  int leaves_ = 1;  // slices of the canvas from one of its to the next
  int every_ = 1;   // … from one the gains are worked out at to the next
  std::optional<Grid> grid_, closer_;
  Seeder seeder_;
  Solver solver_;
  Fewest fewest_;
  std::vector<Bell> loose_, free_, trial_, kept_, best_, closed_;
  Error looseError_, freeError_, keptError_, closedError_;
  double freeCost_ = 0.0, heard_ = 0.0, often_ = 0.0, missing_ = 1.0;  // missing_: +1: more of what is painted, −1: less
  std::optional<Heard> wanted_;  // way()
  bool weighed_ = false;
  int heardTo_ = 0;
  int slice_ = 0;
  int mended_ = 0;
  bool closing_ = false;
  double share_ = 0.0;
  size_t line_ = 0, band_ = 0, cut_ = 0;
  std::vector<std::vector<double>> gains_;  // per band: at every slice of the canvas
  std::vector<float> paint_, miss_, slopes_;
  std::vector<Breakpoint> samples_;
  std::vector<size_t> cuts_;
  Stage stage_ = Stage::Done;
};

BrushFitJob::BrushFitJob(const BrushMask& mask, const BrushFitOptions& options, std::vector<BrushUnder> under, BrushRest rest, std::vector<BrushBeside> beside)
    : work_(std::make_unique<Work>(mask, options, std::move(under), std::move(rest), std::move(beside))) {}
BrushFitJob::~BrushFitJob() = default;
BrushFitJob::BrushFitJob(BrushFitJob&&) noexcept = default;
BrushFitJob& BrushFitJob::operator=(BrushFitJob&&) noexcept = default;

bool BrushFitJob::step(double ms) {
  using Clock = std::chrono::steady_clock;
  if (!(ms < 1e6)) return work_->step({{}, true});
  return work_->step({Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(std::max(0.0, ms))), false});
}
BrushFit BrushFitJob::take() { return std::move(work_->out); }

BrushFit fitBrush(const BrushMask& mask, const BrushFitOptions& options, std::vector<BrushUnder> under, BrushRest rest) {
  BrushFitJob job(mask, options, std::move(under), std::move(rest));
  (void)job.step(std::numeric_limits<double>::infinity());
  return job.take();
}

BrushError brushError(const BrushMask& mask, const BrushFit& fit) {
  BrushError out;
  if (mask.empty()) return out;
  const Canvas canvas(mask, {}, {});
  Grid grid(canvas, 1, 1);
  (void)grid.read({{}, true});
  std::vector<Bell> played(fit.tracks.size());
  for (size_t k = 0; k < played.size(); ++k)
    for (int i = 0; i < grid.slices(); ++i) {
      const double tick = std::clamp(mask.sliceTick(i), static_cast<double>(fit.from), static_cast<double>(fit.to));
      const auto value = [&](const std::vector<Breakpoint>& p) { return evalAutomation(std::span<const Breakpoint>(p), tick); };
      Bell& b = played[k];
      b.x.at.push_back(i), b.v.at.push_back(i), b.g.at.push_back(i);
      b.x.y.push_back(std::log2(paintUnits(BandRole::Frequency, value(fit.tracks[k].frequency)) / kBandAxisHz + 1.0));
      b.v.y.push_back(std::log(paintUnits(BandRole::Q, value(fit.tracks[k].q))));
      b.g.y.push_back(std::fabs(paintUnits(BandRole::Gain, value(fit.tracks[k].gain))));
    }
  std::vector<float> miss(static_cast<size_t>(grid.pad()));
  double sum = 0.0;
  size_t cells = 0;
  for (int i = 0; i < grid.slices(); ++i) {
    if (mask.sliceTick(i) < static_cast<double>(fit.from)) continue;
    const Grid::Rows w = grid.missing(played, i, miss.data());
    const float* t = grid.target(i);
    for (int r = w.lo; r < std::min(w.hi, grid.rows()); ++r) {
      const double e = std::fabs(miss[static_cast<size_t>(r)]);
      out.worstDb = std::max(out.worstDb, e);
      if (static_cast<double>(t[r]) > 0.1 * grid.brushDb()) sum += e * e, ++cells;
    }
  }
  out.typicalDb = cells > 0 ? std::sqrt(sum / static_cast<double>(cells)) : 0.0;
  return out;
}

}  // namespace pq::doc
