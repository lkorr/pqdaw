#pragma once

// The convolution engine behind the `convolve` atom (CV.1; docs/plans/CV.md, ARCHITECTURE "Convolution"): a prepared
// impulse response and the state that convolves a stereo signal with it, zero added latency, flat CPU per block.
//
// ---- The algorithm ----------------------------------------------------------------------------------------------------
// y[n] = Σ_k h[k]·x[n − k], computed in pieces by tap range (Gardner 1995; Wefers 2015 "non-uniformly partitioned"):
//   head     taps [0, B), B = kConvBlock = 64: a direct FIR, eight outputs per AVX2 vector (tap 0 included: no latency)
//   level 0  taps [B, 8B): 7 partitions of P = B, uniformly partitioned overlap-save (FFT size 2P, a frequency-domain
//            delay line of the last 7 input spectra), computed at once every B frames
//   level l  partitions of P = 4^l·B from tap S = 2P on, 6 per level (256 … 4096), then all remaining ones at the
//            largest size (maxPartition = kConvMaxPartition = 8192, from tap 32768): each period of P frames computes
//            the window that just ended, its work SPREAD over the P / B ticks of the next period, which is what S ≥ 2P
//            leaves time for. 8192 measured best: 4096 costs 19 % more on average, 16384 more than doubles p99 / mean
// The internal clock ticks every B frames whatever the caller's block size (any frames per call, odd ones too): a tick
// runs level 0 and one slice of every larger level. A slice is a fixed part of the period's work list (forward FFT per
// channel, one partition's spectral multiply-add per channel, inverse FFT per channel) cut at build time by estimated
// cost (an FFT of N: N·log2(N) / 2 units, a multiply-add N), so every tick does about the same work: bounded and
// deterministic, no spikes at big-partition boundaries. Each level's inverse transform adds its P valid samples into
// an output ring the head's output reads (and clears) frame by frame.
// FFT: PFFFT (pffft_transform's unordered layout; 3.5 … 5× faster than pq/dsp/fft.h or
// signalsmith-linear here: bench/RESULTS.md CV.1). Spectra are scaled by 1 / 2P at build (the inverse is unscaled).
// SW.J4: the multiply-adds a tick runs back to back (level 0's 7 partitions, a slice of a larger level) are one AVX2
// pass per channel on PFFFT's layout (blocks of [4 re | 4 im]): per block Σ X·H and Σ X·swap(H) accumulate in registers
// over the partitions and are combined into re / im once, so the accumulated spectrum is read and written once per run
// instead of once per partition (a family's blend: one such pass per entry, weighted).
//
// ---- Channels -----------------------------------------------------------------------------------------------------------
// Always two signal channels. A mono IR convolves both with its one response; a stereo IR left with left, right with
// right (true stereo, a 4-channel IR, is not v1: QUESTIONS Q?-CV.1).
//
// ---- Swaps --------------------------------------------------------------------------------------------------------------
// An engine is built off the audio thread from a prepared IR (prepareIr; conv_irs.h builtinIr) and published on the instance's
// SampleSlot (setConvolver). The engine it replaces becomes the new one's PREVIOUS: for kConvFadeFrames the audio thread
// runs both and crossfades (equal power) from the old to the new, then marks the fade done; the slot's sweep retires
// the old one. The new engine starts with empty history (its tail builds up from the swap on, under the fade). A swap
// that arrives while a fade runs waits on the slot until it is done (latest wins: SampleSlot::setConvolver); a fade
// that starts (or still runs) after the atom's tail of silent input is skipped (skipFade: both outputs are 0).
// SI.1: setSwap gives an engine a warm-up (frames it runs unheard before its fade starts: a filter's history) and a
// linear fade of its own length (the Stereo Imager's EQ: two filters of the same signal).
//
// ---- Unit impulses (SI.1) --------------------------------------------------------------------------------------------------
// An IR that is exactly one tap of 1 at index d on every channel (a flat Stereo Imager curve) is run as a pure delay of
// d frames (d = 0: a copy): the input's bits, at a copy's cost (bench/RESULTS.md SI.1).
//
// ---- Families (BR.AA) --------------------------------------------------------------------------------------------------------
// An engine built on a ConvFamily — a row of ENTRIES, each a kernel of the family (all of one layout: same length, two
// channels, no unit-impulse path) read straight or with its channels swapped — convolves with the filter at a
// POSITION x ∈ [0, entries − 1], given per call (run's `pos`, read once per 64-frame tick): entry ⌊x⌋ blended
// linearly with entry ⌊x⌋ + 1 by the fraction, h = (1 − a)·h_i + a·h_{i+1}. Convolution being linear in h, the blend
// is exact for the filter it names, and the history (input rings, input spectra) is the engine's, shared by every
// entry: the position may move every tick with no warm-up. At a whole position one entry runs (one kernel's cost);
// between two the head FIR runs on blended taps (made once per change) and each partition multiply-adds twice
// (the SW.J4 pass once per entry, with the weights): about 1.6× the multiply-adds, the FFTs unchanged. A
// partition's product is weighted when its tick runs, so a moving position is a filter that moves tick by tick. The
// Stereo Imager's Scale (pq/dsp/imager.h "Scale") is the one user.
//
// ---- Silence --------------------------------------------------------------------------------------------------------------
// tailFrames(): once the input has been exactly ±0 for that many frames the output is exactly 0 and stays so (every FFT
// window, delay-line spectrum and output-ring entry that saw a non-zero input has been used up): the atom's sleep rule.
// SW.J4: before that, while the tail still rings, the work shrinks with it: a forward window of exact zeros is not
// transformed and its spectrum is marked zero, multiply-adds with zero spectra are skipped, and a period whose sum got no
// term skips its inverse transform (each skipped step adds exactly 0).
//
// ---- One IR, several engines (SL.3) ----------------------------------------------------------------------------------------
// What an engine reads of its IR — the head taps, every partition's spectrum, the FFT setups, the work lists — is a
// ConvKernel: built once, never written again, shared (shared_ptr) by every engine built from it. What an engine owns
// is its HISTORY: the input rings, each level's ring of input spectra, the accumulators, the output ring, its clock and
// its swap state. N engines of one kernel (a Convolution Reverb on N stereo lanes: one engine per lane, each on its own
// SampleSlot) cost one IR plus N histories — bytes() / historyBytes() say how much — and may run on different threads
// at once (the kernel is read-only; PFFFT setups are: pffft.h).
//
// Threads: build / prepareIr allocate (non-RT). process / run / reset touch only the engine's own memory and read its
// kernel: RT-safe, one thread at a time per engine (the unit that owns the slot).

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "pq/core/aligned_buffer.h"

