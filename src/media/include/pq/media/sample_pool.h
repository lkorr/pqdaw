#pragma once

// The sample pool (T5.2): one entry per distinct audio file, shared by every image that plays it, plus the disk thread
// that fills stream rings. Non-RT except where marked (the audio thread reads PooledSample::view() and streams through
// pq/media/stream.h).
//
// Residency:
//   decoded size ≤ residentLimitBytes (32 MiB, ≈ 87 s of 48 kHz stereo) → fully resident: planar float32 with
//     kSampleGuardFrames zero frames on both sides, decoded once at load;
//   larger → a resident head (headFrames = 2^17 ≈ 2.7 s) plus streaming. Uncompressed files (WAV/AIFF/RF64/W64 PCM)
//     stream from the file itself; compressed ones (FLAC/MP3/OGG/ADPCM) are decoded once into
//     <decodedCacheDir>/<hash>.f32 (keyed by content hash + size, LRU-capped), so streaming always does plain reads.
//   The pool budget (budgetBytes, default 2 GiB: resident data + heads) demotes the least recently used resident
//   files to streamed when a load would exceed it. A demotion publishes a new residency and retires the old one
//   through the EpochReclaimer (the audio thread may still be reading it); without a reclaimer, nothing is demoted.
// Memory: stream rings = streamSlots · ringFloats floats, reserved at construction, committed per slot on first use;
// heads = streamed files · headFrames · channels floats; both are in Stats.
//
// Mips (T5.x-perf-audio, QUESTIONS Q151 item 1): buildMips(sample, levels) adds 2×, 4×, 8× decimated copies of a fully
// resident sample (pq/dsp/resample.h "Decimated copies"), so a player reading it faster than rate 2 (a transpose above
// an octave) reads a copy at rate / 2^L ≤ 2 instead: the cost of a +12 st read at most. Built on demand (the playback
// link asks for the levels its clips' rates need, on its loader thread), never at load: +50 % of the sample's memory
// for level 1, +87.5 % for all three, counted in residentBytes; skipped when the budget has no room. A demotion
// retires them with the residency. Streamed samples have none (Q151: the reasons are in the T5.x-perf-audio notes).
//
// Copies at the engine's rate (AQ.19): buildAtRate(sample, rate) adds a copy of a fully resident sample at another rate,
// made once with the clip player's own filter: a clip that plays its file at the file's own speed then copies frames (≤ 1 ns
// each) instead of resampling them on every pass (~10 ns: 44.1 kHz files in a 48 kHz engine). Built on demand by the
// playback link's loader like the mips, counted in residentBytes (+109 % of a 44.1 kHz sample at 48 kHz), skipped when the
// budget has no room, retired by a demotion; one rate at a time.
//
// Pins (SM.2, docs/plans/SM.md "Residency"): pin() makes a sample FULLY resident for as long as a SamplePin of it lives
// (a sampler's sample: its voices read it from memory, never a stream) — a streamed one is decoded whole and its
// residency replaced (the old one retired through the reclaimer), at most kPinMaxSeconds long (refused beyond) — and
// builds its mips. A pinned sample is never demoted (so pinned samples can exceed the budget: they are counted, never
// evicted). Pins are counted per sample; the last SamplePin's destruction unpins (the sample may then be demoted
// again like any other).
//
// Disk thread (startDiskThread): THREAD_PRIORITY_ABOVE_NORMAL; 256 KiB overlapped reads (FILE_FLAG_SEQUENTIAL_SCAN)
// into a staging buffer, converted into the rings (pq/media/pcm.h). It refills a ring as soon as one whole read fits
// (256 KiB, or a quarter of a small ring), most-starved first, up to 32 reads in flight (QUESTIONS Q?-T5.2-a: the
// plan's "below half full" stalls a reader whose block exceeds the gap; rings stay nearly full instead). It waits on an event that only non-RT code sets (engage(), wake(), prefetch(), waitFilled()):
// while a pass had reads to issue, a render waits (waitFilled) or, engaged, for 250 ms after such a call, it polls
// every 2 ms (a high-resolution waitable timer); engaged otherwise, every 50 ms or sooner (OP.4: a quarter of the time
// the emptiest ring lasts at a rate no reader reaches), which serves the claims the audio thread makes ahead of need
// (a clip's voice 0.5 s before it starts; a stream from the file's start has the resident head first); otherwise it
// blocks without a timeout (0 wakeups when idle).
// Recording writes on its own thread (pq/app/recording.h), never on this one (M6 review M9).

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/core/result.h"
#include "pq/dsp/resample.h"
#include "pq/media/sample_info.h"
#include "pq/media/stream.h"

