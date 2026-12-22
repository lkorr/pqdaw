// The Wavetable face's display model (TMM.7). See wavetable_model.h.

#include "wavetable_model.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <numbers>

#include "pq/dsp/frame_table_build.h"
#include "pq/dsp/tables.h"
#include "pq/dsp/wave_warp.h"

namespace pq::views::wt {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr uint32_t kCycle = dsp::kKeyframeCycle;

uint64_t fnv(uint64_t h, const void* p, size_t n) noexcept {
  const auto* b = static_cast<const unsigned char*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
  return h;
}
uint64_t mix(uint64_t h, uint64_t v) noexcept { return fnv(h, &v, sizeof v); }

double wrapPi(double a) noexcept {
  a = std::remainder(a, 2.0 * kPi);
  return a <= -kPi ? a + 2.0 * kPi : a;
}

}  // namespace

void smoothFrame(std::span<const double> x, uint32_t top, std::span<float> out, std::vector<double>& re,
                 std::vector<double>& im) {
  const auto n = static_cast<uint32_t>(x.size());
  const auto m = static_cast<uint32_t>(out.size() - 1);
  re.assign(x.begin(), x.end());
  im.assign(n, 0.0);
  dsp::fftInPlace(re, im, false);  // X_h = Σ x_i e^(−2πihi/n); c_h = X_h / n
  const uint32_t k = std::min({top, m / 2 - 1, n / 2 - 1});
  std::vector<double>& r2 = re;  // reuse: the m-point spectrum is built in the first m bins after saving c_0 … c_k
  std::vector<std::complex<double>> c(k + 1);
  for (uint32_t h = 0; h <= k; ++h) c[h] = {re[h] / n, im[h] / n};
  r2.assign(m, 0.0);
  im.assign(m, 0.0);
  r2[0] = c[0].real();
  for (uint32_t h = 1; h <= k; ++h) {
    const double a = kPi * h / (k + 1);
    const std::complex<double> v = c[h] * (std::sin(a) / a);  // Lanczos σ: the truncated series without its ringing
    r2[h] = v.real();
    im[h] = v.imag();
    r2[m - h] = v.real();
    im[m - h] = -v.imag();
  }
  dsp::fftInPlace(r2, im, true);  // unscaled inverse: the value at phase i / m
  for (uint32_t i = 0; i < m; ++i) out[i] = static_cast<float>(r2[i]);
  out[m] = out[0];
}

// BR.AM: smoothFrame with the forward transform in float (PFFFT's real transform, `fft` of x.size() points): the
// stack's 64 thumbnails and the sounding frame are smoothed again at every step of a modulated control.
void smoothFrameFast(std::span<const double> x, uint32_t top, std::span<float> out, dsp::RealFft& fft, dsp::RealFft& inv,
                     std::vector<float>& xf, std::vector<float>& fre, std::vector<float>& fim, std::vector<float>& sigma) {
  const auto n = static_cast<uint32_t>(x.size());
  const auto m = static_cast<uint32_t>(out.size() - 1);
  xf.resize(n);
  fre.resize(n / 2 + 1);
  fim.resize(n / 2 + 1);
  for (uint32_t i = 0; i < n; ++i) xf[i] = static_cast<float>(x[i]);
  fft.forward(xf.data(), fre.data(), fim.data());
  const uint32_t k = std::min({top, m / 2 - 1, n / 2 - 1});
  // SW.P4: the σ factors (1 / n folded in) kept per (k, n) in the caller's vector (its last two entries: k and n);
  // the inverse in float on the caller's m-point transform (was a double complex FFT with its twiddles' sin / cos
  // computed per call: ~30 % of a thumbnail).
  if (sigma.size() != k + 3 || sigma[k + 1] != static_cast<float>(k) || sigma[k + 2] != static_cast<float>(n)) {
    sigma.assign(k + 3, 0.0f);
    sigma[0] = 1.0f / static_cast<float>(n);
    for (uint32_t h = 1; h <= k; ++h) {
      const double a = kPi * h / (k + 1);
      sigma[h] = static_cast<float>(std::sin(a) / a / n);  // Lanczos σ, as smoothFrame
    }
    sigma[k + 1] = static_cast<float>(k);
    sigma[k + 2] = static_cast<float>(n);
  }
  // In place: fre / fim become the m-point spectrum (m / 2 + 1 bins; harmonics above k zero).
  fre.resize(std::max(n / 2, m / 2) + 1);
  fim.resize(fre.size());
  for (uint32_t h = 0; h <= k; ++h) {
    fre[h] *= sigma[h];
    fim[h] *= sigma[h];
  }
  for (uint32_t h = k + 1; h <= m / 2; ++h) fre[h] = fim[h] = 0.0f;
  inv.inverse(fre.data(), fim.data(), out.data());
  out[m] = out[0];
}