struct PFFFT_Setup;

namespace pq::dsp {

inline constexpr uint32_t kConvBlock = 64;            // B: head taps, the smallest partition, the clock's tick
inline constexpr uint32_t kConvMaxPartition = 8192;   // the largest partition (FFT 16384; bench/RESULTS.md CV.1)
inline constexpr double kConvMaxSeconds = 20.0;       // the longest prepared IR
inline constexpr uint32_t kConvFadeFrames = 2048;     // the swap crossfade
// AU1225: a block with nothing above this (−180 dB, engine::kSleepEpsilon) is silence to the atom. Exactly 0 was not
// enough: behind a filter or an echo in one circuit the residue ≤ ε is flushed only once every state is at rest, this
// one among them, so the two waited for each other for minutes.
inline constexpr float kConvQuiet = 0x1p-30f;
inline constexpr double kConvEnergy = 1.0;            // a prepared IR's energy per channel (Σ h²): 0 dB for white noise

// What prepareIr does to an IR (docs/plans/CV.md "Prep params"): all in seconds of the file (start, length) or of the
// prepared IR (decay).
struct ConvPrep {
  double start = 0.0;    // the first second kept
  double length = 0.0;   // seconds kept from start (≤ 0, or more than there is: to the end)
  double stretch = 1.0;  // the IR played this many times as long (resampled: 0.5 … 2)
  double decay = 0.0;    // > 0: an extra exponential fade, −60 dB after `decay` seconds; ≤ 0 or ≥ kConvMaxSeconds: none
  bool reverse = false;  // the kept part backwards
  friend bool operator==(const ConvPrep&, const ConvPrep&) = default;
};

// A prepared IR at the engine rate: one or two channels of the same length, energy-normalised (kConvEnergy).
struct ConvIr {
  std::vector<float> ch[2];
  uint32_t channels = 0;  // 0: no IR (silence)
  double rate = 48000.0;
  uint32_t frames() const noexcept { return channels == 0 ? 0u : static_cast<uint32_t>(ch[0].size()); }
};

// Non-RT. `in` = `channels` (1 or 2; more: the first two) pointers to `frames` frames at `fileRate`: trimmed, reversed,
// resampled to engineRate · stretch (pq/dsp/resample.h, High), faded by decay, trailing exact zeros dropped, capped at
// kConvMaxSeconds, normalised. An empty or all-zero IR gives channels 0.
ConvIr prepareIr(const float* const* in, uint32_t channels, uint32_t frames, double fileRate, double engineRate,
                 const ConvPrep& prep);
// (The built-in IRs a Convolution Reverb plays without a sample: pq/dsp/conv_irs.h builtinIr, CV.2.)
// Non-RT: normalises `ir` in place to kConvEnergy per channel (channels 0 when it has no energy).
void normaliseIr(ConvIr& ir);

// SL.3: a prepared IR as the engines read it (see "One IR, several engines" above). Immutable once built.
class ConvKernel {
public:
  // Non-RT. maxPartition: a power of two ≥ kConvBlock (benches and tests try others); spread false:
  // every level's period computed at once at its boundary (the bench's comparison: the spikes spreading removes).
  static std::shared_ptr<const ConvKernel> build(const ConvIr& ir, uint32_t maxPartition = kConvMaxPartition, bool spread = true);
  ~ConvKernel();
  ConvKernel(const ConvKernel&) = delete;
  ConvKernel& operator=(const ConvKernel&) = delete;
  uint32_t irFrames() const noexcept { return irFrames_; }
  uint32_t channels() const noexcept { return irChannels_; }
  double sampleRate() const noexcept { return rate_; }
  uint32_t tailFrames() const noexcept { return tail_; }
  uint32_t levels() const noexcept { return static_cast<uint32_t>(levels_.size()); }
  // The bytes of the IR's data: the head taps and every partition's spectrum (what N engines share).
  size_t bytes() const noexcept;

private:
  friend class ConvEngine;
  friend struct ConvFamily;
  ConvKernel() = default;
  struct Item {
    uint8_t kind = 0;  // 0 forward FFT, 1 multiply-add (k), 2 inverse FFT + add to the output ring
    uint8_t ch = 0;
    uint16_t k = 0;
  };
  struct Level {
    uint32_t P = 0, S = 0, K = 0, T = 0;  // partition, first tap, partitions, ticks per period
    PFFFT_Setup* setup = nullptr;         // size 2P (read-only: shared by the engines)
    AlignedBuffer<float> H;               // [k][irCh][2P] spectra (scaled)
    std::vector<Item> items;              // one period's work, in order
    std::vector<uint32_t> tickEnd;        // items[tickEnd[t − 1] … tickEnd[t]) run at tick t of the period
  };
  std::vector<Level> levels_;
  AlignedBuffer<float> head_;   // [irCh][B] taps 0 … B − 1
  uint32_t R_ = 0, A_ = 0;      // an engine's ring sizes (powers of two)
  uint32_t pmax_ = 0;           // the largest partition (an engine's pffft work: 2 · pmax_)
  uint32_t irFrames_ = 0, irChannels_ = 0, tail_ = 0;
  double rate_ = 48000.0;
  // SI.1: the IR is a unit impulse at tap delay_ on every channel (−1: it is not): an engine's process is a copy (0) or
  // a delay line of its own ([2][delayMask_ + 1]), bit-exact, instead of the FIR head and the partitions.
  int32_t delay_ = -1;
  uint32_t delayMask_ = 0;
};

// BR.AA: a row of filters an engine blends between (see "Families" above). Immutable once built; shared like a kernel.
struct ConvFamily {
  struct Entry {
    uint16_t kernel = 0;  // index into kernels
    bool swap = false;    // the kernel's left response on the right channel and its right on the left
  };
  std::vector<std::shared_ptr<const ConvKernel>> kernels;  // ≥ 1, one layout (layoutMatches)
  std::vector<Entry> entries;                              // ≥ 1
  // Non-RT: whether every kernel has the first's layout, two channels and no unit-impulse path (a family of one
  // entry may be anything).
  bool valid() const noexcept;
};

// BR22.M: which block the calling thread is in (ProcessContext::sampleTime; -1: unknown), set by the engine around a
// unit's images (ConvBlockScope). The atom runs an engine once per block: a second caller in the same block (the
// outgoing image of a hot swap; the old unit of a device moved to another track) gets the first one's output
// (ConvBlockCache), as a plugin's slot does. Fed twice, the engine's history held the block twice: a click.
namespace detail {
inline thread_local int64_t tConvBlock = -1;
}
struct ConvBlockScope {  // RT-safe
  int64_t prev;
  explicit ConvBlockScope(int64_t sampleTime) noexcept : prev(detail::tConvBlock) { detail::tConvBlock = sampleTime; }
  ~ConvBlockScope() { detail::tConvBlock = prev; }
  ConvBlockScope(const ConvBlockScope&) = delete;
  ConvBlockScope& operator=(const ConvBlockScope&) = delete;
};
struct ConvBlockCache {
  static constexpr uint32_t kFrames = 1024;  // the largest block kept (a longer one: only its first frames)
  std::atomic<bool> busy{false};             // held by the caller inside the engine: nobody else enters it
  int64_t block = -1;                        // the block the engine last ran
  const void* owner = nullptr;               // who ran it (its atom's state: in a feedback loop many calls a block)
  const void* reader = nullptr;              // the last other caller, and how far it has read
  uint32_t written = 0, read = 0, tail = 0;
  // CP.7: frames of silence put into the slot's engines since the last sound; until the first one nothing is in them, and an
  // atom that starts (a new image's, a loaded song's) need not run a tail of silence before it may sleep.
  uint64_t quiet = uint64_t{1} << 62;
  float out[2][kFrames];
};

class ConvEngine {
public:
  // Non-RT: an engine with empty history on `kernel` (not null), or on a kernel of its own built from `ir`.
  static std::unique_ptr<ConvEngine> build(std::shared_ptr<const ConvKernel> kernel);
  static std::unique_ptr<ConvEngine> build(const ConvIr& ir, uint32_t maxPartition = kConvMaxPartition, bool spread = true);
  // BR.AA: an engine on a family (valid(); else null), at position 0 until run says otherwise.
  static std::unique_ptr<ConvEngine> build(std::shared_ptr<const ConvFamily> family);
  ~ConvEngine();
  ConvEngine(const ConvEngine&) = delete;
  ConvEngine& operator=(const ConvEngine&) = delete;

