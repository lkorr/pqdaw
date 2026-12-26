#pragma once

// Analysis tap (SPEC §11.1, T4.6): the audio thread copies a signal into a ring; one analysis thread reads windows of
// it. Visualisers (spectrum, scope, meters) never touch the audio thread otherwise.
//
// - Lossy by design: the writer never waits and never fails. It overwrites the oldest frames; the reader checks after
//   copying whether any frame it read may have been overwritten meanwhile (a seqlock on the free-running frame count)
//   and drops those. The ring holds `capacity` frames per channel, planar.
// - Interest: readers announce themselves (addReader / removeReader). With no reader the writer returns after one
//   load, so a hidden visualiser costs nothing on the audio side (T4.6 acceptance). AQ.8: or one that only looks
//   in now and then, while it draws, for the newest values (a knob's modulation ring) ASKS for them (ask()): the ring is
//   written for kLeaseFrames after each ask, then nobody wants it again. Nothing to register, nothing to forget.
// - Exactly one writer thread and one reader thread at a time.
// - OPT E4: the ring's memory is made by the first reader (addReader / ask), before it announces itself, and stays: a tap
//   nobody ever looks at costs its 256 bytes.
// - Memory order (TMM.13-fix1 L2): the reader's check is sound when the writer's plain data stores of a chunk become
//   visible no earlier than the counter store before them (store → store order), and the counter store no earlier than
//   the data before it. The HARDWARE's half: x86-64 (TSO) never reorders stores; a weakly ordered target would need the
//   data written as relaxed atomics (or a fence per chunk). Pinned below. The COMPILER's half: write() and hold() store
//   the counter seq_cst (an interlocked exchange, which nothing is moved across); writeInRow() stores it release, which
//   holds back only what comes before it, so an atomic_signal_fence (no instruction) behind it keeps the next chunk's
//   data from moving ahead: the reader allows for ONE chunk in progress.
// - T4.5 generalises probing (taps on any wire); this is the minimal form the device panels need.

#include <algorithm>
#include <atomic>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>

#include "pq/core/aligned_buffer.h"
#include "pq/core/cache_line.h"
#include "pq/core/late_buffer.h"
#include "pq/core/tap_activity.h"

namespace pq {

#if !defined(_M_X64) && !defined(__x86_64__)
#error "TapRing / VoiceTap rely on x86-64 store ordering (see the memory-order note above)"
#endif

// TMM.13-fix1 L3: while a hot swap crossfades, the outgoing and the incoming image both run, and both would write the
// same tap ("exactly one writer" is per block, not per image): the displays got each block twice. The engine mutes
// tap writes on its thread while it runs the outgoing image (TapWriteMute), so only the incoming one writes.
namespace detail {
inline thread_local bool tTapWritesMuted = false;
}
struct TapWriteMute {  // RT-safe (a thread-local flag)
  bool prev;
  TapWriteMute() noexcept : prev(detail::tTapWritesMuted) { detail::tTapWritesMuted = true; }
  ~TapWriteMute() { detail::tTapWritesMuted = prev; }
  TapWriteMute(const TapWriteMute&) = delete;
  TapWriteMute& operator=(const TapWriteMute&) = delete;
};

class TapRing {
public:
  // Allocates: construct off the audio thread. capacityPow2 ≥ 2·maxWriteFrames, a power of two.
  // BR22.F `activity`: the engine's (tap_activity.h: a display that looks keeps its signal running); null: none.
  TapRing(uint32_t channels, uint32_t capacityPow2, uint32_t maxWriteFrames = 1024, std::shared_ptr<TapActivity> activity = nullptr)
      : channels_(channels), capacity_(capacityPow2), mask_(capacityPow2 - 1), maxWrite_(maxWriteFrames),
        buf_(static_cast<size_t>(channels) * capacityPow2), w_(std::move(activity), channels) {
    assert(channels >= 1 && std::has_single_bit(capacityPow2) && capacityPow2 >= 2 * maxWriteFrames && maxWriteFrames > 0);
  }
  TapRing(const TapRing&) = delete;
  TapRing& operator=(const TapRing&) = delete;

  uint32_t channels() const noexcept { return channels_; }
  uint32_t capacity() const noexcept { return capacity_; }
  uint32_t maxWriteFrames() const noexcept { return maxWrite_; }

  // ---- interest (any thread but the audio thread) ----
  void addReader() {
    buf_.make();
    if (readers_.fetch_add(1, std::memory_order_release) == 0) w_.look.arrived();
  }
  void removeReader() noexcept { readers_.fetch_sub(1, std::memory_order_relaxed); }
  bool wanted() const noexcept {
    return readers_.load(std::memory_order_acquire) > 0 || lease_.load(std::memory_order_acquire) > 0;  // (then buf_ is made)
  }
  bool allocated() const noexcept { return buf_.made(); }
  // AQ.8: written for the next kLeaseFrames frames. True: nobody wanted it until now, so what it holds is of an earlier
  // time: the asker reads from written() on, and has its source run once more if that sleeps (TapActivity::refresh).
  static constexpr int32_t kLeaseFrames = 48000;
  bool ask() {
    buf_.make();
    return lease_.exchange(kLeaseFrames, std::memory_order_release) <= 0 && readers_.load(std::memory_order_relaxed) <= 0;
  }
  // The reader's display is drawn (called at each step of the analysis that serves it).
  void look() noexcept { w_.look.look(); }
  void arrived() { w_.look.arrived(); }  // its display is on screen again (tap_activity.h)