void Model::ensure() const {
  if (denseDirty_) {
    rebuildDense();
    denseDirty_ = false;
    bakeDirty_ = true;
  }
  if (bakeDirty_) {
    rebake();
    bakeDirty_ = false;
  }
}

float Model::gain() const {
  ensure();
  return gain_;
}

std::span<const float> Model::frame(uint32_t f) const {
  ensure();
  if (bakedFrames_.empty()) return {};
  f = std::min(f, frames_ - 1);
  return {bakedFrames_.data() + static_cast<size_t>(f) * (kPoints + 1), kPoints + 1};
}

const Model::Spectrum* Model::spectrumOf(const std::vector<float>& cycle, bool normalise) {
  uint64_t h = fnv(1469598103934665603ull, cycle.data(), cycle.size() * sizeof(float));
  h = mix(h, normalise ? 1u : 0u);
  for (const Spectrum& s : cache_)
    if (s.hash == h) return &s;
  Spectrum s;
  s.hash = h;
  re_.assign(kCycle, 0.0);
  im_.assign(kCycle, 0.0);
  double peak = 0.0;
  for (uint32_t i = 0; i < kCycle && i < cycle.size(); ++i) {
    re_[i] = cycle[i];
    peak = std::max(peak, std::fabs(re_[i]));
  }
  if (normalise && peak > 0.0)
    for (double& v : re_) v /= peak;
  dsp::fftInPlace(re_, im_, false);
  s.c.resize(kHarmonics);
  s.mag.resize(kHarmonics);
  s.arg.resize(kHarmonics);
  for (uint32_t k = 0; k < kHarmonics; ++k) {
    s.c[k] = {re_[k] / kCycle, im_[k] / kCycle};
    s.mag[k] = std::abs(s.c[k]);
    s.arg[k] = std::arg(s.c[k]);
  }
  cache_.push_back(std::move(s));
  return &cache_.back();
}

void Model::morph(double u, uint32_t count, std::complex<double>* out) const {
  const auto& k = data_.keyframes;
  const size_t n = k.size();
  auto copy = [&](size_t i) { std::copy_n(keys_[i]->c.begin(), count, out); };
  if (n == 1 || u <= k.front().position) return copy(0);
  if (u >= k.back().position) return copy(n - 1);
  size_t a = 0;
  while (a + 2 < n && u > k[a + 1].position) ++a;
  const double pa = k[a].position, pb = k[a + 1].position;
  const double t = pb > pa ? (u - pa) / (pb - pa) : 1.0;
  const Spectrum& A = *keys_[a];
  const Spectrum& B = *keys_[a + 1];
  const bool spectral = a >= data_.gaps.size() || data_.gaps[a] == dsp::GapMode::Spectral;
  out[0] = A.c[0] + t * (B.c[0] - A.c[0]);  // DC: linear either way
  if (!spectral) {
    for (uint32_t h = 1; h < count; ++h) out[h] = A.c[h] + t * (B.c[h] - A.c[h]);
    return;
  }
  for (uint32_t h = 1; h < count; ++h) {
    const double m = A.mag[h] + t * (B.mag[h] - A.mag[h]);
    double ph;
    if (A.mag[h] == 0.0) ph = B.arg[h];
    else if (B.mag[h] == 0.0) ph = A.arg[h];
    else {
      double d = wrapPi(B.arg[h] - A.arg[h]);
      if (std::fabs(d) >= kPi - dsp::kOppositePhaseTol) d = kPi;  // exactly opposite: counter-clockwise, as the builder
      ph = A.arg[h] + t * d;
    }
    out[h] = std::polar(m, ph);
  }
}

