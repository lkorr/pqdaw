// VS.5: the EQ brush: a stroke's mask, and the bells that play it (pq/document/eq_brush.h).
#include "pq/document/eq_brush.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <optional>
#include <utility>

#include "pq/core/automation_curve.h"
#include "pq/document/edit_clips.h"
#include "pq/document/paint_eq.h"

namespace pq::doc {

namespace {

constexpr double kLn2 = std::numbers::ln2, kLn10 = std::numbers::ln10;
constexpr double kMinQ = 0.1, kMaxQ = 40.0, kMaxDb = 24.0;
constexpr double kDbPerLn = 10.0 / kLn10;      // 10 · log10(x) = kDbPerLn · ln(x)
constexpr double kPeakPerDb = kLn10 / 20.0;    // |H|² at the peak = e^(kPeakPerDb · dB)
constexpr double kMinRamp = 0.15;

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
  Line x, v, g;  // the frequency (X), ln Q, dB (≥ 0)
};
struct Error {
  double worst = 0.0, sum = 0.0;  // dB; Σ (dB / the brush's)² over the picture, per half width and radius
  int at = 0;                     // the slice of the worst
};

// dB at every stride-th slice and every rowStride-th row of the mask. Rows are padded to eights: a bell is 0 dB there.
class Grid {
public:
  struct Rows {
    int lo = 0, hi = 0;  // multiples of 8
    bool empty() const noexcept { return lo >= hi; }
  };

