// The convolution engine (CV.1): pq/dsp/convolve.h.

#include "pq/dsp/convolve.h"

#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <numbers>

#include <pffft/pffft.h>

#include "pq/dsp/resample.h"

namespace pq::dsp {

namespace {

constexpr uint32_t B = kConvBlock;
constexpr uint32_t kFadeChunk = 256;
constexpr uint32_t kLevel0Partitions = 7;  // taps [B, 8B): level 1 (4B) may start at 2 · 4B
constexpr uint32_t kLevelPartitions = 6;   // level l ≥ 1: [2P, 8P): the next (4P) starts at 2 · 4P

enum ItemKind : uint8_t { kFwd = 0, kMac = 1, kInv = 2 };

// Estimated cost units (convolve.h "The algorithm"): an FFT of n reals, a multiply-add of n floats.
double fftCost(uint32_t n) noexcept { return 0.5 * n * std::log2(static_cast<double>(n)); }
double macCost(uint32_t n) noexcept { return static_cast<double>(n); }

// SW.J4: every float of p[0, n) is ±0 (n a multiple of 8).
bool allZero(const float* p, size_t n) noexcept {
  const __m256i mag = _mm256_set1_epi32(0x7FFFFFFF);
  __m256i acc = _mm256_setzero_si256();
  for (size_t i = 0; i < n; i += 8)
    acc = _mm256_or_si256(acc, _mm256_and_si256(_mm256_castps_si256(_mm256_loadu_ps(p + i)), mag));
  return _mm256_testz_si256(acc, acc) != 0;
}

// SW.J4 (convolve.h "FFT"): Y = (first ? 0 : Y) + w·Σ_k X[k]·H[k], m spectra of N floats in PFFFT's real unordered layout:
// blocks of 8 floats [4 re | 4 im], block 0's element 0 holding DC (re) and Nyquist (im), each real. Per block,
// A = Σ x·h = [Σ xr·hr | Σ xi·hi] and C = Σ x·swap(h) = [Σ xr·hi | Σ xi·hr]; re = A.lo − A.hi, im = C.lo + C.hi; DC and
// Nyquist are A.lo[0] and A.hi[0]. RT-safe.
// Four blocks (32 floats; N is a multiple: N = 2P ≥ 128) per partition step: eight independent accumulators, the
// partition's two pointers loaded once per 32 floats.
void macFused(const float* const* X, const float* const* H, uint32_t m, float* Y, size_t N, bool first,
              float w) noexcept {
  const __m256 sign = _mm256_setr_ps(-w, -w, -w, -w, w, w, w, w), wv = _mm256_set1_ps(w);
  // DC and Nyquist (element 0 of block 0's re and im halves): real products, patched in after the vector pass.
  float dc = 0.0f, ny = 0.0f;
  for (uint32_t k = 0; k < m; ++k) {
    dc = std::fma(X[k][0], H[k][0], dc);
    ny = std::fma(X[k][4], H[k][4], ny);
  }
  dc = first ? dc * w : std::fma(dc, w, Y[0]);
  ny = first ? ny * w : std::fma(ny, w, Y[4]);
  for (size_t o = 0; o < N; o += 32) {
    __m256 a0 = _mm256_setzero_ps(), c0 = a0, a1 = a0, c1 = a0, a2 = a0, c2 = a0, a3 = a0, c3 = a0;
    for (uint32_t k = 0; k < m; ++k) {
      const float* x = X[k] + o;
      const float* h = H[k] + o;
      const __m256 x0 = _mm256_load_ps(x), x1 = _mm256_load_ps(x + 8), x2 = _mm256_load_ps(x + 16),
                   x3 = _mm256_load_ps(x + 24);
      const __m256 h0 = _mm256_load_ps(h), h1 = _mm256_load_ps(h + 8), h2 = _mm256_load_ps(h + 16),
                   h3 = _mm256_load_ps(h + 24);
      a0 = _mm256_fmadd_ps(x0, h0, a0);
      a1 = _mm256_fmadd_ps(x1, h1, a1);
      a2 = _mm256_fmadd_ps(x2, h2, a2);
      a3 = _mm256_fmadd_ps(x3, h3, a3);
      c0 = _mm256_fmadd_ps(x0, _mm256_permute2f128_ps(h0, h0, 0x01), c0);
      c1 = _mm256_fmadd_ps(x1, _mm256_permute2f128_ps(h1, h1, 0x01), c1);
      c2 = _mm256_fmadd_ps(x2, _mm256_permute2f128_ps(h2, h2, 0x01), c2);
      c3 = _mm256_fmadd_ps(x3, _mm256_permute2f128_ps(h3, h3, 0x01), c3);
    }
    auto put = [&](float* y, __m256 a, __m256 c) noexcept {
      const __m256 r = _mm256_fmadd_ps(_mm256_permute2f128_ps(a, c, 0x31), sign,
                                       _mm256_mul_ps(_mm256_permute2f128_ps(a, c, 0x20), wv));
      _mm256_store_ps(y, first ? r : _mm256_add_ps(_mm256_load_ps(y), r));
    };
    put(Y + o, a0, c0);
    put(Y + o + 8, a1, c1);
    put(Y + o + 16, a2, c2);
    put(Y + o + 24, a3, c3);
  }
  Y[0] = dc;
  Y[4] = ny;
}

}  // namespace

// ---- IR preparation ----------------------------------------------------------------------------------------------------

void normaliseIr(ConvIr& ir) {
  if (ir.channels == 0) return;
  double e = 0.0;
  for (uint32_t c = 0; c < ir.channels; ++c)
    for (const float v : ir.ch[c]) e += static_cast<double>(v) * v;
  e /= ir.channels;
  if (!(e > 0.0) || !std::isfinite(e)) {
    ir.channels = 0;
    ir.ch[0].clear();
    ir.ch[1].clear();
    return;
  }
  const double g = std::sqrt(kConvEnergy / e);
  for (uint32_t c = 0; c < ir.channels; ++c)
    for (float& v : ir.ch[c]) v = static_cast<float>(v * g);
}

ConvIr prepareIr(const float* const* in, uint32_t channels, uint32_t frames, double fileRate, double engineRate,
                 const ConvPrep& prep) {
  ConvIr ir;
  ir.rate = engineRate;
  const uint32_t ch = std::min(channels, 2u);
  if (ch == 0 || frames == 0 || in == nullptr || !(fileRate > 0.0) || !(engineRate > 0.0)) return ir;
  // Trim (file frames).
  const double startF = std::isfinite(prep.start) ? std::max(prep.start, 0.0) * fileRate : 0.0;
  uint32_t s0 = static_cast<uint32_t>(std::min<double>(std::round(startF), frames));
  uint32_t n = frames - s0;
  if (prep.length > 0.0 && std::isfinite(prep.length))
    n = static_cast<uint32_t>(std::min<double>(n, std::max(1.0, std::round(prep.length * fileRate))));
  if (n == 0) return ir;
  const double stretch = std::isfinite(prep.stretch) ? std::clamp(prep.stretch, 0.5, 2.0) : 1.0;
  const double step = fileRate / (engineRate * stretch);  // source frames per prepared frame
  const double maxOut = kConvMaxSeconds * engineRate;
  const uint32_t outFrames = static_cast<uint32_t>(std::min(maxOut, std::ceil(static_cast<double>(n) / step)));
  const bool copy = std::abs(step - 1.0) < 1e-12;  // same rate, no stretch: a copy
  const SincTable* t = copy ? nullptr : &prepareSincTable(ResampleQuality::High, sincStretchQ(step));
  // Only the source the kept output reads (the 20 s cap): its frames plus the resampler's taps past the last one; with
  // Reverse the kept part plays from its right end, so the right end is what stays.
  const double need = std::ceil(static_cast<double>(outFrames) * step) + 1.0 + (copy ? 0.0 : t->taps + t->center);
  if (need < n) {
    const auto n2 = static_cast<uint32_t>(need);
    if (prep.reverse) s0 += n - n2;
    n = n2;
  }
  ir.channels = ch;
  for (uint32_t c = 0; c < ch; ++c) ir.ch[c].assign(outFrames, 0.0f);
  if (copy) {
    for (uint32_t c = 0; c < ch; ++c)
      for (uint32_t i = 0; i < outFrames; ++i)
        ir.ch[c][i] = in[c][prep.reverse ? s0 + n - 1 - i : s0 + i];
  } else {
    const uint32_t pad = t->taps + t->center + 16;
    std::vector<float> src[2];
    for (uint32_t c = 0; c < ch; ++c) {
      src[c].assign(static_cast<size_t>(n) + 2 * pad, 0.0f);
      for (uint32_t i = 0; i < n; ++i) src[c][pad + i] = in[c][prep.reverse ? s0 + n - 1 - i : s0 + i];
    }
    std::vector<float> scratch(ch == 1 ? outFrames : 0, 0.0f);
    const float* ins[2] = {src[0].data(), ch > 1 ? src[1].data() : src[0].data()};
    float* outs[2] = {ir.ch[0].data(), ch > 1 ? ir.ch[1].data() : scratch.data()};
    const auto step32 = static_cast<int64_t>(std::llround(step * 4294967296.0));
    sincResample(*t, ins, ch, static_cast<int64_t>(pad) << 32, step32, outFrames, nullptr, 1.0f, outs);
  }
  if (prep.decay > 0.0 && prep.decay < kConvMaxSeconds) {  // (≥ kConvMaxSeconds: none, CV.2's knob top)
    // exp(k·i) as a running product (double: no drift that matters over 20 s).
    const double r = std::exp(-std::log(1000.0) / (prep.decay * engineRate));
    for (uint32_t c = 0; c < ch; ++c) {
      double g = 1.0;
      for (uint32_t i = 0; i < outFrames; ++i, g *= r) ir.ch[c][i] = static_cast<float>(ir.ch[c][i] * g);
    }
  }
  // Trailing exact zeros cost CPU and change nothing.
  size_t len = outFrames;
  while (len > 0 && std::all_of(ir.ch, ir.ch + ch, [&](const std::vector<float>& v) { return v[len - 1] == 0.0f; })) --len;
  for (uint32_t c = 0; c < ch; ++c) ir.ch[c].resize(len);
  normaliseIr(ir);
  return ir;
}

// ---- The engine ----------------------------------------------------------------------------------------------------------

std::shared_ptr<const ConvKernel> ConvKernel::build(const ConvIr& ir, uint32_t maxPartition, bool spread) {
  std::shared_ptr<ConvKernel> e(new ConvKernel());
  uint32_t maxP = B;
  while (maxP * 2 <= std::max(maxPartition, B)) maxP *= 2;
  e->rate_ = ir.rate;
  e->irChannels_ = ir.frames() > 0 ? std::min(ir.channels, 2u) : 0u;
  e->irFrames_ = e->irChannels_ > 0 ? ir.frames() : 0u;
  const uint32_t hch = std::max(e->irChannels_, 1u);
  const uint32_t L = e->irFrames_;
  auto tap = [&](uint32_t c, uint32_t i) { return i < L ? ir.ch[c][i] : 0.0f; };
  e->head_ = AlignedBuffer<float>(static_cast<size_t>(hch) * B);
  for (uint32_t c = 0; c < e->irChannels_; ++c)
    for (uint32_t i = 0; i < B; ++i) e->head_[c * B + i] = tap(c, i);
  // The levels.
  uint32_t S = B, P = B, used = B;
  for (uint32_t l = 0; S < L; ++l) {
    const uint32_t need = (L - S + P - 1) / P;
    const uint32_t K = P == maxP ? need : std::min(need, l == 0 ? kLevel0Partitions : kLevelPartitions);
    Level lv;
    lv.P = P;
    lv.S = S;
    lv.K = K;
    lv.T = l == 0 || !spread ? 1u : P / B;
    lv.setup = pffft_new_setup(static_cast<int>(2 * P), PFFFT_REAL);
    const size_t N = 2 * static_cast<size_t>(P);
    lv.H = AlignedBuffer<float>(static_cast<size_t>(K) * hch * N);
    AlignedBuffer<float> seg(N), work(N);
    const float scale = 1.0f / static_cast<float>(N);
    for (uint32_t k = 0; k < K; ++k)
      for (uint32_t c = 0; c < e->irChannels_; ++c) {
        for (uint32_t i = 0; i < P; ++i) seg[i] = tap(c, S + k * P + i) * scale;
        std::fill(seg.data() + P, seg.data() + N, 0.0f);
        pffft_transform(lv.setup, seg.data(), lv.H.data() + (static_cast<size_t>(k) * hch + c) * N, work.data(), PFFFT_FORWARD);
      }
    // One period's work, cut into T ticks by estimated cost (the midpoint rule: order kept, every tick near the mean).
    // The older spectra's multiply-adds first (they need nothing of this period), then this window's forward transforms,
    // its own multiply-add, the inverse transforms: a level's FFTs land late in its period, away from the boundary
    // where every smaller level's period starts too.
    for (uint16_t k = 1; k < K; ++k)
      for (uint8_t c = 0; c < 2; ++c) lv.items.push_back({kMac, c, k});
    for (uint8_t c = 0; c < 2; ++c) lv.items.push_back({kFwd, c, 0});
    for (uint8_t c = 0; c < 2; ++c) lv.items.push_back({kMac, c, 0});
    for (uint8_t c = 0; c < 2; ++c) lv.items.push_back({kInv, c, 0});
    std::vector<double> cost;
    double total = 0.0;
    for (const Item& it : lv.items) {
      cost.push_back(it.kind == kMac ? macCost(static_cast<uint32_t>(N)) : fftCost(static_cast<uint32_t>(N)) + (it.kind == kInv ? P : 0));
      total += cost.back();
    }
    lv.tickEnd.assign(lv.T, 0);
    double cum = 0.0;
    for (size_t i = 0; i < lv.items.size(); ++i) {
      const auto t = std::min<uint32_t>(lv.T - 1, static_cast<uint32_t>((cum + 0.5 * cost[i]) / total * lv.T));
      for (uint32_t u = t; u < lv.T; ++u) lv.tickEnd[u] = static_cast<uint32_t>(i + 1);
      cum += cost[i];
    }
    e->levels_.push_back(std::move(lv));
    used = std::max(used, S + (K + 1) * P);
    S += K * P;
    if (P < maxP) P = std::min(4 * P, maxP);  // (S = 8 · the old P ≥ 2 · the new one)
  }
  e->pmax_ = e->levels_.empty() ? B : e->levels_.back().P;
  e->R_ = std::bit_ceil(3 * e->pmax_ + 2 * B);
  uint32_t ahead = 2 * B;  // the output ring holds what the levels add ahead of the read: up to S frames
  for (const Level& lv : e->levels_) ahead = std::max(ahead, lv.S + 2 * B);
  e->A_ = std::bit_ceil(ahead);
  e->tail_ = L == 0 ? 0u : used + B;
  // SI.1: a unit impulse at tap d on every channel, nothing else (a flat Stereo Imager curve: d = 0 in Minimum mode,
  // its latency in Linear mode): a pure delay, run as one — the input bit for bit, d frames late, on a ring of its own.
  bool unit = L > 0;
  for (uint32_t c = 0; c < e->irChannels_ && unit; ++c) {
    for (uint32_t i = 0; i + 1 < L && unit; ++i) unit = ir.ch[c][i] == 0.0f;
    unit = unit && ir.ch[c][L - 1] == 1.0f;
  }
  if (unit) {
    e->delay_ = static_cast<int32_t>(L - 1);
    e->delayMask_ = std::bit_ceil(L) - 1;
    e->tail_ = L;
  }
  return e;
}

ConvKernel::~ConvKernel() {
  for (Level& L : levels_)
    if (L.setup != nullptr) pffft_destroy_setup(L.setup);
}

size_t ConvKernel::bytes() const noexcept {
  size_t n = head_.size();
  for (const Level& L : levels_) n += L.H.size();
  return n * sizeof(float);
}

std::unique_ptr<ConvEngine> ConvEngine::build(const ConvIr& ir, uint32_t maxPartition, bool spread) {
  return build(ConvKernel::build(ir, maxPartition, spread));
}

bool ConvFamily::valid() const noexcept {
  if (kernels.empty() || entries.empty()) return false;
  for (const Entry& e : entries)
    if (e.kernel >= kernels.size() || kernels[e.kernel] == nullptr) return false;
  if (entries.size() == 1) return !entries[0].swap || kernels[entries[0].kernel]->irChannels_ == 2;
  const ConvKernel& a = *kernels[0];
  for (const auto& k : kernels) {
    if (k->irChannels_ != 2 || k->delay_ >= 0 || k->irFrames_ != a.irFrames_ || k->levels_.size() != a.levels_.size()) return false;
    for (size_t l = 0; l < a.levels_.size(); ++l) {
      const ConvKernel::Level &x = k->levels_[l], &y = a.levels_[l];
      if (x.P != y.P || x.S != y.S || x.K != y.K || x.T != y.T) return false;
    }
  }
  return true;
}

std::unique_ptr<ConvEngine> ConvEngine::build(std::shared_ptr<const ConvFamily> family) {
  if (family == nullptr || !family->valid()) return nullptr;
  std::unique_ptr<ConvEngine> e = build(family->kernels[family->entries[0].kernel]);
  e->nEnt_ = static_cast<uint32_t>(family->entries.size());
  e->swapA_ = family->entries[0].swap;
  e->headMix_ = AlignedBuffer<float>(2 * static_cast<size_t>(B));
  e->fam_ = std::move(family);
  e->setBlend(0.0f);
  return e;
}

void ConvEngine::setBlend(float pos) noexcept {  // RT-safe
  if (pos == posNow_ || fam_ == nullptr) return;
  posNow_ = pos;
  const float top = static_cast<float>(nEnt_ - 1);
  const float x = pos >= 0.0f ? (pos <= top ? pos : top) : 0.0f;  // (NaN: 0)
  const auto i = static_cast<uint32_t>(x);
  const float a = i + 1 < nEnt_ ? x - static_cast<float>(i) : 0.0f;
  const ConvFamily::Entry* ent = fam_->entries.data();
  ka_ = fam_->kernels[ent[i].kernel].get();
  swapA_ = ent[i].swap;
  if (!(a > 0.0f)) {
    kb_ = nullptr;
    wb_ = 0.0f;
    return;
  }
  kb_ = fam_->kernels[ent[i + 1].kernel].get();
  swapB_ = ent[i + 1].swap;
  wb_ = a;
  for (uint32_t c = 0; c < 2; ++c) {
    const float* ha = ka_->head_.data() + static_cast<size_t>(swapA_ ? 1 - c : c) * B;
    const float* hb = kb_->head_.data() + static_cast<size_t>(swapB_ ? 1 - c : c) * B;
    float* m = headMix_.data() + static_cast<size_t>(c) * B;
    for (uint32_t k = 0; k < B; ++k) m[k] = ha[k] + a * (hb[k] - ha[k]);
  }
}

std::unique_ptr<ConvEngine> ConvEngine::build(std::shared_ptr<const ConvKernel> kernel) {
  std::unique_ptr<ConvEngine> e(new ConvEngine());
  const ConvKernel& k = *kernel;
  e->levels_.resize(k.levels_.size());
  for (size_t i = 0; i < k.levels_.size(); ++i) {
    const ConvKernel::Level& kl = k.levels_[i];
    const size_t N = 2 * static_cast<size_t>(kl.P);
    Level& lv = e->levels_[i];
    lv.X = AlignedBuffer<float>(static_cast<size_t>(kl.K) * 2 * N);
    lv.Y = AlignedBuffer<float>(2 * N);
    lv.Tm = AlignedBuffer<float>(2 * N);
    lv.live = AlignedBuffer<uint8_t>(static_cast<size_t>(kl.K) * 2);
    std::fill(lv.live.data(), lv.live.data() + lv.live.size(), uint8_t{0});
    lv.tick = kl.T;  // idle until its first boundary
  }
  e->R_ = k.R_;
  e->A_ = k.A_;
  e->irChannels_ = k.irChannels_;
  e->tail_ = k.tail_;
  e->in_ = AlignedBuffer<float>(2 * 2 * static_cast<size_t>(e->R_));
  e->acc_ = AlignedBuffer<float>(2 * static_cast<size_t>(e->A_));
  e->work_ = AlignedBuffer<float>(2 * static_cast<size_t>(k.pmax_));
  e->fade_ = AlignedBuffer<float>(2 * kFadeChunk);
  e->delay_ = k.delay_;
  e->delayMask_ = k.delayMask_;
  if (k.delay_ >= 0) {
    e->delayRing_ = AlignedBuffer<float>(2 * static_cast<size_t>(e->delayMask_ + 1));
    std::fill(e->delayRing_.data(), e->delayRing_.data() + e->delayRing_.size(), 0.0f);
  }
  e->ka_ = kernel.get();
  e->k_ = std::move(kernel);
  return e;
}

ConvEngine::~ConvEngine() { delete prev_.load(std::memory_order_acquire); }

size_t ConvEngine::historyBytes() const noexcept {
  size_t n = in_.size() + acc_.size() + work_.size() + fade_.size() + delayRing_.size() + headMix_.size();
  size_t bytes = 0;
  for (const Level& L : levels_) n += L.X.size() + L.Y.size() + L.Tm.size(), bytes += L.live.size();
  return n * sizeof(float) + bytes;
}

void ConvEngine::reset() noexcept {  // RT-safe
  std::fill(delayRing_.data(), delayRing_.data() + delayRing_.size(), 0.0f);
  std::fill(in_.data(), in_.data() + in_.size(), 0.0f);
  std::fill(acc_.data(), acc_.data() + acc_.size(), 0.0f);
  for (size_t i = 0; i < levels_.size(); ++i) {
    Level& L = levels_[i];
    std::fill(L.X.data(), L.X.data() + L.X.size(), 0.0f);
    std::fill(L.Y.data(), L.Y.data() + L.Y.size(), 0.0f);
    std::fill(L.live.data(), L.live.data() + L.live.size(), uint8_t{0});
    L.started[0] = L.started[1] = 0;
    L.slot = 0;
    L.tick = k_->levels_[i].T;
    L.windowEnd = 0;
  }
  now_ = 0;
}

void ConvEngine::setSwap(uint32_t warmFrames, uint32_t fadeFrames, bool linear) noexcept {
  warm_ = warmFrames;
  fadeLen_ = std::max(fadeFrames, 1u);
  linear_ = linear;
}

void ConvEngine::adoptPrevious(ConvEngine* prev) noexcept {
  prev_.store(prev, std::memory_order_release);
  fadePos_ = 0;
  fadeDone_.store(prev == nullptr, std::memory_order_release);
}

ConvEngine* ConvEngine::takeFadedPrevious() noexcept {
  if (!fadeDone_.load(std::memory_order_acquire)) return nullptr;
  return prev_.exchange(nullptr, std::memory_order_acq_rel);
}

void ConvEngine::headFir(uint32_t c, uint64_t t0, float* out, uint32_t n) noexcept {  // RT-safe
  // x[t0 + i − k] = p[(B − 1) + i − k]: the window [t0 − B + 1, t0 + n) is contiguous in the mirrored ring.
  const float* p = in_.data() + static_cast<size_t>(c) * 2 * R_ + ((t0 - (B - 1)) & (R_ - 1)) + (B - 1);
  const float* h = wb_ > 0.0f ? headMix_.data() + static_cast<size_t>(c) * B
                              : ka_->head_.data() + static_cast<size_t>(irChannels_ == 2 ? (swapA_ ? 1 - c : c) : 0) * B;
  // SW.J4: each output one multiply-add chain over the taps in order (k = 0 … B − 1). 64 outputs at a time keep their
  // eight vector sums in registers, so a tap is broadcast once per 64 outputs (the loads were the bound: a broadcast and
  // a window load per multiply-add); the remainder, eight and then one at a time, the same chain: any split of the
  // frames gives the same bits.
  uint32_t i = 0;
  for (; i + 64 <= n; i += 64) {
    const float* q = p + i;
    __m256 a0 = _mm256_setzero_ps(), a1 = a0, a2 = a0, a3 = a0, a4 = a0, a5 = a0, a6 = a0, a7 = a0;
    for (uint32_t k = 0; k < B; ++k) {
      const __m256 hk = _mm256_broadcast_ss(h + k);
      const float* r = q - k;
      a0 = _mm256_fmadd_ps(hk, _mm256_loadu_ps(r), a0);
      a1 = _mm256_fmadd_ps(hk, _mm256_loadu_ps(r + 8), a1);
      a2 = _mm256_fmadd_ps(hk, _mm256_loadu_ps(r + 16), a2);
      a3 = _mm256_fmadd_ps(hk, _mm256_loadu_ps(r + 24), a3);
      a4 = _mm256_fmadd_ps(hk, _mm256_loadu_ps(r + 32), a4);
      a5 = _mm256_fmadd_ps(hk, _mm256_loadu_ps(r + 40), a5);
      a6 = _mm256_fmadd_ps(hk, _mm256_loadu_ps(r + 48), a6);
      a7 = _mm256_fmadd_ps(hk, _mm256_loadu_ps(r + 56), a7);
    }
    _mm256_storeu_ps(out + i, a0);
    _mm256_storeu_ps(out + i + 8, a1);
    _mm256_storeu_ps(out + i + 16, a2);
    _mm256_storeu_ps(out + i + 24, a3);
    _mm256_storeu_ps(out + i + 32, a4);
    _mm256_storeu_ps(out + i + 40, a5);
    _mm256_storeu_ps(out + i + 48, a6);
    _mm256_storeu_ps(out + i + 56, a7);
  }
  for (; i + 8 <= n; i += 8) {
    const float* q = p + i;
    __m256 a = _mm256_setzero_ps();
    for (uint32_t k = 0; k < B; ++k) a = _mm256_fmadd_ps(_mm256_broadcast_ss(h + k), _mm256_loadu_ps(q - k), a);
    _mm256_storeu_ps(out + i, a);
  }
  for (; i < n; ++i) {
    const float* q = p + i;
    float a = 0.0f;
    for (uint32_t k = 0; k < B; ++k) a = std::fma(h[k], *(q - k), a);
    out[i] = a;
  }
}

// A forward or inverse transform (the multiply-adds run as runs: macRun).
void ConvEngine::runItem(const ConvKernel::Level& K, Level& L, const Item& it) noexcept {  // RT-safe
  const size_t N = 2 * static_cast<size_t>(K.P);
  float* Y = L.Y.data() + it.ch * N;
  switch (it.kind) {
    case kFwd: {
      const float* src = in_.data() + static_cast<size_t>(it.ch) * 2 * R_ + ((L.windowEnd - 2 * K.P) & (R_ - 1));
      // SW.J4: a window of exact zeros (±0) has the zero spectrum: no transform, and its multiply-adds add nothing.
      const bool live = !allZero(src, N);
      L.live[static_cast<size_t>(L.slot) * 2 + it.ch] = live ? 1 : 0;
      if (live) pffft_transform(K.setup, src, L.X.data() + (static_cast<size_t>(L.slot) * 2 + it.ch) * N, work_.data(), PFFFT_FORWARD);
      break;
    }
    default: {
      if (L.started[it.ch] == 0) break;  // SW.J4: no term this period: Y is 0, so is its transform
      float* T = L.Tm.data() + it.ch * N;
      pffft_transform(K.setup, Y, T, work_.data(), PFFFT_BACKWARD);
      // The valid half, for the times [windowEnd − P + S, windowEnd + S) (a multiple of P: no wrap in the ring).
      float* acc = acc_.data() + static_cast<size_t>(it.ch) * A_ + ((L.windowEnd - K.P + K.S) & (A_ - 1));
      const float* v = T + K.P;
      for (uint32_t i = 0; i < K.P; i += 8)
        _mm256_storeu_ps(acc + i, _mm256_add_ps(_mm256_loadu_ps(acc + i), _mm256_load_ps(v + i)));
      break;
    }
  }
}

void ConvEngine::macRun(const ConvKernel::Level& K, size_t level, Level& L, const Item* items,
                        uint32_t n) noexcept {  // RT-safe
  const size_t N = 2 * static_cast<size_t>(K.P);
  const uint32_t hch = std::max(irChannels_, 1u);
  constexpr uint32_t kChunk = 16;  // spectra per pass (a non-spread level may run all of its partitions in one tick)
  for (uint32_t ch = 0; ch < 2; ++ch) {
    float* Y = L.Y.data() + ch * N;
    // The entry's spectra for this channel's items (BR.AA: a blend runs entry a weighted 1 − wb_, then b weighted wb_).
    auto pass = [&](const ConvKernel* kern, bool swap, float w) noexcept {
      const float* X[kChunk];
      const float* H[kChunk];
      const ConvKernel::Level& KL = kern->levels_[level];
      const uint32_t hc = hch == 2 ? (swap ? 1u - ch : ch) : 0u;
      uint32_t m = 0;
      auto flush = [&]() noexcept {
        macFused(X, H, m, Y, N, L.started[ch] == 0, w);  // the period's first term writes Y
        L.started[ch] = 1;
        m = 0;
      };
      for (uint32_t i = 0; i < n; ++i) {
        const Item& it = items[i];
        const uint32_t xs = (L.slot + K.K - it.k) % K.K;
        if (it.ch != ch || L.live[static_cast<size_t>(xs) * 2 + ch] == 0) continue;  // (a zero spectrum adds nothing)
        X[m] = L.X.data() + (static_cast<size_t>(xs) * 2 + ch) * N;
        H[m] = KL.H.data() + (static_cast<size_t>(it.k) * hch + hc) * N;
        if (++m == kChunk) flush();
      }
      if (m != 0) flush();
    };
    if (wb_ > 0.0f) {
      pass(ka_, swapA_, 1.0f - wb_);
      pass(kb_, swapB_, wb_);
    } else {
      pass(ka_, swapA_, 1.0f);
    }
  }
}

void ConvEngine::tick() noexcept {  // RT-safe
  const uint64_t t = now_;
  const ConvKernel::Level* kernel = k_->levels_.data();
  for (size_t l = 0; l < levels_.size(); ++l) {
    const ConvKernel::Level& K = kernel[l];
    Level& L = levels_[l];
    if (t % K.P == 0) {  // a window ends: a new period
      L.windowEnd = t;
      L.slot = L.slot + 1 == K.K ? 0 : L.slot + 1;
      L.started[0] = L.started[1] = 0;
      L.tick = 0;
    }
    if (L.tick >= K.T) continue;
    const uint32_t from = L.tick == 0 ? 0u : K.tickEnd[L.tick - 1], to = K.tickEnd[L.tick];
    for (uint32_t i = from; i < to;) {
      if (K.items[i].kind == kMac) {  // SW.J4: the run of multiply-adds as one pass per channel
        uint32_t j = i + 1;
        while (j < to && K.items[j].kind == kMac) ++j;
        macRun(K, l, L, K.items.data() + i, j - i);
        i = j;
      } else {
        runItem(K, L, K.items[i]);
        ++i;
      }
    }
    ++L.tick;
  }
}

void ConvEngine::process(const float* inL, const float* inR, float* outL, float* outR, uint32_t frames, const float* pos,
                         uint32_t posStride) noexcept {  // RT-safe
  if (irChannels_ == 0) {
    std::fill(outL, outL + frames, 0.0f);
    std::fill(outR, outR + frames, 0.0f);
    return;
  }
  if (delay_ == 0) {
    std::memcpy(outL, inL, frames * sizeof(float));
    std::memcpy(outR, inR, frames * sizeof(float));
    return;
  }
  if (delay_ > 0) {
    const auto d = static_cast<uint32_t>(delay_), mask = delayMask_;
    float* rl = delayRing_.data();
    float* rr = rl + mask + 1;
    auto w = static_cast<uint32_t>(now_);
    for (uint32_t i = 0; i < frames; ++i, ++w) {  // (the ring holds more than d frames: read before the write)
      outL[i] = rl[(w - d) & mask];
      outR[i] = rr[(w - d) & mask];
      rl[w & mask] = inL[i];
      rr[w & mask] = inR[i];
    }
    now_ += frames;
    return;
  }
  const float* in[2] = {inL, inR};
  float* out[2] = {outL, outR};
  uint32_t done = 0;
  while (done < frames) {
    const auto phase = static_cast<uint32_t>(now_ & (B - 1));
    const uint32_t n = std::min(frames - done, B - phase);
    if (pos != nullptr && nEnt_ > 1) setBlend(pos[static_cast<size_t>(done) * posStride]);  // BR.AA: once per tick
    const auto w = static_cast<uint32_t>(now_ & (R_ - 1));
    for (uint32_t c = 0; c < 2; ++c) {
      float* ring = in_.data() + static_cast<size_t>(c) * 2 * R_;
      std::memcpy(ring + w, in[c] + done, n * sizeof(float));
      std::memcpy(ring + w + R_, in[c] + done, n * sizeof(float));
      float* o = out[c] + done;
      headFir(c, now_, o, n);
      float* acc = acc_.data() + static_cast<size_t>(c) * A_ + (now_ & (A_ - 1));
      uint32_t i = 0;
      for (; i + 8 <= n; i += 8) {
        _mm256_storeu_ps(o + i, _mm256_add_ps(_mm256_loadu_ps(o + i), _mm256_loadu_ps(acc + i)));
        _mm256_storeu_ps(acc + i, _mm256_setzero_ps());
      }
      for (; i < n; ++i) {
        o[i] += acc[i];
        acc[i] = 0.0f;
      }
    }
    now_ += n;
    done += n;
    if ((now_ & (B - 1)) == 0) tick();
  }
}

uint32_t ConvEngine::run(const float* inL, const float* inR, float* outL, float* outR, uint32_t frames, const float* pos,
                         uint32_t posStride) noexcept {  // RT-safe
  ConvEngine* p = prev_.load(std::memory_order_acquire);
  if (p == nullptr || fadeDone_.load(std::memory_order_relaxed)) {
    process(inL, inR, outL, outR, frames, pos, posStride);
    return tail_;
  }
  float* fl = fade_.data();
  float* fr = fade_.data() + kFadeChunk;
  // warm_ frames of the old engine alone (this one runs unheard: its history fills), then the crossfade over fadeLen_:
  // equal power (two different reverbs), or linear (SI.1: two filters of the same signal).
  const double step = 1.0 / fadeLen_;
  const uint32_t total = warm_ + fadeLen_;
  for (uint32_t done = 0; done < frames;) {
    const uint32_t n = std::min(frames - done, kFadeChunk);
    const float* pd = pos != nullptr ? pos + static_cast<size_t>(done) * posStride : nullptr;
    process(inL + done, inR + done, outL + done, outR + done, n, pd, posStride);
    p->process(inL + done, inR + done, fl, fr, n, pd, posStride);
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t at = fadePos_ + i;
      if (at >= total) {
        // the old engine is out: its share is 0
      } else if (at < warm_) {
        outL[done + i] = fl[i];
        outR[done + i] = fr[i];
      } else {
        const double t = (at - warm_ + 0.5) * step;
        float gn, go;
        if (linear_) {
          gn = static_cast<float>(t);
          go = static_cast<float>(1.0 - t);
        } else {
          const double th = t * (std::numbers::pi / 2.0);
          gn = static_cast<float>(std::sin(th));
          go = static_cast<float>(std::cos(th));
        }
        outL[done + i] = gn * outL[done + i] + go * fl[i];
        outR[done + i] = gn * outR[done + i] + go * fr[i];
      }
    }
    fadePos_ = std::min(fadePos_ + n, total);
    done += n;
  }
  if (fadePos_ >= total) fadeDone_.store(true, std::memory_order_release);
  return std::max(tail_, p->tail_);
}

}  // namespace pq::dsp