bool Model::update(const meta::DataPtr& data, const Bake& bake) {
  bool changed = false;
  if (data != ptr_ || !keys_.size()) {
    ptr_ = data;
    ok_ = false;
    if (data) {
      auto parsed = meta::parseWavetableData(*data);
      if (parsed) {
        data_ = std::move(*parsed);
        ok_ = !data_.keyframes.empty();
      }
    }
    if (!ok_) {  // nothing to show: one silent frame
      data_ = {};
      data_.keyframes.push_back({0.0f, std::vector<float>(kCycle, 0.0f)});
    }
    dataHash_ = data ? meta::dataHash(*data) : 0;
    // Spectra: reuse the cached ones by cycle hash, drop the rest.
    std::vector<Spectrum> old;
    old.swap(cache_);
    cache_.reserve(data_.keyframes.size());
    keys_.clear();
    for (const meta::WavetableKeyframe& k : data_.keyframes) {
      uint64_t h = fnv(1469598103934665603ull, k.cycle.data(), k.cycle.size() * sizeof(float));
      h = mix(h, data_.normalise ? 1u : 0u);
      const Spectrum* found = nullptr;
      for (const Spectrum& s : cache_)
        if (s.hash == h) found = &s;
      if (found == nullptr)
        for (Spectrum& s : old)
          if (s.hash == h && !s.c.empty()) {
            cache_.push_back(std::move(s));
            found = &cache_.back();
            break;
          }
      if (found == nullptr) found = spectrumOf(k.cycle, data_.normalise);
      keys_.push_back(found);
    }
    // cache_ never reallocated above (reserved for every keyframe): the pointers hold.
    frames_ = data_.keyframes.size() == 1 ? 1u : std::clamp<uint32_t>(data_.frames, 1u, 256u);
    denseDirty_ = true;  // TMM.16: rendered when first drawn (a face drawing the published table never needs them)
    changed = true;
  }
  if (changed || !(bake == bake_)) {
    bake_ = bake;
    bakeDirty_ = true;
    changed = true;
    for (auto& f : sound_) f.clear();  // TMM.16: computed again when asked for
    sound_.resize(frames_);
  }
  if (changed) {
    uint64_t h = mix(1469598103934665603ull, dataHash_);
    h = mix(h, frames_);
    h = fnv(h, &bake_.fold, sizeof(float));
    h = fnv(h, &bake_.warp, sizeof(float));
    h = fnv(h, &bake_.sync, sizeof(float));
    h = fnv(h, &bake_.pd, sizeof(float));  // WT.3
    h = fnv(h, &bake_.drive, sizeof(float));
    h = fnv(h, &bake_.bias, sizeof(float));
    h = mix(h, bake_.warp != 0.0f ? bake_.warpMode : 0u);
    h = mix(h, data_.removeDc ? 1u : 0u);
    key_ = h | 1u;  // never 0 (0 = a layer shared by the type)
  }
  return changed;
}

void Model::rebuildDense() const {
  dense_.assign(static_cast<size_t>(frames_) * kDisplayCycle, 0.0f);
  std::vector<std::complex<double>> c(kDisplayHarmonics);
  for (uint32_t d = 0; d < frames_; ++d) {
    const double u = frames_ > 1 ? static_cast<double>(d) / (frames_ - 1) : 0.0;
    morph(u, kDisplayHarmonics, c.data());
    re_.assign(kDisplayCycle, 0.0);
    im_.assign(kDisplayCycle, 0.0);
    re_[0] = c[0].real();
    for (uint32_t h = 1; h < kDisplayHarmonics; ++h) {
      const double x = kPi * h / kDisplayHarmonics;
      const double sigma = std::sin(x) / x;  // Lanczos σ: the truncated series without its ringing
      const std::complex<double> v = c[h] * sigma;
      re_[h] = v.real();
      im_[h] = v.imag();
      re_[kDisplayCycle - h] = v.real();
      im_[kDisplayCycle - h] = -v.imag();
    }
    dsp::fftInPlace(re_, im_, true);  // unscaled inverse: x_n = c_0 + 2 Re Σ c_h e^(2πihn/N)
    float* row = dense_.data() + static_cast<size_t>(d) * kDisplayCycle;
    for (uint32_t i = 0; i < kDisplayCycle; ++i) row[i] = static_cast<float>(re_[i]);
  }
}