namespace pq::media {

class Decoder;

class SamplePool;

// TB.8: one memory limit for the pools of several open projects (PoolConfig::budget). When a load would pass it, samples
// of the pools behind (SamplePool::setBehind) are demoted first, also those their last image reads (nothing plays there),
// then the loading pool's own; a load behind never takes from the pool in front. A decimated copy is worth a sample behind,
// not one of its own pool. Pinned samples stay, and so do those a head holds whole. Thread-safe (loader threads of several
// links); a pool opens without waiting for another's load, and closes after at most one that makes room.
class PoolBudget {
public:
  explicit PoolBudget(uint64_t limitBytes = 2ull << 30) : limit_(limitBytes) {}
  uint64_t limit() const noexcept { return limit_; }
  uint64_t used() const noexcept { return used_.load(std::memory_order_relaxed); }  // resident data + heads, all pools

private:
  friend class SamplePool;
  const uint64_t limit_;
  std::atomic<uint64_t> used_{0};
  std::atomic<uint64_t> tick_{0};    // the use order over all pools
  std::mutex mutex_;                 // serialises making room / demotions (taken before a pool's mutex_, never under it)
  std::mutex listMutex_;             // pools_, SamplePool::busy_; held briefly (after mutex_, never under a pool's)
  std::condition_variable idle_;     // a pool's busy_ is 0 again
  std::vector<SamplePool*> pools_;
};

struct PoolConfig {
  uint64_t residentLimitBytes = 32ull << 20;
  uint64_t budgetBytes = 2ull << 30;    // of this pool alone, without `budget`
  std::shared_ptr<PoolBudget> budget;  // TB.8: shared with other pools
  uint32_t headFrames = 1u << 17;
  uint32_t streamSlots = 256;
  // Per slot: 196608 stereo frames = 1.5 MiB, about 1 s at 4× speed of a 48 kHz file (the plan's sizing). 256 slots
  // reserve 384 MiB of address space; only slots that have streamed commit theirs.
  uint32_t ringFloats = 2u * 196608u;
  std::filesystem::path decodedCacheDir;  // empty: %LOCALAPPDATA%\pqdaw\decoded
  uint64_t decodedCacheLimitBytes = 4ull << 30;  // LRU cap of that directory (0 = none)
  EpochReclaimer* reclaimer = nullptr;            // needed for demotion
  // Test hook (a slow disk): called on the disk thread before each look for reads; may block.
  void (*beforeDiskPass)(void* user) = nullptr;
  void* diskUser = nullptr;

  // CP.11: what a file of that many frames keeps in memory while it plays: all of it, or a head and one stream's ring.
  uint64_t playingBytes(uint64_t frames, uint32_t channels) const noexcept {
    const uint64_t whole = frames * channels * sizeof(float);
    return whole <= residentLimitBytes ? whole : sizeof(float) * (uint64_t{headFrames} * channels + ringFloats);
  }
};

// One file's frames as the audio thread sees them; replaced (never mutated) by a demotion.
struct Residency {
  SampleView view;
  AlignedBuffer<float> storage;  // channels · (residentFrames + 2 · guard)
};

// A fully resident sample's decimated copies (immutable once published). level[L − 1] is the 2^L× copy: frame m is the
// sample at frame 2^L·m (zero phase; frames = ceil(frames / 2^L)), sampleRate = the file's / 2^L, readable on
// [−kSampleGuardFrames, frames + kSampleGuardFrames) like a residency (the guards hold the filter's real spill-over,
// beyond them it is zero to within the filter's tail).
struct SampleMips {
  uint32_t levels = 0;  // 1 … dsp::kMaxMipLevels
  SampleView level[dsp::kMaxMipLevels];
  AlignedBuffer<float> storage;
};

// AQ.19: a fully resident sample at another rate (immutable once published): frame m is the sample at m · (its rate /
// view.sampleRate), frames = ceil(the sample's · view.sampleRate / its rate), the first two channels, readable on
// [−kSampleGuardFrames, frames + kSampleGuardFrames) like a mip level (the guards hold the filter's spill-over).
struct SampleAtRate {
  SampleView view;
  AlignedBuffer<float> storage;
};

class SamplePool;

class PooledSample {
public:
  ~PooledSample();
  PooledSample(const PooledSample&) = delete;
  PooledSample& operator=(const PooledSample&) = delete;