  // VS.11: how many frames after its place in the song (the engine's beat) a sound arrives where the tap is: the
  // latency before it, as the compensation has it (engine::latency_plan.h; negative with a Track Delay ahead of time).
  // What frame f says belongs to the beat of frame f - latency(). Any thread.
  void setLatency(float frames) noexcept { latency_.store(frames, std::memory_order_relaxed); }
  float latency() const noexcept { return latency_.load(std::memory_order_relaxed); }

  // ---- writer (audio thread) ----
  // Copies `frames` frames of `numCh` planar channels (tap channels beyond numCh repeat the last one). Nothing when no
  // reader is interested. RT-safe: no allocation, no locks, bounded (frames · channels copies).
  // TX.spectrum: a channel whose bit is set in `constMask` holds one value for the whole call (ch[c][0]: a kernel's
  // param-rate input), repeated.
  void write(const float* const* ch, uint32_t numCh, uint32_t frames, uint32_t constMask = 0) noexcept {
    if (!wanted() || numCh == 0 || detail::tTapWritesMuted) return;
    spend(frames);
    if (TapActivity* a = w_.look.watched(frames)) a->note(a->moving() || moved(ch, numCh, frames, constMask));
    put<std::memory_order_seq_cst>(ch, numCh, frames, constMask);
  }
  // VS.1: for a writer that fills many rings in a row, always read, without a TapActivity. The count is published by a
  // plain store instead of an interlocked exchange, which would wait until every store before it is done: the cache
  // misses of one ring do not hold up the next. (The order the reader's check needs: "Memory order" above.) RT-safe,
  // bounded.
  void writeInRow(const float* const* ch, uint32_t numCh, uint32_t frames, uint32_t constMask = 0) noexcept {
    if (numCh != 0) put<std::memory_order_release>(ch, numCh, frames, constMask);
  }

  // BR22.F: `frames` frames of a source that is skipped (an idle unit): a channel that STOOD at a value (its newest
  // kStandFrames frames) goes on at it; one cut off in motion (the last sample of a released voice) goes to 0, and so does
  // one below TapActivity::kMoved. RT-safe.
  void hold(uint32_t frames) noexcept {
    if (!wanted() || detail::tTapWritesMuted) return;
    spend(frames);
    if (TapActivity* a = w_.look.watched(frames)) a->note(false);
    uint64_t w = w_.written.load(std::memory_order_relaxed);
    for (uint32_t done = 0; done < frames;) {
      const uint32_t n = std::min(frames - done, maxWrite_);
      const uint32_t pos = static_cast<uint32_t>(w) & mask_;
      const uint32_t first = std::min(n, capacity_ - pos);
      for (uint32_t c = 0; c < channels_; ++c) {
        float* dst = buf_.data() + static_cast<size_t>(c) * capacity_;
        const float v = standing(dst, w);
        std::fill(dst + pos, dst + pos + first, v);
        if (first < n) std::fill(dst, dst + (n - first), v);
      }
      w += n;
      w_.written.store(w, std::memory_order_seq_cst);
      done += n;
    }
  }