void Model::rebake() const {
  bakedFrames_.assign(static_cast<size_t>(frames_) * (kPoints + 1), 0.0f);
  const dsp::Shaping sh = bake_.shaping();
  const dsp::ValueShape vs = dsp::valueShape(sh.fold, sh.drive, sh.bias);
  float peak = 0.0f;
  for (uint32_t d = 0; d < frames_; ++d) {
    const float* x = dense_.data() + static_cast<size_t>(d) * kDisplayCycle;
    auto read = [&](double t) {
      t -= std::floor(t);
      const double p = t * kDisplayCycle;
      const auto i = static_cast<uint32_t>(p) % kDisplayCycle;
      const double f = p - std::floor(p);
      return x[i] + f * (x[(i + 1) % kDisplayCycle] - x[i]);
    };
    float* out = bakedFrames_.data() + static_cast<size_t>(d) * (kPoints + 1);
    double mean = 0.0;
    for (uint32_t i = 0; i < kPoints; ++i) {
      const double phi = static_cast<double>(i) / kPoints;
      const dsp::WarpTaps<double> t = dsp::shapedTaps(sh, phi);
      double v = read(t.a);
      if (t.mixB != 0.0) v = (1.0 - t.mixB) * v + t.mixB * read(t.b);
      v = dsp::shapeValue(v, vs);
      out[i] = static_cast<float>(v);
      mean += v;
    }
    if (data_.removeDc) {
      const auto m = static_cast<float>(mean / kPoints);
      for (uint32_t i = 0; i < kPoints; ++i) out[i] -= m;
    }
    out[kPoints] = out[0];
    for (uint32_t i = 0; i < kPoints; ++i) peak = std::max(peak, std::fabs(out[i]));
  }
  gain_ = 1.0f / std::max(peak, 1.0f);
}

void Model::blended(float u, std::span<float> out) const {
  ensure();
  if (out.size() < kPoints + 1 || bakedFrames_.empty()) return;
  if (frames_ == 1) {
    std::copy_n(bakedFrames_.data(), kPoints + 1, out.data());
    return;
  }
  const float x = std::clamp(std::isfinite(u) ? u : 0.0f, 0.0f, 1.0f) * static_cast<float>(frames_ - 1);
  const uint32_t k = std::min(static_cast<uint32_t>(x), frames_ - 2);
  const float w = x - static_cast<float>(k);
  const float* a = bakedFrames_.data() + static_cast<size_t>(k) * (kPoints + 1);
  const float* b = a + (kPoints + 1);
  for (uint32_t i = 0; i <= kPoints; ++i) out[i] = a[i] + w * (b[i] - a[i]);
}

float Model::valueAt(float u, float phase) const {
  ensure();
  if (bakedFrames_.empty()) return 0.0f;
  const float ph = phase - std::floor(phase);
  const float p = ph * kPoints;
  const uint32_t i = std::min(static_cast<uint32_t>(p), kPoints - 1);
  const float f = p - static_cast<float>(i);
  auto at = [&](uint32_t frame) {
    const float* r = bakedFrames_.data() + static_cast<size_t>(frame) * (kPoints + 1);
    return r[i] + f * (r[i + 1] - r[i]);
  };
  if (frames_ == 1) return at(0);
  const float x = std::clamp(std::isfinite(u) ? u : 0.0f, 0.0f, 1.0f) * static_cast<float>(frames_ - 1);
  const uint32_t k = std::min(static_cast<uint32_t>(x), frames_ - 2);
  const float w = x - static_cast<float>(k);
  return at(k) + w * (at(k + 1) - at(k));
}

std::span<const float> Model::soundFrame(uint32_t d) {
  if (sound_.size() != frames_) sound_.assign(frames_, {});
  d = std::min(d, frames_ - 1);
  std::vector<float>& out = sound_[d];
  if (!out.empty()) return out;
  // The dense frame with every harmonic (the builder's morph; the keyframes' spectra are already normalised).
  const double u = frames_ > 1 ? static_cast<double>(d) / (frames_ - 1) : 0.0;
  soundSpec_.resize(kHarmonics);
  morph(u, kHarmonics, soundSpec_.data());
  sre_.assign(kCycle, 0.0);
  sim_.assign(kCycle, 0.0);
  sre_[0] = soundSpec_[0].real();
  for (uint32_t h = 1; h < kHarmonics; ++h) {
    sre_[h] = soundSpec_[h].real();
    sim_[h] = soundSpec_[h].imag();
    sre_[kCycle - h] = soundSpec_[h].real();
    sim_[kCycle - h] = -soundSpec_[h].imag();
  }
  dsp::fftInPlace(sre_, sim_, true);  // unscaled inverse: the cycle's 2048 samples
  // Baked through the shared formulas (the table's own read: φ → sync → warp → pd → x → bias / fold / drive), then
  // removeDc.
  const dsp::Shaping sh = bake_.shaping();
  const dsp::ValueShape vs = dsp::valueShape(sh.fold, sh.drive, sh.bias);
  const double* x = sre_.data();
  auto read = [&](double t) {
    t -= std::floor(t);
    const double p = t * kCycle;
    const auto i = static_cast<uint32_t>(p) % kCycle;
    const double f = p - std::floor(p);
    return x[i] + f * (x[(i + 1) % kCycle] - x[i]);
  };
  bakeBuf_.resize(kCycle);
  double mean = 0.0;
  for (uint32_t i = 0; i < kCycle; ++i) {
    const double phi = static_cast<double>(i) / kCycle;
    const dsp::WarpTaps<double> t = dsp::shapedTaps(sh, phi);
    double v = read(t.a);
    if (t.mixB != 0.0) v = (1.0 - t.mixB) * v + t.mixB * read(t.b);
    v = dsp::shapeValue(v, vs);
    bakeBuf_[i] = v;
    mean += v;
  }
  if (data_.removeDc)
    for (double& v : bakeBuf_) v -= mean / kCycle;
  out.resize(kSoundPoints + 1);
  smoothFrame(bakeBuf_, kHarmonics - 1, out, sre_, sim_);
  return out;
}

