// VS.52: pq/engine/added_solo.h describes it.
#include "pq/engine/added_solo.h"

#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "crossfade.h"
#include "pq/dsp/chain_fit.h"
#include "pq/engine/source_taps.h"

namespace pq::engine {

namespace {
constexpr float kSound = 1e-6f;  // a peak the engine does not sleep on (Engine: kSleepPeak)
constexpr double kOpenSeconds = 0.3, kLeastPower = 1e-9;
constexpr float kMostLevel = 8.0f;
constexpr uint32_t up8(uint32_t n) noexcept { return (n + 7u) & ~7u; }
}  // namespace

AddedSolo::AddedSolo(double sampleRate, uint32_t maxBlockFrames)
    : fit_(sampleRate), hops_(size_t{7} * kHop), room_(up8(std::max(maxBlockFrames, 1u))) {
  const double rate = std::max(sampleRate, 1.0);
  const uint32_t ring = std::bit_ceil(room_ + 2 * kHop);
  mask_ = ring - 1;
  done_ = AlignedBuffer<float>(size_t{2} * ring);
  x_ = AlignedBuffer<float>(size_t{2} * room_);
  learnFrames_ = static_cast<uint32_t>(std::ceil(kLearnSeconds * rate / kHop)) * kHop;
  fade_ = static_cast<float>(1.0 / (kFadeSeconds * rate));
  fall_ = static_cast<float>(-kFall / 20.0 * std::log(10.0) / rate);
  open_ = static_cast<float>(-1.0 / (kOpenSeconds * rate));
  forget_ = std::exp(-static_cast<double>(kHop) / (rate * dsp::ChainFit::kSeconds));
}

// As far back as it learns, as every ring reaches.
void AddedSolo::begin(const AddedPlan& plan, uint64_t end) noexcept {
  serial_ = plan.serial;
  fit_.restart();
  for (auto& p : power_) p = {};
  level_ = levelNow_ = limit_ = 1.0f;
  extra_ = plan.late > kFrame ? plan.late - kFrame : 0;
  const uint64_t newest = end > extra_ ? end - extra_ : 0;
  uint64_t first = std::max(newest > learnFrames_ ? newest - learnFrames_ : 0, plan.since);
  const auto reaches = [&](const SourceTap* t, uint32_t back) noexcept {
    if (t == nullptr) return;
    const uint64_t origin = t->origin.load(std::memory_order_relaxed);
    first = std::max(first, origin == SourceTap::kNever ? end : origin + t->ring.oldestReadable() + back);
  };
  reaches(plan.after.get(), 0);
  for (const AddedPlan::Member& m : plan.members) reaches(m.tap.get(), m.back);
  for (const AddedPlan::Through& t : plan.through) {
    reaches(t.after.get(), 0);
    for (const auto& m : t.before) reaches(m.get(), 0);
  }
  from_ = next_ = first;
}

// Adds the next hop of a ring, `back` frames ago. False: it does not reach so far.
bool AddedSolo::add(const SourceTap& tap, uint32_t back, float* const to[2]) noexcept {
  const uint64_t origin = tap.origin.load(std::memory_order_relaxed);
  if (origin == SourceTap::kNever || next_ < origin + back) return false;
  const uint64_t at = next_ - origin - back;
  if (at >= tap.loud.load(std::memory_order_relaxed)) return at + kHop <= tap.ring.written();  // silence, all of it
  float* const read = hop(6);
  for (uint32_t c = 0; c < 2; ++c) {
    if (tap.ring.read(c, at, kHop, read) != kHop) return false;
    for (uint32_t f = 0; f < kHop; f += 8) _mm256_store_ps(to[c] + f, _mm256_add_ps(_mm256_load_ps(to[c] + f), _mm256_load_ps(read + f)));
  }
  return true;
}

bool AddedSolo::learn(const AddedPlan& plan) noexcept {
  float* const before[2] = {hop(0), hop(1)};
  float* const after[2] = {hop(2), hop(3)};
  float* const added[2] = {hop(4), hop(5)};
  const auto power = [](const float* const s[2]) noexcept {
    __m256 sum = _mm256_setzero_ps();
    for (uint32_t c = 0; c < 2; ++c)
      for (uint32_t f = 0; f < kHop; f += 8) sum = _mm256_fmadd_ps(_mm256_load_ps(s[c] + f), _mm256_load_ps(s[c] + f), sum);
    alignas(32) float t[8];
    _mm256_store_ps(t, sum);
    double p = 0.0;
    for (const float v : t) p += v;
    return p < 1e30 ? p : 0.0;
  };
  double level = 1.0;
  for (size_t i = 0; i < std::min(plan.through.size(), kMostThrough); ++i) {
    const AddedPlan::Through& t = plan.through[i];
    std::memset(before[0], 0, sizeof(float) * 4 * kHop);
    for (const auto& m : t.before)
      if (!add(*m, 0, before)) return false;
    if (t.after == nullptr || !add(*t.after, 0, after)) return false;
    auto& p = power_[i];
    p[0] = p[0] * forget_ + power(before), p[1] = p[1] * forget_ + power(after);
    if (p[0] > kLeastPower) level *= std::sqrt(p[1] / p[0]);
  }
  levelNow_ = std::min(static_cast<float>(level), kMostLevel);
  std::memset(before[0], 0, sizeof(float) * 4 * kHop);
  for (const AddedPlan::Member& m : plan.members)
    if (!add(*m.tap, m.back, before)) return false;
  if (plan.after == nullptr || !add(*plan.after, 0, after)) return false;
  fit_.hop(before, after, added);
  // What is done begins kFrame - kHop frames before this hop. (Of the first ones, where that is before there was anything: nothing.)
  for (uint32_t f = 0; f < kHop; ++f) {
    const auto at = static_cast<uint32_t>(next_ + f + kHop - kFrame) & mask_;  // (the ring's length is a power of two: it may wrap)
    done_.data()[at] = added[0][f], done_.data()[size_t{mask_} + 1 + at] = added[1][f];
  }
  next_ += kHop;
  return true;
}

AddedSolo::Played AddedSolo::play(const AddedPlan& plan, uint64_t end, float* const* out, uint32_t channels, uint32_t n) noexcept {  // RT-safe
  Played result;
  const uint32_t ch = std::min(channels, 2u);
  if (n == 0 || n > room_ || ch == 0) return result;
  const bool on = on_.load(std::memory_order_relaxed);
  if (!on && mix_ == 1.0f && added_ == 0.0f) {
    was_ = played_ = false;
    held_ = 0.0f;
    gone_.store(true, std::memory_order_relaxed);
    return result;
  }
  gone_.store(false, std::memory_order_relaxed);
  float peak = 0.0f;
  for (uint32_t c = 0; c < ch; ++c) peak = std::max(peak, detail::peakAbs(out[c], n));
  if (!(peak < 1e6f)) peak = 0.0f;
  held_ = std::max(peak, held_ * std::exp(fall_ * static_cast<float>(n)));
  const auto anew = [&]() noexcept {
    begin(plan, end);
    result.broke = result.broke || added_ > 0.0f;  // (the mix fades by itself)
    added_ = 0.0f;
  };
  if (plan.serial != serial_ || (on && !was_)) anew();
  was_ = on;
  // What is due, and a little more until it has caught up with the rings.
  for (uint32_t left = n / kHop + 3; left > 0 && next_ + kHop + extra_ <= end; --left)
    if (!learn(plan)) {
      anew();
      break;
    }
  const bool ready = next_ - from_ >= learnFrames_ && next_ + kHop + extra_ > end;
  played_ = on && (played_ || ready);
  const float mix0 = mix_, added0 = added_, step = fade_ * static_cast<float>(n);
  const float mixTo = played_ ? 0.0f : 1.0f, addedTo = on && ready ? 1.0f : 0.0f;
  mix_ = std::clamp(mixTo, mix0 - step, mix0 + step), added_ = std::clamp(addedTo, added0 - step, added0 + step);
  if (!ready && added0 > 0.0f) added_ = 0.0f, result.broke = true;  // (cannot be: it was ready before)

  float* const x[2] = {x_.data(), x_.data() + room_};
  const bool sounds = ready && (added0 > 0.0f || added_ > 0.0f);
  if (sounds) {
    const auto at = static_cast<uint32_t>(end - n - extra_ - kFrame) & mask_;
    const uint32_t first = std::min(n, mask_ + 1 - at);
    for (uint32_t c = 0; c < ch; ++c) {
      const float* const ring = done_.data() + size_t{c} * (mask_ + 1);
      std::memcpy(x[c], ring + at, sizeof(float) * first);
      std::memcpy(x[c] + first, ring, sizeof(float) * (n - first));
    }
  }
  // As loud as in the mix, but never over what the mix had.
  const float level0 = level_;
  level_ += (levelNow_ - level_) * std::min(1.0f, static_cast<float>(n) / static_cast<float>(kHop));
  if (!played_ && added0 == 0.0f) level_ = levelNow_;
  float top = 0.0f;
  if (sounds)
    for (uint32_t c = 0; c < ch; ++c) top = std::max(top, detail::peakAbs(x[c], n));
  top *= std::max(level0, level_);
  const float want = top > held_ ? held_ / top : 1.0f, limit0 = std::min(limit_, 1.0f);
  limit_ = want < limit0 ? want : std::min(want, limit0 + (1.0f - limit0) * (1.0f - std::exp(open_ * static_cast<float>(n))));
  const float gain0 = level0 * limit0, gain1 = level_ * limit_, per = 1.0f / static_cast<float>(n);

  const __m256 most = _mm256_set1_ps(held_), least = _mm256_set1_ps(-held_);
  const __m256i count = _mm256_setr_epi32(1, 2, 3, 4, 5, 6, 7, 8);
  for (uint32_t c = 0; c < ch; ++c)
    for (uint32_t f = 0; f < n; f += 8) {
      const __m256 t = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_add_epi32(_mm256_set1_epi32(static_cast<int>(f)), count)), _mm256_set1_ps(per));
      const auto ramp = [&](float a, float b) noexcept { return _mm256_fmadd_ps(t, _mm256_set1_ps(b - a), _mm256_set1_ps(a)); };
      const __m256i some = _mm256_cmpgt_epi32(_mm256_set1_epi32(static_cast<int>(n - f)), _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7));
      __m256 y = _mm256_mul_ps(_mm256_maskload_ps(out[c] + f, some), ramp(mix0, mix_));
      if (sounds) {
        const __m256 v = _mm256_max_ps(least, _mm256_min_ps(most, _mm256_mul_ps(_mm256_load_ps(x[c] + f), ramp(gain0, gain1))));
        y = _mm256_fmadd_ps(v, ramp(added0, added_), y);
      }
      _mm256_maskstore_ps(out[c] + f, some, y);
    }
  result.heard = mix_ < 1.0f || added_ > 0.0f;
  result.hides = result.heard && peak > kSound;
  return result;
}

}  // namespace pq::engine