  // RT-safe: the convolution of one call's frames (any count), this engine alone. in / out may not alias. BR.AA: `pos`
  // (null: unchanged) the family position, read at frame i·posStride for each tick starting at frame i of the call
  // (posStride 0: one value for the call; 1: a block of `frames` values); ignored by an engine of one entry.
  void process(const float* inL, const float* inR, float* outL, float* outR, uint32_t frames, const float* pos = nullptr,
               uint32_t posStride = 0) noexcept;
  // RT-safe: process plus the swap crossfade from the previous engine while it lasts; returns the frames of silent
  // input after which the output is exactly 0 (this engine's tail, or the previous one's while fading).
  uint32_t run(const float* inL, const float* inR, float* outL, float* outR, uint32_t frames, const float* pos = nullptr,
               uint32_t posStride = 0) noexcept;
  // BR.AA: the family's entry count (1: a plain engine).
  uint32_t entries() const noexcept { return nEnt_; }
  // RT-safe: empty history (as built). O(size).
  void reset() noexcept;

  uint32_t irFrames() const noexcept { return k_->irFrames_; }
  uint32_t channels() const noexcept { return k_->irChannels_; }
  double sampleRate() const noexcept { return k_->rate_; }
  uint32_t tailFrames() const noexcept { return k_->tail_; }
  uint32_t levels() const noexcept { return static_cast<uint32_t>(k_->levels_.size()); }
  // SL.3: the IR it reads (shared), and the bytes of its own history (rings, input spectra, accumulators, scratch).
  const std::shared_ptr<const ConvKernel>& kernel() const noexcept { return k_; }
  size_t historyBytes() const noexcept;