void Model::sounding(float u, std::span<float> out) {
  if (out.size() < kSoundPoints + 1) return;
  if (frames_ == 1) {
    const auto f = soundFrame(0);
    std::copy(f.begin(), f.end(), out.begin());
    return;
  }
  // The reader's frame pair and weight, from float u as it computes them (frame_table.h "Reading").
  const float x = std::clamp(std::isfinite(u) ? u : 0.0f, 0.0f, 1.0f) * static_cast<float>(frames_ - 1);
  const uint32_t k = std::min(static_cast<uint32_t>(x), frames_ - 2);
  const float w = x - static_cast<float>(k);
  const auto a = soundFrame(k);
  if (w == 0.0f) {
    std::copy(a.begin(), a.end(), out.begin());
    return;
  }
  const auto b = soundFrame(k + 1);
  for (uint32_t i = 0; i <= kSoundPoints; ++i) out[i] = a[i] + w * (b[i] - a[i]);
}

float Model::soundAt(float u, float phase) {
  const float ph = phase - std::floor(phase);
  const float p = (std::isfinite(ph) ? ph : 0.0f) * kSoundPoints;
  const uint32_t i = std::min(static_cast<uint32_t>(p), kSoundPoints - 1);
  const float f = p - static_cast<float>(i);
  auto at = [&](uint32_t frame) {
    const auto r = soundFrame(frame);
    return r[i] + f * (r[i + 1] - r[i]);
  };
  if (frames_ == 1) return at(0);
  const float x = std::clamp(std::isfinite(u) ? u : 0.0f, 0.0f, 1.0f) * static_cast<float>(frames_ - 1);
  const uint32_t k = std::min(static_cast<uint32_t>(x), frames_ - 2);
  const float w = x - static_cast<float>(k);
  const float va = at(k);
  return w == 0.0f ? va : va + w * (at(k + 1) - va);
}

void Model::harmonics(uint32_t k, std::span<float> amp, std::span<float> phase) const noexcept {
  std::fill(amp.begin(), amp.end(), 0.0f);
  std::fill(phase.begin(), phase.end(), 0.0f);
  if (k >= keys_.size()) return;
  const Spectrum& s = *keys_[k];
  double top = 0.0;
  for (uint32_t h = 1; h < kHarmonics; ++h) top = std::max(top, s.mag[h]);
  if (top <= 0.0) return;
  const size_t n = std::min({amp.size(), phase.size(), static_cast<size_t>(kHarmonics - 1)});
  for (size_t i = 0; i < n; ++i) {
    const double m = s.mag[i + 1] / top;
    amp[i] = static_cast<float>(m);
    phase[i] = m > 1e-6 ? static_cast<float>(wrapPi(s.arg[i + 1] + 0.5 * kPi)) : 0.0f;
  }
}