  // The current residency's view. RT-safe: one acquire load; valid until the caller's next quiescent state.
  const SampleView& view() const noexcept { return residency_.load(std::memory_order_acquire)->view; }
  // The decimated copies (SamplePool::buildMips), or null. RT-safe: one acquire load; valid until the caller's next
  // quiescent state. Only meaningful while view() is fully resident.
  const SampleMips* mips() const noexcept { return mips_.load(std::memory_order_acquire); }
  // The copy at another rate (SamplePool::buildAtRate; view.sampleRate says which), or null. As mips().
  const SampleAtRate* atRate() const noexcept { return atRate_.load(std::memory_order_acquire); }
  const SampleInfo& info() const noexcept { return info_; }
  const std::filesystem::path& path() const noexcept { return path_; }
  uint64_t contentHash() const noexcept { return contentHash_; }

private:
  friend class SamplePool;
  PooledSample() = default;

  SamplePool* pool_ = nullptr;
  std::filesystem::path path_;
  std::string key_;
  SampleInfo info_;
  uint64_t contentHash_ = 0;
  // Pool-managed (under the pool mutex), hence mutable behind the shared const references.
  mutable std::atomic<const Residency*> residency_{nullptr};
  mutable std::unique_ptr<Residency> owned_;  // the current residency (retired, not freed, when replaced)
  mutable std::atomic<const SampleMips*> mips_{nullptr};
  mutable std::unique_ptr<SampleMips> ownedMips_;  // retired, not freed, when replaced or demoted
  mutable uint64_t mipBytes_ = 0;
  mutable std::atomic<const SampleAtRate*> atRate_{nullptr};
  mutable std::unique_ptr<SampleAtRate> ownedAtRate_;  // AQ.19: as ownedMips_
  mutable uint64_t atRateBytes_ = 0;
  mutable uint32_t streamSource_ = 0;
  mutable uint64_t lastUse_ = 0;              // pool tick of the last load()/touch()/markInUse()
  mutable uint64_t inUse_ = 0;                // == the pool's useEpoch_: the playing image reads it (never demoted)
  mutable uint64_t bytes_ = 0;                // what this entry counts toward the budget
  mutable uint32_t pins_ = 0;                 // SM.2: live SamplePins (never demoted while > 0)
  mutable uint32_t promotedSource_ = 0;       // SM.2: the stream source a pin or promote() replaced last (kept until the entry goes)
};

using SampleRef = std::shared_ptr<const PooledSample>;

// SM.2: a sample held fully resident (SamplePool::pin); unpins when destroyed. The pool must outlive it.
class SamplePin {
public:
  ~SamplePin();
  SamplePin(const SamplePin&) = delete;
  SamplePin& operator=(const SamplePin&) = delete;
  const SampleRef& sample() const noexcept { return sample_; }

private:
  friend class SamplePool;
  SamplePin() = default;
  SampleRef sample_;
  SamplePool* pool_ = nullptr;
};
using PinRef = std::shared_ptr<const SamplePin>;
inline constexpr double kPinMaxSeconds = 600.0;  // SM.2: the longest sample a sampler pins (10 min)

class SamplePool {
public:
  explicit SamplePool(PoolConfig config = {});
  ~SamplePool();  // stops the disk thread; every SampleRef must be gone
  SamplePool(const SamplePool&) = delete;
  SamplePool& operator=(const SamplePool&) = delete;