  // Non-RT, before this engine is published: how it comes in when it replaces another (default: no warm-up,
  // kConvFadeFrames, equal power). warmFrames: the old engine alone that long while this one fills its history.
  void setSwap(uint32_t warmFrames, uint32_t fadeFrames, bool linear) noexcept;
  // The swap (SampleSlot's, before this engine is the slot's current one): `prev` is run and faded out.
  void adoptPrevious(ConvEngine* prev) noexcept;
  // Non-RT: the previous engine once its fade is done (the caller retires it), else null; detachPrevious: whatever it
  // is (a newer swap cuts a running fade).
  ConvEngine* takeFadedPrevious() noexcept;
  ConvEngine* detachPrevious() noexcept { return prev_.exchange(nullptr, std::memory_order_acq_rel); }
  // RT-safe (the audio thread, BR.X): ends a fade at once — exact when both engines' histories are empty (the atom
  // calls it after its tail of silent input: the old engine's output would be 0 from here on).
  void skipFade() noexcept {
    if (prev_.load(std::memory_order_relaxed) == nullptr) return;
    fadePos_ = warm_ + fadeLen_;
    fadeDone_.store(true, std::memory_order_release);
  }
  bool fading() const noexcept { return prev_.load(std::memory_order_acquire) != nullptr && !fadeDone_.load(std::memory_order_acquire); }

private:
  ConvEngine() = default;
  using Item = ConvKernel::Item;
  // A level's history (its kernel level: k_->levels_[i]).
  struct Level {
    AlignedBuffer<float> X;               // [k][2][2P] input spectra, a ring of K
    AlignedBuffer<float> Y;               // [2][2P] accumulated spectrum
    AlignedBuffer<float> Tm;              // [2][2P] inverse transform
    AlignedBuffer<uint8_t> live;          // SW.J4: [k][2] 1 when that input spectrum is not all zero (its window was not)
    uint8_t started[2] = {0, 0};          // SW.J4: this period's sum has a term (else Y is 0: no inverse transform)
    uint32_t slot = 0;                    // ring index of the newest spectrum
    uint32_t tick = 0;                    // ticks of the current period done (T: idle until the next boundary)
    uint64_t windowEnd = 0;               // the time the current period's window ends
  };
  void tick() noexcept;
  void runItem(const ConvKernel::Level& K, Level& L, const Item& it) noexcept;
  // SW.J4: a tick's run of `n` consecutive multiply-add items of one level (one entry: wb_ = 0) as one pass per channel.
  void macRun(const ConvKernel::Level& K, size_t level, Level& L, const Item* items, uint32_t n) noexcept;
  void headFir(uint32_t c, uint64_t t0, float* out, uint32_t n) noexcept;
  void setBlend(float pos) noexcept;  // RT-safe: the entries and weight for `pos` (and the blended head taps)