std::vector<float> Model::sourceCycle(float u) const {
  if (data_.keyframes.size() == 1) return data_.keyframes[0].cycle;
  const double x = std::clamp(static_cast<double>(u), 0.0, 1.0) * (frames_ - 1);
  const uint32_t k = std::min(static_cast<uint32_t>(x), frames_ - 2);
  const double w = x - k;
  std::vector<double> acc(kCycle, 0.0);
  std::vector<std::complex<double>> c(kHarmonics);
  std::vector<double> re(kCycle), im(kCycle);
  for (int side = 0; side < 2; ++side) {
    const double weight = side == 0 ? 1.0 - w : w;
    if (weight == 0.0) continue;
    morph(static_cast<double>(k + side) / (frames_ - 1), kHarmonics, c.data());
    std::fill(re.begin(), re.end(), 0.0);
    std::fill(im.begin(), im.end(), 0.0);
    re[0] = c[0].real();
    for (uint32_t h = 1; h < kHarmonics; ++h) {
      re[h] = c[h].real();
      im[h] = c[h].imag();
      re[kCycle - h] = c[h].real();
      im[kCycle - h] = -c[h].imag();
    }
    dsp::fftInPlace(re, im, true);
    for (uint32_t i = 0; i < kCycle; ++i) acc[i] += weight * re[i];
  }
  std::vector<float> out(kCycle);
  for (uint32_t i = 0; i < kCycle; ++i) out[i] = static_cast<float>(acc[i]);
  return out;
}

// ---- Heard (TMM.16) -------------------------------------------------------------------------------------------------

bool Heard::update(std::shared_ptr<const dsp::FrameTable> table, uint32_t level, const Bake& live, bool baked) {
  const uint64_t thumbs = key(), sound = soundKey();
  if (table != table_ || !(live == live_)) {
    table_ = std::move(table);
    live_ = live;
    liveShaping_ = live_.shaping();
    liveValue_ = dsp::valueShape(liveShaping_.fold, liveShaping_.drive, liveShaping_.bias);
    for (TapGrid& g : grids_) g.n = 0;
    if (!table_) {
      at_.clear();
      return true;
    }
    frames_ = std::max<uint32_t>(table_->frames(), 1);
    at_.resize(table_->layout().levels);
    for (AtLevel& a : at_) a.key = 0;  // (their storage serves the next table: a modulated control makes one per frame)
  }
  if (!table_) return false;
  level_ = std::min(level, table_->layout().levels - 1);
  thumbLevel_ = level_;
  if (!baked && !liveActive()) {
    const std::vector<uint32_t>& top = table_->layout().top;  // (the last of them: the fewest harmonics to fold back)
    while (thumbLevel_ + 1 < table_->layout().levels && top[thumbLevel_ + 1] >= kPoints / 2 - 1) ++thumbLevel_;
  }
  open(level_);
  open(thumbLevel_);
  return key() != thumbs || soundKey() != sound;
}

void Heard::open(uint32_t level) {
  AtLevel& a = at_[level];
  if (a.key != 0) return;
  a.gain = -1.0f;  // computed when first asked for (draw mode never asks)
  a.thumbDone.assign(frames_, 0);
  a.sharp.assign(frames_, {});
  a.liveU = -1.0f;
  a.liveCurve.clear();
  // BR.J (bug 2026-11-27_17-57-03): the key is a process-wide serial, never the table's address. Every knob move
  // publishes a new table of the same size; once the allocator recycles freed tables' blocks (minutes into a
  // session), an address-derived key repeated an earlier one, and the canvas's tile cache (keyed by it) answered with
  // that old picture: the stacked frames stopped following the knobs. A serial never repeats.
  static std::atomic<uint64_t> serial{0};
  a.key = mix(0x51ED270B27C2D1A5ull, serial.fetch_add(1, std::memory_order_relaxed) + 1) | 1u;
}

// The live path reads the table (the frames blended at u) and applies its controls to that read.
double Heard::readAt(double u, double phase, uint32_t level) const noexcept {
  const dsp::FrameTableView& v = table_->view();
  if (!liveActive()) return dsp::readFrameTableReference(v, phase, u, level);
  const dsp::WarpTaps<double> t = dsp::shapedTaps(liveShaping_, phase);  // (the controls' constants: the update's)
  double x = dsp::readFrameTableReference(v, t.a, u, level);
  if (t.mixB != 0.0) x = (1.0 - t.mixB) * x + t.mixB * dsp::readFrameTableReference(v, t.b, u, level);
  return dsp::shapeValue(x, liveValue_);
}

const Heard::TapGrid& Heard::tapGrid(uint32_t n) const {
  TapGrid& g = grids_[n == kCycle ? 1 : 0];
  if (g.n == n) return g;
  g.n = n;
  g.a.resize(n);
  g.b.resize(n);
  for (uint32_t i = 0; i < n; ++i) {
    const dsp::WarpTaps<double> t = dsp::shapedTaps(liveShaping_, static_cast<double>(i) / n);
    g.a[i] = t.a;
    g.b[i] = t.b;
    g.mix = t.mixB;
  }
  return g;
}