  // Loads (or finds) a file: probe, then decode resident data or the head + a stream source. The same file (volume
  // + file ID + size + mtime) returns the same entry while any reference lives. Not RT-safe (decodes; may take a
  // while for a long compressed file the first time). Thread-safe.
  Result<SampleRef> load(const std::filesystem::path& path);
  // Marks a sample as used now (LRU for demotion).
  void touch(const SampleRef& s);
  // The samples the audio image now being published reads (M5 review M2): each is touched, and budget demotion never
  // picks one of them (it demotes the least recently used of the rest; with only these left, the budget is exceeded
  // rather than make a playing sample stream mid-note). Replaces the previous set. Thread-safe.
  void markInUse(std::span<const PooledSample* const> samples);
  // Held by a thread that is not the audio thread while it reads frames of this pool's samples (view(), mips(), atRate()):
  // what a demotion, a pin or a new copy replaces meanwhile lives until it goes. (TB.8: the loader of the project in front
  // demotes the samples of one behind.) A reader of the pool's reclaimer; waits when all its slots are taken. Not RT-safe.
  class Reading {
  public:
    explicit Reading(const SamplePool& pool);
    ~Reading();
    Reading(const Reading&) = delete;
    Reading& operator=(const Reading&) = delete;

  private:
    EpochReclaimer* reclaimer_;
    EpochReclaimer::ReaderId id_{};
  };
  // TB.8: its project is parked behind another one: its samples give way first, the image's too. A demoted one streams
  // when it comes back, until promote() has it in memory again. Thread-safe.
  void setBehind(bool behind) noexcept { behind_.store(behind, std::memory_order_relaxed); }
  const PoolBudget& budget() const noexcept { return *budget_; }
  // Builds the decimated copies 1 … levels (clamped to dsp::kMaxMipLevels) of a fully resident sample, if it does not
  // have them yet. Not RT-safe: decimates the whole file (~200 multiply-adds per frame and channel for level 1, half
  // that per further level; tens of ms for a 32 MiB file). Thread-safe; serialised with demotions. False: the sample
  // is streamed, the budget has no room, or more levels were asked of a sample that has some already and the pool has
  // no reclaimer to retire them (without one, a sample's mips are built once). `evict` false: only into free room, no
  // sample of a project behind gives way.
  bool buildMips(const PooledSample& s, uint32_t levels, bool evict = true);
  // AQ.19: builds the copy of a fully resident sample at `rate` (frames per second), if it does not have it; a copy at
  // another rate is replaced. True at once when `rate` is the sample's own. Not RT-safe (~10 ns per frame of the copy).
  // Thread-safe; serialised with demotions. False as buildMips.
  bool buildAtRate(const PooledSample& s, uint32_t rate, bool evict = true);
  // SM.2: pins `s` fully resident (decoding a streamed one whole) and builds its mips 1 … mipLevels (skipped when the
  // budget has no room: the pin holds anyway). Not RT-safe (may decode the whole file). Thread-safe. Errors: longer
  // than kPinMaxSeconds ("… is longer than 10 minutes: a sampler plays at most 10 minutes"), a decode failure.
  Result<PinRef> pin(const SampleRef& s, uint32_t mipLevels = dsp::kMaxMipLevels);
  uint32_t pins(const PooledSample& s) const;  // tests
  // A demotion undone: a streamed sample that is no larger than residentLimitBytes is decoded whole again, if it fits in the
  // budget as it is (nothing gives way for it) and the pool is not behind. Its copies are asked for as after a load. Not
  // RT-safe (decodes the file). Thread-safe. True: it is fully resident now.
  bool promote(const PooledSample& s);
  bool demoted(const PooledSample& s) const noexcept { return s.view().streamed() && s.info().decodedBytes() <= config_.residentLimitBytes; }

  StreamPool& streams() noexcept { return streams_; }

  // ---- disk thread ------------------------------------------------------------------------------------------------
  void startDiskThread();
  void stopDiskThread();
  // While engaged (refcounted; the playback link brackets Play … Stop with engage/disengage) the disk thread polls the
  // stream slots, so RT claims are served: every 2 ms for 250 ms after engage() or wake() (claims that read at
  // once: Play, a locate while playing), then every 50 ms or sooner (claims made ahead of need). Non-RT.
  void engage();
  void disengage();
  // One pass now (after a claim made outside engagement, or a new prefetch), and 2 ms polling for the next 250 ms
  // while engaged: call it with any command after which the audio thread claims a stream it reads at once. Non-RT.
  void wake();
  // Prefetch for a locate while stopped: a stream for `sample` read from `frame` in `dir` (the part outside the
  // resident head), filled now and adopted by the RT claim that SampleCursor::start makes at the same position.
  // False if the sample is fully resident there (nothing to prefetch) or no slot is free.
  bool prefetch(const PooledSample& sample, int64_t frame, Direction dir);
  void clearPrefetches();
  // Offline renders: blocks until the stream has `frames` frames buffered ahead of its read position (or the file
  // ends), waking the disk thread. False on timeout. Not RT-safe (the render thread waits).
  bool waitFilled(StreamId id, int64_t frames, std::chrono::milliseconds timeout = std::chrono::seconds(10));