  std::shared_ptr<const ConvKernel> k_;  // the IR (read-only, shared); on a family its first kernel: the layout
  // BR.AA: the family (null: k_ alone, one entry). The blend now: entry a alone (wb_ = 0), or a and b by 1 − wb_, wb_.
  std::shared_ptr<const ConvFamily> fam_;
  uint32_t nEnt_ = 1;
  float posNow_ = -1.0f;                  // the position setBlend last saw
  const ConvKernel* ka_ = nullptr;        // (k_ on a plain engine)
  const ConvKernel* kb_ = nullptr;
  bool swapA_ = false, swapB_ = false;
  float wb_ = 0.0f;
  AlignedBuffer<float> headMix_;          // [2][B] the blended head taps (wb_ > 0)
  std::vector<Level> levels_;   // per kernel level
  AlignedBuffer<float> in_;     // [2][2R] mirrored input rings
  AlignedBuffer<float> acc_;    // [2][A] output ring
  AlignedBuffer<float> work_;   // pffft work (2 · maxPartition)
  AlignedBuffer<float> fade_;   // [2][kFadeChunk] the previous engine's output during a fade
  uint32_t R_ = 0, A_ = 0;      // ring sizes (the kernel's: copies, read every frame)
  uint32_t irChannels_ = 0, tail_ = 0;
  uint64_t now_ = 0;            // frames processed (the clock: a tick when it reaches a multiple of B)
  std::atomic<ConvEngine*> prev_{nullptr};  // owned
  std::atomic<bool> fadeDone_{false};
  uint32_t fadePos_ = 0;
  uint32_t warm_ = 0, fadeLen_ = kConvFadeFrames;  // setSwap
  bool linear_ = false;
  // SI.1 (ConvKernel::delay_: copies): a unit-impulse IR's delay line.
  int32_t delay_ = -1;
  uint32_t delayMask_ = 0;
  AlignedBuffer<float> delayRing_;
};

}  // namespace pq::dsp