void Heard::reads(double u, uint32_t level, std::span<double> out) const {
  const auto n = static_cast<uint32_t>(out.size());
  if (!liveActive()) {  // SW.P4: the plain phases i / n, read in one batch (readAt's values)
    re_.resize(n);
    for (uint32_t i = 0; i < n; ++i) re_[i] = static_cast<double>(i) / n;
    dsp::readFrameTableReferenceMany(table_->view(), re_.data(), n, u, level, out.data());
    return;
  }
  // BR.AM: the taps from the grid, the value stage in float (the shared formula; a picture: ~1e-6 of full scale).
  const dsp::FrameTableView& v = table_->view();
  const TapGrid& g = tapGrid(n);
  dsp::readFrameTableReferenceMany(v, g.a.data(), n, u, level, out.data());
  if (g.mix != 0.0) {
    re_.resize(n);
    dsp::readFrameTableReferenceMany(v, g.b.data(), n, u, level, re_.data());
    for (uint32_t i = 0; i < n; ++i) out[i] += g.mix * (re_[i] - out[i]);
  }
  for (uint32_t i = 0; i < n; ++i) out[i] = dsp::shapeValue(static_cast<float>(out[i]), liveValue_);
}

std::span<const float> Heard::frame(uint32_t f) const {
  if (!table_) return {};
  f = std::min(f, frames_ - 1);
  AtLevel& a = at_[thumbLevel_];
  a.thumbs.resize(static_cast<size_t>(frames_) * (kPoints + 1));  // (nothing to do after the first)
  float* row = a.thumbs.data() + static_cast<size_t>(f) * (kPoints + 1);
  if (!a.thumbDone[f]) {  // read when first drawn (the stacked display; draw mode shows none)
    // 512 reads at the shown level (with a bake every level is its own rendering: the main curve's level), smoothed
    // to the thumbnail's 256 points (harmonics ≤ 127). A level's harmonics near 512 fold back by their own size (a
    // saw's: < 1e-3; a baked sync or pulse width: up to ≈ 2 % of full scale, measured): faint lines, a quarter of
    // the reads a full frame needs.
    // (Live controls on top spread the read's band (a live fold): twice the reads then.)
    const uint32_t n = liveActive() ? 4 * kPoints : 2 * kPoints;
    buf_.resize(n);
    reads(frames_ > 1 ? static_cast<double>(f) / (frames_ - 1) : 0.0, thumbLevel_, buf_);
    smooth(buf_, thumbLevel_, std::span<float>(row, kPoints + 1));
    a.thumbDone[f] = 1;
  }
  return {row, kPoints + 1};
}

float Heard::gain() const {
  if (!table_) return 1.0f;
  float& gain = at_[thumbLevel_].gain;
  if (gain < 0.0f) {
    // BR.AM: over at most 64 frames (every s-th and the last: the frames a full stack draws), not every dense frame —
    // a 256-frame table under a modulated control read all 256 thumbnails per displayed frame for the gain alone
    // (≈ 28 ms). The dense frames morph smoothly, so the frames between change the peak by little.
    float peak = 0.0f;
    const uint32_t s = (frames_ + 63) / 64;
    auto take = [&](uint32_t d) {
      for (const float v : frame(d)) peak = std::max(peak, std::fabs(v));
    };
    for (uint32_t d = 0; d < frames_; d += s) take(d);
    if ((frames_ - 1) % s != 0) take(frames_ - 1);
    gain = 1.0f / std::max(peak, 1.0f);
  }
  return gain;
}

void Heard::blended(float u, std::span<float> out) const {
  if (out.size() < kPoints + 1 || !table_) return;
  if (frames_ == 1) {
    const auto f = frame(0);
    std::copy(f.begin(), f.end(), out.begin());
    return;
  }
  const float x = std::clamp(std::isfinite(u) ? u : 0.0f, 0.0f, 1.0f) * static_cast<float>(frames_ - 1);
  const uint32_t k = std::min(static_cast<uint32_t>(x), frames_ - 2);
  const float w = x - static_cast<float>(k);
  const float* a = frame(k).data();
  const float* b = frame(k + 1).data();
  for (uint32_t i = 0; i <= kPoints; ++i) out[i] = a[i] + w * (b[i] - a[i]);
}