  // ---- reader (one analysis thread) ----
  // Frames written so far (free-running count).
  uint64_t written() const noexcept { return w_.written.load(std::memory_order_seq_cst); }
  // The oldest frame that is still safe to read now.
  uint64_t oldestReadable() const noexcept {
    const uint64_t w = written();
    const uint64_t keep = capacity_ - maxWrite_;  // a write in progress may be overwriting the frames before that
    return w > keep ? w - keep : 0;
  }
  // Copies frames [from, from + n) of channel c into out. Returns how many leading frames are valid: the copy is
  // checked against the count after it: 0 when a concurrent write may have overwritten any of them (the reader fell
  // behind by more than capacity − maxWriteFrames), else the frames written so far (≤ n). Allocation-free.
  uint32_t read(uint32_t c, uint64_t from, uint32_t n, float* out) const noexcept {
    const uint64_t w0 = written();
    if (from >= w0) return 0;
    n = static_cast<uint32_t>(std::min<uint64_t>(n, w0 - from));
    const float* src = buf_.data() + static_cast<size_t>(std::min(c, channels_ - 1)) * capacity_;
    const uint32_t pos = static_cast<uint32_t>(from) & mask_;
    const uint32_t first = std::min(n, capacity_ - pos);
    std::memcpy(out, src + pos, first * sizeof(float));
    if (first < n) std::memcpy(out + first, src, (n - first) * sizeof(float));
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const uint64_t w1 = written();
    // A write after w1 (in progress) covers frames [w1, w1 + maxWrite) = ring slots of frames [w1 + maxWrite − cap, …).
    const uint64_t safeFrom = w1 + maxWrite_ > capacity_ ? w1 + maxWrite_ - capacity_ : 0;
    // Anything older may be torn: the caller resynchronises from oldestReadable().
    return from >= safeFrom ? n : 0;
  }

private:
  template <std::memory_order kPublish>
  void put(const float* const* ch, uint32_t numCh, uint32_t frames, uint32_t constMask) noexcept {
    uint32_t done = 0;
    uint64_t w = w_.written.load(std::memory_order_relaxed);
    while (done < frames) {
      const uint32_t n = std::min(frames - done, maxWrite_);
      const uint32_t pos = static_cast<uint32_t>(w) & mask_;
      const uint32_t first = std::min(n, capacity_ - pos);
      for (uint32_t c = 0; c < channels_; ++c) {
        const uint32_t from = std::min(c, numCh - 1);
        float* dst = buf_.data() + static_cast<size_t>(c) * capacity_;
        if ((constMask >> from) & 1u) {
          const float v = ch[from][0];
          std::fill(dst + pos, dst + pos + first, v);
          if (first < n) std::fill(dst, dst + (n - first), v);
          continue;
        }
        const float* src = ch[from] + done;
        std::memcpy(dst + pos, src, first * sizeof(float));
        if (first < n) std::memcpy(dst, src + first, (n - first) * sizeof(float));
      }
      w += n;
      w_.written.store(w, kPublish);  // publish after the data (the reader's seqlock check)
      if constexpr (kPublish != std::memory_order_seq_cst) std::atomic_signal_fence(std::memory_order_seq_cst);  // and before the next
      done += n;
    }
  }
  // Counts a lease down (while one runs, so an unleased ring's first line is never written). RT-safe.
  void spend(uint32_t frames) noexcept {
    if (lease_.load(std::memory_order_relaxed) > 0) lease_.fetch_sub(static_cast<int32_t>(frames), std::memory_order_relaxed);
  }
  // The value the newest frames of a channel stand at, else 0 (a NaN too).
  float standing(const float* x, uint64_t w) const noexcept {
    constexpr uint32_t kStandFrames = 32;  // (within one block: a unit may have run for just one)
    if (w < kStandFrames) return 0.0f;
    const float last = x[static_cast<uint32_t>(w - 1) & mask_];
    if (!(std::fabs(last) >= TapActivity::kMoved)) return 0.0f;
    const float tol = 1e-6f * std::fabs(last) + 2e-9f;  // (a smoother at rest: engine::kSleepEpsilon)
    for (uint32_t k = 2; k <= kStandFrames; ++k)
      if (!(std::fabs(x[static_cast<uint32_t>(w - k) & mask_] - last) <= tol)) return 0.0f;
    return last;
  }
  // Whether a channel left the value it stood at (w_.at) by more than can be seen; it then stands at its newest value.
  // A slow ramp adds up against it. RT-safe: one pass over a watched block, and only while nothing is known to move.
  bool moved(const float* const* ch, uint32_t numCh, uint32_t frames, uint32_t constMask) noexcept {
    bool any = false;
    for (uint32_t c = 0; c < std::min(channels_, numCh); ++c) {
      const float at = w_.at.data()[c];
      const uint32_t n = ((constMask >> c) & 1u) != 0 ? 1u : frames;
      float most = 0.0f;
      for (uint32_t i = 0; i < n; ++i) {
        const float d = std::fabs(ch[c][i] - at);
        most = d > most ? d : most;  // (NaN: not counted)
      }
      if (most <= TapActivity::kMoved) continue;
      const float last = ch[c][n - 1];
      w_.at.data()[c] = last - last == 0.0f ? last : 0.0f;
      any = true;
    }
    return any;
  }

  // Layout (OP.3). The first line: what every call of the writer reads, none of it written while the tap runs: the
  // constants, the buffer and the interest count (written only when a reader comes or goes), so that line stays shared
  // in both threads' caches and a watched write reads its constants from the line wanted() just loaded. The count used
  // to have a line pair of its own behind the writer's. The writer's count (stored per chunk, read by the analysis
  // thread) keeps its own pair, kHotLineSeparation from the first line. (AQ.8: a leased ring is one that is polled per
  // frame, not read by the analysis thread: its lease, on the first line, is written once per block and per ask.)
  const uint32_t channels_, capacity_, mask_, maxWrite_;
  std::atomic<int32_t> readers_{0}, lease_{0};
  LateBuffer<float> buf_;
  std::atomic<float> latency_{0.0f};  // (written when the compensation is planned again)
  struct alignas(kHotLineSeparation) Writer {
    Writer(std::shared_ptr<TapActivity> a, uint32_t channels) : look(std::move(a)), at(channels) {}
    std::atomic<uint64_t> written{0};
    TapLook look;                // BR22.F (looked at once per analysis step: a store of the reader's)
    AlignedBuffer<float> at;     // per channel: the value it last stood at (moved)
  } w_;
};
static_assert(alignof(TapRing) == kHotLineSeparation && sizeof(TapRing) == 2 * kHotLineSeparation,
              "TapRing: one read-mostly line pair, one for the writer's count");

}  // namespace pq
