#pragma once

// SW.P8: the newest frames of a feed's scope history kept on the reading face, so a displayed frame reads and derives
// only the frames new since the last one (≈ 800 at 60 Hz) instead of re-copying the tracker's whole window (≈ 11000
// frames × 2 channels for the Oscilloscope's defaults) out of the feed and re-mixing it. Each frame is written twice
// (at i and i + cap: a mirrored ring), so the newest n ≤ held() frames are always one contiguous span for
// dsp::ScopeTracker. Two raw channels (L, R) and one derived (the traced signal: the face's channel mix).
//
// A key (what the derived channel means and where the frames come from: the channel mode, the feed / a frozen copy)
// that changes, a gap longer than the ring, an end that moved back or a window wider than what is held re-reads the
// whole window once. UI thread only; allocates only when the window outgrows the ring.

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace pq::views {

class ScopeMirror {
public:
  void reset() noexcept {
    have_ = 0;
    end_ = 0;
  }
  size_t held() const noexcept { return have_; }
  uint64_t end() const noexcept { return end_; }
  // Frames read (and derived) by sync calls so far (tests: the work per frame follows the new frames).
  uint64_t framesRead() const noexcept { return framesRead_; }

  // Brings the mirror up to `end` holding the newest min(need, end) frames. read(from, n, l, r): frames [from, from + n)
  // of the two raw channels; derive(l, r, a, n): the derived channel of n frames. Returns the first frame read.
  template <class Read, class Derive>
  uint64_t sync(uint64_t end, size_t need, uint64_t key, Read&& read, Derive&& derive) {
    if (need > cap_) {
      cap_ = std::bit_ceil(std::max<size_t>(need, 4096));
      for (std::vector<float>* m : {&l_, &r_, &a_}) m->assign(2 * cap_, 0.0f);
      have_ = 0;
    }
    const size_t want = static_cast<size_t>(std::min<uint64_t>(end, need));
    const bool full = key != key_ || have_ == 0 || end < end_ || end - end_ >= cap_ ||
                      have_ + static_cast<size_t>(end - end_) < want;
    const uint64_t from = full ? end - want : end_;
    if (full) have_ = 0;
    key_ = key;
    const auto n = static_cast<size_t>(end - from);
    if (n > 0) {
      tl_.resize(n);
      tr_.resize(n);
      ta_.resize(n);
      read(from, static_cast<uint32_t>(n), tl_.data(), tr_.data());
      derive(tl_.data(), tr_.data(), ta_.data(), n);
      put(l_, tl_.data(), from, n);
      put(r_, tr_.data(), from, n);
      put(a_, ta_.data(), from, n);
      framesRead_ += n;
    }
    end_ = end;
    have_ = std::min(cap_, have_ + n);
    return from;
  }

  // The newest n ≤ held() frames, oldest first.
  std::span<const float> l(size_t n) const noexcept { return window(l_, n); }
  std::span<const float> r(size_t n) const noexcept { return window(r_, n); }
  std::span<const float> a(size_t n) const noexcept { return window(a_, n); }

private:
  std::span<const float> window(const std::vector<float>& m, size_t n) const noexcept {
    n = std::min(n, have_);
    const auto s = static_cast<size_t>((end_ - n) & (cap_ - 1));
    return {m.data() + s, n};
  }
  // Frames [from, from + n) (n ≤ cap_) into both halves of m.
  void put(std::vector<float>& m, const float* src, uint64_t from, size_t n) noexcept {
    const auto p = static_cast<size_t>(from & (cap_ - 1));
    const size_t first = std::min(n, cap_ - p);
    float* d = m.data();
    std::memcpy(d + p, src, first * sizeof(float));
    std::memcpy(d + p + cap_, src, first * sizeof(float));
    if (n > first) {
      std::memcpy(d, src + first, (n - first) * sizeof(float));
      std::memcpy(d + cap_, src + first, (n - first) * sizeof(float));
    }
  }

  size_t cap_ = 0, have_ = 0;
  uint64_t end_ = 0, key_ = ~uint64_t{0}, framesRead_ = 0;
  std::vector<float> l_, r_, a_, tl_, tr_, ta_;
};

}  // namespace pq::views