void Heard::curveAt(double u, std::span<float> out) const {
  buf_.resize(kCycle);  // 2048 reads hold every harmonic a level keeps (≤ 1023)
  reads(u, level_, buf_);
  smooth(buf_, level_, out);
}

void Heard::smooth(std::span<const double> x, uint32_t level, std::span<float> out) const {
  const auto n = static_cast<uint32_t>(x.size());
  const uint32_t m = static_cast<uint32_t>(out.size() - 1);
  const int s = n == kCycle ? 1 : 0;
  std::unique_ptr<dsp::RealFft>& fft = fft_[s];
  if (!fft || fft->size() != n) fft = std::make_unique<dsp::RealFft>(n);
  std::unique_ptr<dsp::RealFft>& inv = inv_[s];
  if (!inv || inv->size() != m) inv = std::make_unique<dsp::RealFft>(m);
  smoothFrameFast(x, table_->layout().top[level], out, *fft, *inv, xf_, fre_, fim_, sigma_[s]);
}

std::span<const float> Heard::sharp(uint32_t frame) {
  frame = std::min(frame, frames_ - 1);
  std::vector<float>& out = at_[level_].sharp[frame];
  if (out.empty()) {
    out.resize(kSoundPoints + 1);
    curveAt(frames_ > 1 ? static_cast<double>(frame) / (frames_ - 1) : 0.0, out);
  }
  return out;
}

void Heard::sounding(float u, std::span<float> out) {
  if (out.size() < kSoundPoints + 1 || !table_) return;
  if (liveActive() && frames_ > 1) {  // the controls act on the blended read: per position, not per frame
    AtLevel& a = at_[level_];
    if (u != a.liveU || a.liveCurve.empty()) {
      a.liveU = u;
      a.liveCurve.resize(kSoundPoints + 1);
      curveAt(std::clamp(std::isfinite(u) ? static_cast<double>(u) : 0.0, 0.0, 1.0), a.liveCurve);
    }
    std::copy(a.liveCurve.begin(), a.liveCurve.end(), out.begin());
    return;
  }
  if (frames_ == 1) {
    const auto f = sharp(0);
    std::copy(f.begin(), f.end(), out.begin());
    return;
  }
  const float x = std::clamp(std::isfinite(u) ? u : 0.0f, 0.0f, 1.0f) * static_cast<float>(frames_ - 1);
  const uint32_t k = std::min(static_cast<uint32_t>(x), frames_ - 2);
  const float w = x - static_cast<float>(k);
  const auto a = sharp(k);
  if (w == 0.0f) {
    std::copy(a.begin(), a.end(), out.begin());
    return;
  }
  const auto b = sharp(k + 1);
  for (uint32_t i = 0; i <= kSoundPoints; ++i) out[i] = a[i] + w * (b[i] - a[i]);
}

float Heard::soundAt(float u, float phase) {
  if (!table_) return 0.0f;
  const float ph = phase - std::floor(phase);
  const float p = (std::isfinite(ph) ? ph : 0.0f) * kSoundPoints;
  const uint32_t i = std::min(static_cast<uint32_t>(p), kSoundPoints - 1);
  const float f = p - static_cast<float>(i);
  if (liveActive() && frames_ > 1) {
    // BR.AM: at the position whose curve is drawn (sounding() keeps it), on that curve — a voice's glow reads
    // hundreds of points a frame, each paint pass; elsewhere (a voice on its own frame) the read itself.
    const AtLevel& a = at_[level_];
    if (u == a.liveU && a.liveCurve.size() == kSoundPoints + 1) return a.liveCurve[i] + f * (a.liveCurve[i + 1] - a.liveCurve[i]);
    const double uu = std::clamp(std::isfinite(u) ? static_cast<double>(u) : 0.0, 0.0, 1.0);
    return static_cast<float>(readAt(uu, std::isfinite(phase) ? phase - std::floor(phase) : 0.0, level_));
  }
  auto at = [&](uint32_t frame) {
    const auto r = sharp(frame);
    return r[i] + f * (r[i + 1] - r[i]);
  };
  if (frames_ == 1) return at(0);
  const float x = std::clamp(std::isfinite(u) ? u : 0.0f, 0.0f, 1.0f) * static_cast<float>(frames_ - 1);
  const uint32_t k = std::min(static_cast<uint32_t>(x), frames_ - 2);
  const float w = x - static_cast<float>(k);
  const float va = at(k);
  return w == 0.0f ? va : va + w * (at(k + 1) - va);
}

}  // namespace pq::views::wt