  Grid(const BrushMask& mask, int stride, int rowStride) : mask_(mask), stride_(stride), rowStride_(rowStride) {
    slices_ = (mask.slices() - 1) / stride + 1;
    rows_ = (mask.rows() - 1) / rowStride + 1;
    pad_ = (rows_ + 7) & ~7;
    rowStep_ = mask.rowStep() * rowStride;
    db_ = std::fabs(mask.brush().db);
    half_ = mask.brush().halfWidthOct();
    perRadius_ = mask.brush().radiusTicks / (mask.step() * stride);
    cell_ = rowStep_ / half_ / perRadius_ / (db_ * db_);
    up_.resize(static_cast<size_t>(pad_), 1e6f);
    down_.resize(static_cast<size_t>(pad_), 0.0f);
    for (int r = 0; r < rows_; ++r) {
      up_[static_cast<size_t>(r)] = static_cast<float>(std::exp2(r * rowStep_));
      down_[static_cast<size_t>(r)] = static_cast<float>(std::exp2(-r * rowStep_));
    }
    window_.resize(static_cast<size_t>(slices_));
    target_.resize(static_cast<size_t>(slices_) * static_cast<size_t>(pad_));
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
  int rows() const noexcept { return rows_; }
  int pad() const noexcept { return pad_; }
  double rowStep() const noexcept { return rowStep_; }
  double halfWidth() const noexcept { return half_; }
  double brushDb() const noexcept { return db_; }
  double brushQ() const noexcept { return mask_.brush().q(); }
  double perRadius() const noexcept { return perRadius_; }
  double cell() const noexcept { return cell_; }  // what one place adds to Error::sum
  Rows window(int i) const noexcept { return window_[static_cast<size_t>(i)]; }  // where there is paint
  const float* target(int i) const noexcept { return &target_[static_cast<size_t>(i) * static_cast<size_t>(pad_)]; }

  // The dB at slice n OF THE MASK (all rows of this grid), and where there are any.
  Rows paint(int n, float* out) const noexcept {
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

  // miss −= the bell; and what its dB change by with the dB, or with the frequency (per X) and ln Q too.
  enum class Slopes : uint8_t { None, Gain, All };
  template <Slopes kSlopes>
  void bell(Rows w, double x, double v, double g, float* miss, float* dg = nullptr, float* dx = nullptr, float* dv = nullptr) const noexcept {
    const double p = std::exp2(x), above = (p - 1.0) * (kBandAxisHz / BrushMask::kLowHz);  // hzOfX(x) in units of the lowest row
    const double peak = std::exp(kPeakPerDb * g), q2 = std::exp(2.0 * v);
    const auto all = [](double y) { return _mm256_set1_ps(static_cast<float>(y)); };
    const __m256 to = all(1.0 / above), from = all(above), q = all(q2), a = all(peak), ia = all(1.0 / peak), c = all(kDbPerLn);
    const __m256 half = all(0.5), one = all(1.0), perX = all(-2.0 * kLn2 * (p / (p - 1.0)) * q2);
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
      if (const double g = b.g.value(i); g > 0.0) bell<Slopes::None>(w, b.x.value(i), b.v.value(i), g, out);
    return w;
  }

private:
  const BrushMask& mask_;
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
  static constexpr double kNothing = 2e-3;  // of the cost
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
    int lines[3 * 8], n = 0;  // (a silent bell has no frequency and no Q to be better at)
    float* j = jac_.data();
    for (int k = 0; k < K_; ++k) {
      const double x = at_[z(3 * k)], v = at_[z(3 * k + 1)], g = at_[z(3 * k + 2)];
      if constexpr (kBuild) {
        if (g > 1e-3 * grid_->brushDb()) {
          grid_->bell<Grid::Slopes::All>(w, x, v, g, miss, j + 2 * pad, j, j + pad);
          lines[n++] = 3 * k, lines[n++] = 3 * k + 1, lines[n++] = 3 * k + 2;
          j += 3 * pad;
        } else {
          grid_->bell<Grid::Slopes::Gain>(w, x, v, g, miss, j);
          lines[n++] = 3 * k + 2;
          j += pad;
        }
      } else if (g > 0.0) {
        grid_->bell<Grid::Slopes::None>(w, x, v, g, miss);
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
        alignas(32) float h[3 * 8];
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
      if (l % 3 != 2) continue;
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
  void start(const Grid& grid) {
    grid_ = &grid;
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
    for (int r = w.lo; r < std::min(w.hi, grid_->rows()); ++r) l[r] = std::max(0.0f, miss_[static_cast<size_t>(r)]);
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

double brushDb(double strength, bool boost) noexcept {
  const double s = std::clamp(std::isfinite(strength) ? strength : 0.0, 0.0, 1.0);
  const double db = std::min(kMaxDb, -20.0 * std::log10(std::max(1.0 - s, 1e-6)));
  return boost ? db : -db;
}
double brushStrength(double db) noexcept { return 1.0 - std::pow(10.0, -std::min(kMaxDb, std::fabs(db)) / 20.0); }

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
  rows_ = static_cast<int>(std::ceil(octaves() / std::clamp(brush_.halfWidthOct() / 4.0, 1.0 / 64.0, 0.1))) + 1;
  rowStep_ = octaves() / (rows_ - 1);
  q2_ = brush_.q() * brush_.q();
  y_.resize(static_cast<size_t>(rows_));
}

void BrushMask::cover(int64_t first, int64_t last) {
  if (count_ == 0) first_ = first, front_ = 0;
  const int64_t from = count_ == 0 ? first : std::min(first, first_), to = count_ == 0 ? last : std::max(last, first_ + count_ - 1);
  const int before = static_cast<int>(first_ - from), after = static_cast<int>(to + 1 - (first_ + count_));
  const auto R = static_cast<size_t>(rows_);
  if (before > front_) {  // room in front, as much again as there is
    const int more = before - front_ + count_ + 32;
    cells_.insert(cells_.begin(), static_cast<size_t>(more) * R, 1.0f);
    front_ += more;
  }
  const size_t need = static_cast<size_t>(front_ + count_ + after) * R;
  if (cells_.size() < need) cells_.resize(std::max(need, cells_.size() + cells_.size() / 2), 1.0f);
  first_ = from;
  front_ -= before;
  count_ += before + after;
}

void BrushMask::coarsen() {
  const auto R = static_cast<size_t>(rows_);
  const int64_t first = first_ >= 0 ? (first_ + 1) / 2 : -((-first_) / 2);  // the even ones stay where they are
  std::vector<float> next;
  int64_t n = first;
  for (; 2 * n < first_ + count_; ++n) {
    const float* s = cells_.data() + static_cast<size_t>(2 * n - first_ + front_) * R;
    next.insert(next.end(), s, s + R);
  }
  cells_ = std::move(next);
  first_ = first;
  count_ = static_cast<int>(n - first);
  front_ = 0;
  step_ *= 2.0;
}

void BrushMask::dab(double tick, double oct) {
  const double radius = brush_.radiusTicks, ramp = brush_.ramp(), peak = std::fabs(brush_.db);
  const auto firstOf = [&] { return static_cast<int64_t>(std::floor((tick - radius - origin_) / step_)) + 1; };
  const auto lastOf = [&] { return static_cast<int64_t>(std::ceil((tick + radius - origin_) / step_)) - 1; };
  while (count_ > 0 && std::max(lastOf(), first_ + count_ - 1) - std::min(firstOf(), first_) >= kMaxSlices) coarsen();
  const int64_t first = firstOf(), last = lastOf();
  if (first > last) return;
  cover(first, last);
  // Rows whose response is more than a trace: past |S − 1/S| = 45 / Q less than 1/1000 of the dB is left.
  const double reach = std::asinh(22.5 / brush_.q()) / kLn2;
  const int lo = std::max(0, static_cast<int>((oct - reach) / rowStep_)), hi = std::min(rows_, static_cast<int>((oct + reach) / rowStep_) + 2);
  float* y = y_.data();
  double w = std::exp2(lo * rowStep_ - oct);
  const double by = std::exp2(rowStep_);
  for (int r = lo; r < hi; ++r, w *= by) {
    const double s = w - 1.0 / w;
    y[r] = static_cast<float>(q2_ * s * s);
  }
  int64_t rose0 = last + 1, rose1 = first - 1;  // where there is more paint than before (going over it again: nowhere)
  for (int64_t n = first; n <= last; ++n) {
    const double g = peak * fade(std::fabs(origin_ + static_cast<double>(n) * step_ - tick) / radius, ramp);
    const auto a = static_cast<float>(std::exp(kPeakPerDb * g)), ia = 1.0f / a;
    float* c = cells_.data() + static_cast<size_t>(n - first_ + front_) * static_cast<size_t>(rows_);
    constexpr float kMore = 1.0001f;  // 0.0004 dB
    int more = 0;
    for (int r = lo; r < hi; ++r) {
      const float v = (y[r] + a) / (y[r] + ia);
      more += v > c[r] * kMore ? 1 : 0;
      c[r] = std::max(c[r], v);
    }
    if (more != 0) rose0 = std::min(rose0, n), rose1 = n;
  }
  if (rose0 > rose1) return;
  // (Between two moments it is a line: up to the next one.)
  const double from = origin_ + static_cast<double>(rose0 - 1) * step_, to = origin_ + static_cast<double>(rose1 + 1) * step_;
  changed_ = changed_.from < changed_.to ? Range{std::min(changed_.from, from), std::max(changed_.to, to)} : Range{from, to};
}

void BrushMask::moveTo(double tick, double hz) {
  if (!std::isfinite(tick) || !std::isfinite(hz)) return;
  const double oct = octOf(hz);
  if (!down_) {
    down_ = true;
    if (count_ == 0) origin_ = lo_ = hi_ = tick;
    tick_ = tick, oct_ = oct;
    lo_ = std::min(lo_, tick), hi_ = std::max(hi_, tick);
    dab(tick, oct);
    return;
  }
  if (tick == tick_ && oct == oct_) return;
  // A dab wherever the way crosses a slice or a row: at each cell on it the brush stood exactly above or beside it.
  const double t0 = tick_, o0 = oct_, dt = tick - t0, dOct = oct - o0;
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
    dab(t0 + s * dt, o0 + s * dOct);
    done = s;
  }
  tick_ = tick;
  oct_ = oct;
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

// ---- the lanes --------------------------------------------------------------------------------------------------------------

double BrushFit::db(double tick, double hz) const noexcept {
  if (tick < static_cast<double>(from) || tick > static_cast<double>(to)) return 0.0;
  double sum = 0.0;
  for (const BrushTrack& t : tracks) {
    const double g = paintUnits(BandRole::Gain, evalAutomation(std::span<const Breakpoint>(t.gain), tick, 0.5));
    if (g == 0.0) continue;
    sum += bellDb(paintUnits(BandRole::Frequency, evalAutomation(std::span<const Breakpoint>(t.frequency), tick)),
                  paintUnits(BandRole::Q, evalAutomation(std::span<const Breakpoint>(t.q), tick)), g, hz);
  }
  return sum;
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
  Work(const BrushMask& mask, const BrushFitOptions& options) : mask_(mask), most_(std::clamp<size_t>(options.maxBands, 1, 8)) {
    if (mask.empty() || mask.brush().db == 0.0) return;
    out.from = std::max<Ticks>(0, std::llround(mask.from()));
    out.to = std::llround(mask.to());
    if (out.to <= out.from) return;
    peak_ = std::fabs(mask.brush().db);
    limit_ = std::max(options.toleranceDb, options.tolerance * peak_);
    // (Of a weak stroke audibleDb may be all there is, and of a narrow one its average over a third of an octave (hear) is small:
    // no part of it is left out for that.)
    between_ = bellDb(1.0, mask.brush().q(), peak_, std::exp2(0.5 * mask.rowStep())) / peak_;
    const double whole = peak_ * std::min(1.0, wholeBell(mask.brush().q(), peak_) / 0.8);
    audible_ = std::max(std::min(options.audibleDb, 0.4 * whole), options.tolerance * whole);
    // Every second moment and row is enough to find the bells by; of a stroke longer than some ninety radii every fourth moment.
    grid_.emplace(mask, mask.slices() > kLong ? 4 : mask.slices() > 16 ? 2 : 1, 2);
    stage_ = Stage::Read;
  }

  bool step(const Turn& turn) {
    while (stage_ != Stage::Done && some(turn))
      if (turn.over()) break;
    return stage_ == Stage::Done;
  }
  BrushFit out;

private:
  enum class Stage : uint8_t { Read, Seed, Free, Thin, Few, Close, Gains, Lanes, Done };
  static constexpr int kLong = 1500;  // slices
  static constexpr int kMend = 2;
  static constexpr double kBandPrice = 0.3;  // of audible_
  static constexpr double kOver = 1.0;  // dB (capAt)
  static constexpr double kNear = 0.8;  // of the limit (between the moments and rows of the grid it is a little further off)

  // One stage, or as much of it as the turn allows (false: it goes on there).
  bool some(const Turn& turn) {
    switch (stage_) {
      case Stage::Read:
        if (!grid_->read(turn)) return false;
        another();
        break;
      case Stage::Seed:
        if (!seeder_.step(loose_, turn)) return false;
        loose_.push_back(seeder_.take(loose_.empty()));
        solver_.start(*grid_, loose_, 14, {0.002, 0.004, 0.0005}, 0.0);
        stage_ = Stage::Free;
        break;
      case Stage::Free:
        if (!solver_.step(turn) || !hear(turn)) return false;
        weighFree();
        break;
      case Stage::Thin:
        if (!fewest_.step(turn)) return false;
        lineOf(trial_, line_) = fewest_.take();
        if (++line_ < 2 * trial_.size()) {
          thinLine();
        } else {
          solver_.start(*grid_, trial_, 10, {1e-4, 1e-4, 1e-4}, 0.0);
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
        while (slice_ < mask_.slices()) {
          for (const int to = std::min(mask_.slices(), slice_ + 8); slice_ < to; ++slice_) gainsAt(slice_);
          if (slice_ < mask_.slices() && turn.over()) return false;
        }
        band_ = 0;
        samples();
        break;
      case Stage::Lanes: lanePart(); break;
      case Stage::Done: break;
    }
    return true;
  }

  // ---- how many bells, and where: all moments free (`loose_`), then on few points (`trial_`) ------------------------------------

  double stress() const noexcept { return 1.0 / (limit_ * limit_); }
  // The average of a whole bell over the third of an octave round it, of its peak: near 1 for a wide one.
  static double wholeBell(double q, double db) noexcept {
    constexpr int kSteps = 32;
    double sum = 0.0;
    for (int i = 0; i < kSteps; ++i) sum += bellDb(1.0, q, db, std::exp2((i + 0.5) / (6.0 * kSteps)));
    return sum / (kSteps * db);
  }
  void another() {
    seeder_.start(*grid_);
    stage_ = Stage::Seed;
  }
  // What one hears of the difference: its average over a third of an octave where that is most (a peak or a dent between two
  // bells is narrower than that and is not heard).
  bool hear(const Turn& turn) {
    if (heardTo_ == 0) heard_ = 0.0;
    miss_.resize(static_cast<size_t>(grid_->pad()));
    const int third = std::clamp(static_cast<int>(std::lround(1.0 / 3.0 / grid_->rowStep())), 1, grid_->rows());
    while (heardTo_ < grid_->slices()) {
      for (const int to = std::min(grid_->slices(), heardTo_ + 8); heardTo_ < to; ++heardTo_) {
        const Grid::Rows w = grid_->missing(loose_, heardTo_, miss_.data());
        double sum = 0.0, most = 0.0;
        for (int r = w.lo; r < w.hi; ++r) {
          sum += static_cast<double>(miss_[static_cast<size_t>(r)]);
          if (r - w.lo >= third) sum -= static_cast<double>(miss_[static_cast<size_t>(r - third)]);
          most = std::max(most, std::fabs(sum));
        }
        heard_ = std::max(heard_, most / third);
      }
      if (heardTo_ < grid_->slices() && turn.over()) return false;
    }
    heardTo_ = 0;
    return true;
  }
  // A band is worth it when it takes away something one hears: kBandPrice of what may stay.
  void weighFree() {
    const double cost = std::max(1.0, heard_ / audible_) + kBandPrice * static_cast<double>(loose_.size());
    if (free_.empty() || cost < freeCost_) free_ = loose_, freeCost_ = cost, freeError_ = solver_.error();
    if (loose_.size() < most_ && 1.0 + kBandPrice * static_cast<double>(loose_.size() + 1) < freeCost_) return another();
    loose_ = std::move(free_);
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
      e[i] = x ? share_ / 0.7 * bellHalfWidth(std::exp(b.v.y[i])) / octPerX(b.x.y[i]) / loud : share_ / 0.5 / loud;
    }
    fewest_.start(x ? b.x.y : b.v.y, std::move(e));
  }
  void weighFew() {
    const Error e = solver_.error();
    // More points where they are worth it, or where they make it good enough.
    if (kept_.empty() || e.worst < 0.8 * keptError_.worst || e.sum < 0.6 * keptError_.sum || (e.worst <= kNear * limit_ && keptError_.worst > kNear * limit_)) kept_ = std::move(trial_), keptError_ = e;
    share_ *= 0.5;
    if (e.worst > std::max(kNear * limit_, 1.1 * looseError_.worst) && share_ > 0.01) return thinAgain();
    best_ = std::move(kept_);
    closer();
  }

  // ---- the bells found, once more on twice the moments (most often the mask itself) and every row --------------------------------

  void closer() {
    if (grid_->stride() < 2) return gains();
    closer_.emplace(mask_, grid_->stride() / 2, 1);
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

  // ---- the gains at every slice of the mask, the bells standing where they are now --------------------------------------------

  void gains() {
    if (closer_ && closer_->stride() > 1)
      for (Bell& b : best_)
        for (Line* l : {&b.x, &b.v, &b.g})
          for (int& a : l->at) a *= closer_->stride();
    gains_.assign(best_.size(), std::vector<double>(static_cast<size_t>(mask_.slices()), 0.0));
    const auto pad = static_cast<size_t>(grid_->pad());
    paint_.resize(pad), miss_.resize(pad), slopes_.resize(pad * best_.size());
    slice_ = 0;
    stage_ = Stage::Gains;
  }
  void gainsAt(int i) {
    const Grid::Rows w = grid_->paint(i, paint_.data());
    if (w.empty()) return;
    const size_t K = best_.size(), pad = static_cast<size_t>(grid_->pad());
    std::array<double, 8> x{}, v{}, g{}, near{}, rhs{};
    std::array<std::array<double, 8>, 8> h{};
    for (size_t k = 0; k < K; ++k) x[k] = best_[k].x.value(i), v[k] = best_[k].v.value(i), g[k] = near[k] = best_[k].g.value(i);
    for (int round = 0; round < 2; ++round) {
      std::copy(paint_.data() + w.lo, paint_.data() + w.hi, miss_.data() + w.lo);
      for (size_t k = 0; k < K; ++k) grid_->bell<Grid::Slopes::Gain>(w, x[k], v[k], g[k], miss_.data(), &slopes_[k * pad]);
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
      for (size_t k = 0; k < K; ++k) {
        for (size_t m = 0; m < K; ++m) rhs[k] += h[k][m] * g[m];
        rhs[k] += hold * near[k];
      }
      for (int sweep = 0; sweep < 24; ++sweep) {
        double moved = 0.0;
        for (size_t k = 0; k < K; ++k) {
          double r = rhs[k];
          for (size_t m = 0; m < K; ++m)
            if (m != k) r -= h[k][m] * g[m];
          const double to = std::clamp(r / (h[k][k] + hold), 0.0, kMaxDb);
          moved = std::max(moved, std::fabs(to - g[k]));
          g[k] = to;
        }
        if (moved < 1e-3 * peak_) break;
      }
    }
    capAt(i, g);
    for (size_t k = 0; k < K; ++k) gains_[k][static_cast<size_t>(i)] = g[k];
  }
  // The bells of moment i overlap, and on the way to the next moment they pass each other: together they never play much more than
  // the paint's top there and kOver (looked at where each has its middle). What is too much goes from those that make it, each by its part.
  void capAt(int i, std::array<double, 8>& g) const {
    const size_t K = best_.size();
    if (std::accumulate(g.data(), g.data() + K, 0.0) <= kOver) return;
    // (The top of a thin brush lies between two rows: `between_` of its dB is there at least.)
    const std::span<const float> power = mask_.slice(i);
    const double top = kDbPerLn * std::log(static_cast<double>(*std::max_element(power.begin(), power.end()))) / between_;
    const double most = std::min(top, peak_) + kOver;
    for (const double at : {i - 0.5, static_cast<double>(i), i + 0.5}) {
      std::array<double, 8> hz{}, q{}, slope{};
      for (size_t k = 0; k < K; ++k) hz[k] = hzOfX(best_[k].x.value(at)), q[k] = std::exp(best_[k].v.value(at));
      for (int round = 0; round < 6; ++round) {
        double much = most, squares = 0.0;
        for (size_t k = 0; k < K; ++k) {
          double sum = 0.0;
          for (size_t m = 0; m < K; ++m) sum += g[m] > 0.0 ? bellDb(hz[m], q[m], g[m], hz[k]) : 0.0;
          if (sum <= much) continue;
          much = sum, squares = 0.0;
          for (size_t m = 0; m < K; ++m) {
            slope[m] = g[m] > 0.0 ? bellDb(hz[m], q[m], g[m], hz[k]) / g[m] : 0.0;
            squares += slope[m] * slope[m];
          }
        }
        if (squares == 0.0) break;
        for (size_t m = 0; m < K; ++m) g[m] = std::max(0.0, g[m] - (much - most) * slope[m] / squares);
      }
    }
  }

  // ---- the lanes ------------------------------------------------------------------------------------------------------------

  double tolerance() const noexcept { return std::clamp(0.05 * peak_, 0.04, 0.25) / (2.0 * kMaxDb); }  // of the gain, as a position
  Ticks tickOf(int i) const noexcept { return std::clamp<Ticks>(std::llround(mask_.sliceTick(i)), out.from, out.to); }
  template <class Position>
  std::vector<Breakpoint> lane(const Line& l, Position&& position) const {
    std::vector<Breakpoint> pts;
    const auto add = [&](Ticks t, double y) {
      if (pts.empty() || t > pts.back().tick) pts.push_back({t, static_cast<float>(position(y)), 0.0f, {}});
    };
    if (l.at.size() == 1) {
      add(out.from, l.y.front());
      return pts;
    }
    int i = 0;
    while (i + 1 < mask_.slices() && mask_.sliceTick(i) < static_cast<double>(out.from)) ++i;
    add(out.from, l.value(i));
    for (size_t j = 0; j < l.at.size(); ++j)
      if (l.at[j] > i) add(tickOf(l.at[j]), l.y[j]);
    add(out.to, l.y.back());
    return pts;
  }
  // A band's frequency and Q; its gain's samples, cut at its tops and valleys: each way up or down is fitted for itself
  // (lanePart), so a point stands on the top.
  void samples() {
    if (band_ == best_.size()) return finish();
    stage_ = Stage::Lanes;
    const Bell& b = best_[band_];
    BrushTrack& t = out.tracks.emplace_back();
    t.frequency = lane(b.x, [](double x) { return paintPosition(BandRole::Frequency, hzOfX(x)); });
    t.q = lane(b.v, [](double v) { return paintPosition(BandRole::Q, std::exp(v)); });
    const std::vector<double>& g = gains_[band_];
    const int n = mask_.slices();
    std::vector<Breakpoint>& s = samples_;
    s.clear();
    const auto position = [&](double db) { return static_cast<float>(0.5 + std::copysign(std::clamp(db, 0.02, kMaxDb), mask_.brush().db) / (2.0 * kMaxDb)); };
    s.push_back({out.from, 0.5f, 0.0f, {}});
    if (mask_.from() < 0.0) {  // painted over the song's start: it is there at once
      const double at = std::clamp(-mask_.sliceTick(0) / mask_.step(), 0.0, n - 1.0);
      const auto i = static_cast<size_t>(at), j = std::min(i + 1, static_cast<size_t>(n - 1));
      s.push_back({out.from, position(g[i] + (g[j] - g[i]) * (at - static_cast<double>(i))), 0.0f, {}});
    }
    for (int i = 0; i < n; ++i) {
      const Ticks tick = tickOf(i);
      if (mask_.sliceTick(i) < static_cast<double>(out.from) || tick >= out.to) continue;
      if (tick > s.back().tick) s.push_back({tick, position(g[static_cast<size_t>(i)]), 0.0f, {}});
    }
    s.push_back({out.to, 0.5f, 0.0f, {}});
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
    // From low to high, where they are loudest.
    const auto loudest = [&](const BrushTrack& t) {
      const auto top = std::max_element(t.gain.begin(), t.gain.end(), [](const Breakpoint& a, const Breakpoint& b) { return std::fabs(a.value - 0.5f) < std::fabs(b.value - 0.5f); });
      return evalAutomation(std::span<const Breakpoint>(t.frequency), static_cast<double>(top->tick));
    };
    std::stable_sort(out.tracks.begin(), out.tracks.end(), [&](const BrushTrack& a, const BrushTrack& b) { return loudest(a) < loudest(b); });
    stage_ = Stage::Done;
  }

  const BrushMask& mask_;
  size_t most_;
  double peak_ = 0.0, limit_ = 0.0, audible_ = 0.0, between_ = 1.0;
  std::optional<Grid> grid_, closer_;
  Seeder seeder_;
  Solver solver_;
  Fewest fewest_;
  std::vector<Bell> loose_, free_, trial_, kept_, best_, closed_;
  Error looseError_, freeError_, keptError_, closedError_;
  double freeCost_ = 0.0, heard_ = 0.0;
  int heardTo_ = 0;
  int slice_ = 0;
  int mended_ = 0;
  bool closing_ = false;
  double share_ = 0.0;
  size_t line_ = 0, band_ = 0, cut_ = 0;
  std::vector<std::vector<double>> gains_;  // per band: at every slice of the mask
  std::vector<float> paint_, miss_, slopes_;
  std::vector<Breakpoint> samples_;
  std::vector<size_t> cuts_;
  Stage stage_ = Stage::Done;
};

BrushFitJob::BrushFitJob(const BrushMask& mask, const BrushFitOptions& options) : work_(std::make_unique<Work>(mask, options)) {}
BrushFitJob::~BrushFitJob() = default;
BrushFitJob::BrushFitJob(BrushFitJob&&) noexcept = default;
BrushFitJob& BrushFitJob::operator=(BrushFitJob&&) noexcept = default;

bool BrushFitJob::step(double ms) {
  using Clock = std::chrono::steady_clock;
  if (!(ms < 1e6)) return work_->step({{}, true});
  return work_->step({Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(std::max(0.0, ms))), false});
}
BrushFit BrushFitJob::take() { return std::move(work_->out); }

BrushFit fitBrush(const BrushMask& mask, const BrushFitOptions& options) {
  BrushFitJob job(mask, options);
  (void)job.step(std::numeric_limits<double>::infinity());
  return job.take();
}

BrushError brushError(const BrushMask& mask, const BrushFit& fit) {
  BrushError out;
  if (mask.empty()) return out;
  Grid grid(mask, 1, 1);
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