  struct Stats {
    uint64_t samples = 0;           // live entries
    uint64_t streamedSamples = 0;
    uint64_t residentBytes = 0;     // fully resident data (with guards)
    uint64_t headBytes = 0;         // heads of streamed files (with guards)
    uint64_t ringBytesReserved = 0;
    uint64_t ringBytesCommitted = 0;
    uint64_t demotions = 0;
    uint64_t diskWakeups = 0;       // times the disk thread returned from a wait
    uint64_t diskReads = 0;
    uint64_t diskBytesRead = 0;
    uint64_t underruns = 0;
    uint64_t mipBytes = 0;          // decimated copies (included in residentBytes)
    uint64_t mipBuilds = 0;
    uint64_t atRateBytes = 0;       // copies at another rate (AQ.19; included in residentBytes)
    uint64_t atRateBuilds = 0;
  };
  Stats stats() const;
  const PoolConfig& config() const noexcept { return config_; }

private:
  friend class PooledSample;
  struct Source;
  struct DiskState;

  friend class SamplePin;
  void removeEntry(PooledSample* s) noexcept;  // the last reference went
  void unpin(const PooledSample& s) noexcept;
  Status makeStreamed(PooledSample& s, Decoder* d, const Residency* from);
  bool roomFor(const PooledSample& s, uint64_t bytes) const noexcept;  // budget_->mutex_ held: resident instead of its head
  Status makeResident(PooledSample& s, bool always);  // pin (`always`: over the budget too), promote
  bool makeRoom(uint64_t incoming, bool own);  // budget_->mutex_ held
  bool fits(uint64_t incoming) const noexcept { return budget_->used() + incoming <= budget_->limit(); }
  uint64_t nextTick() noexcept { return budget_->tick_.fetch_add(1, std::memory_order_relaxed) + 1; }
  void countResident(int64_t bytes) noexcept;  // mutex_ held, as countHeads
  void countHeads(int64_t bytes) noexcept;
  bool demote(PooledSample& s);  // budget_->mutex_ held
  void diskMain();
  bool diskPass();  // true: a stream had room for a read (poll again soon)
  std::shared_ptr<Source> source(uint32_t id);

  PoolConfig config_;
  StreamPool streams_;

  mutable std::mutex mutex_;  // entries_ and the budget accounting (non-RT threads only)
  std::unordered_map<std::string, std::weak_ptr<const PooledSample>> entries_;  // identity key → entry
  std::shared_ptr<PoolBudget> budget_;  // never null (its own without PoolConfig::budget)
  uint32_t busy_ = 0;  // budget_->listMutex_: threads making room that may look through this pool
  std::atomic<bool> behind_{false};
  std::mutex sourcesMutex_;  // sources_ (taken by the disk thread briefly; never held across I/O)
  std::unordered_map<uint32_t, std::shared_ptr<Source>> sources_;
  uint32_t nextSource_ = 1;
  uint64_t useEpoch_ = 1;  // markInUse's current set (entries start at 0: not in use)
  uint64_t residentBytes_ = 0;
  uint64_t headBytes_ = 0;
  uint64_t demotions_ = 0;
  uint64_t streamedSamples_ = 0;
  uint64_t mipBytes_ = 0;
  uint64_t mipBuilds_ = 0;
  uint64_t atRateBytes_ = 0;
  uint64_t atRateBuilds_ = 0;

  std::unique_ptr<DiskState> disk_;
  std::thread diskThread_;
  std::atomic<bool> stop_{false};
  std::atomic<int32_t> engaged_{0};
  std::atomic<int32_t> waiters_{0};
  std::atomic<uint64_t> wakeups_{0};
  std::atomic<uint64_t> reads_{0};
  std::atomic<uint64_t> bytesRead_{0};
  std::atomic<uint64_t> committed_{0};
  void* wakeEvent_ = nullptr;    // auto-reset: engage / wake / prefetch / waiters
  void* filledEvent_ = nullptr;  // manual-reset pulses after a pass that filled something (waitFilled)
};

}  // namespace pq::media
