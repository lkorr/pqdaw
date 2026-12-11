#pragma once

// MTS-ESP tables, engine side (VP.11, docs/plans/VP.md "### VP.11"; ARCHITECTURE "Plugin hosting" → MTS-ESP).
//
// The app's MTS-ESP master (pq/app/mts_esp.h) publishes 128-key tuning tables to every MTS-ESP client plugin in the
// session through LibMTS. The tables are the key maps of pqdaw's tracks (doc::InputPitchMap: what MIDI key k plays on
// that track), and a key map follows its tuning signal (a tuning node's generator / period / stretch / reference moved
// by automation, a knob, a MIDI mapping): so the ENGINE computes them, per image block, from the project param block,
// exactly as the tuning node does (dsp::tuningCents; the definition's own Hz while every param is at its definition
// value: kernels_tuning.cpp "unmodulated"). No third-party call is ever made here (Q?-VP-i): a changed table goes into
// MtsOutput, a seqlock'd buffer the master's below-normal thread polls (≤ ~1 ms behind) and hands to LibMTS.
//
//   MtsTableImage  immutable, built off the audio thread (the app's ProjectLink from the document): per output table
//                  (0 = the default table, MTS_SetNoteTunings; k = 1 … 15: MIDI channel k's multi-channel table) 128
//                  keys — a static Hz, or a Degree / Reference key of a tuning node's table — and the node's four
//                  project param slots. Published by pointer + epoch (as LiveInput's route images).
//   MtsTables      the engine's (Engine::mtsTables): process() in the block hook after the timeline wrote this block's
//                  automation into the param block; a table is recomputed only when its image or one of its param
//                  values changed (a static table: once per image), written only when a key's Hz moved.
//   MtsOutput      shared (std::shared_ptr: EngineConfig::mts; a new engine — a sample-rate change — writes the same
//                  one): 16 tables of 128 Hz + a mapped mask + a version, each behind a sequence counter. The writer is
//                  the audio thread; readers are the master's thread (read(): a consistent copy, retried while a write
//                  is in flight) and, in the same block, the MtsEsp pitch out (hz(): the key choice, after the hook).
//
// Unmapped keys (a .kbm 'x'): mapped() is false and their Hz is the nearest lower mapped key's (else the nearest higher:
// the SDK's advice for clients that do not filter notes); the master filters them (MTS_FilterNote).
//
// Not followed: a tuning param moved by an audio-rate modulator wire inside a unit (only the project param block's
// values: automation, knobs, mappings; Q?-VP.11-a).
//
// Threads: publish / collect on the UI thread; process on the audio thread (RT-safe, no allocation); MtsOutput::read
// on any thread.

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "pq/dsp/tuning_table.h"

namespace pq::engine {

inline constexpr uint32_t kMtsTables = 16;  // 0: the default table; k ≥ 1: MIDI channel k's (0-based channel k)
inline constexpr uint32_t kMtsKeys = 128;
inline constexpr uint32_t kMtsNoParam = 0xFFFFFFFFu;

// How a key follows its table's tuning node.
enum class MtsFollow : uint8_t { Static, Degree, Reference };

struct MtsKey {
  double hz = 0.0;      // the key's Hz at the tuning's definition (0: unmapped)
  int64_t degree = 0;   // Degree: the absolute degree (equave · n · periodsPerEquave + degree) in the node's table
  MtsFollow follow = MtsFollow::Static;
};

struct MtsTableDesc {
  uint32_t table = 0;  // the output table (0 … kMtsTables − 1)
  std::array<MtsKey, kMtsKeys> keys{};
  // The tuning node the keys follow (null: every key static). Kept alive by MtsTableImage::keepAlive.
  const dsp::TuningTableView* view = nullptr;
  // Its params' project param slots (kMtsNoParam: none, the definition's value; an EDO has no generator / stretch).
  uint32_t generator = kMtsNoParam, period = kMtsNoParam, stretch = kMtsNoParam, reference = kMtsNoParam;
};

struct MtsTableImage {
  std::vector<MtsTableDesc> tables;  // distinct `table` indices; an index not listed is unused
  std::vector<std::shared_ptr<const void>> keepAlive;  // what the views point into
};

class MtsOutput {
public:
  struct Table {
    bool used = false;
    uint64_t version = 0;  // bumps with every write of this table
    double hz[kMtsKeys] = {};
    uint64_t mapped[2] = {};  // bit k: key k is mapped
    bool isMapped(uint32_t k) const noexcept { return ((mapped[k >> 6] >> (k & 63u)) & 1u) != 0; }
  };

  MtsOutput() = default;
  MtsOutput(const MtsOutput&) = delete;
  MtsOutput& operator=(const MtsOutput&) = delete;

  // Any thread: a consistent copy of table k (retries while the writer is inside it). RT-safe, bounded in practice
  // (the writer writes a table at most once per image block).
  void read(uint32_t k, Table& out) const noexcept;
  // Any thread: bumps whenever any table was written (the master's poll compares it first).
  uint64_t changes() const noexcept { return changes_.load(std::memory_order_acquire); }
  // The audio thread (the writer's own thread, or a unit's task after the block hook): key k's Hz / mapping now.
  double hz(uint32_t k, uint32_t key) const noexcept {  // RT-safe
    return t_[k].hz[key & 127u].load(std::memory_order_relaxed);
  }
  bool mapped(uint32_t k, uint32_t key) const noexcept {  // RT-safe
    return ((t_[k].mapped[(key & 127u) >> 6].load(std::memory_order_relaxed) >> (key & 63u)) & 1u) != 0;
  }
  bool used(uint32_t k) const noexcept { return t_[k].used.load(std::memory_order_relaxed); }  // RT-safe

  // The writer (one thread at a time: the audio thread of the engine that runs). RT-safe.
  void write(uint32_t k, bool used, const double* hz, const uint64_t mapped[2]) noexcept;

private:
  struct alignas(64) Slot {
    std::atomic<uint32_t> seq{0};
    std::atomic<bool> used{false};
    std::atomic<uint64_t> version{0};
    std::atomic<uint64_t> mapped[2]{};
    std::atomic<double> hz[kMtsKeys]{};
  };
  Slot t_[kMtsTables];
  std::atomic<uint64_t> changes_{0};
};

class MtsTables {
public:
  // Not RT (allocates its scratch). `out` null: the engine has no MTS-ESP output (process() returns at once).
  explicit MtsTables(std::shared_ptr<MtsOutput> out);
  ~MtsTables();
  MtsTables(const MtsTables&) = delete;
  MtsTables& operator=(const MtsTables&) = delete;

  // UI thread: the tables from the next block on (null: none — every table the previous image used is cleared).
  void publish(std::unique_ptr<const MtsTableImage> image);
  // UI thread: frees retired images the audio thread left (all of them when `audioStopped`).
  void collect(bool audioStopped);
  const std::shared_ptr<MtsOutput>& output() const noexcept { return out_; }

  // Audio thread, once per image block, after the timeline wrote the block's automation (Engine::onHook). RT-safe.
  void process(std::span<const float> params) noexcept;

  // Statistics (relaxed; tests): tables computed, tables written.
  uint64_t computed() const noexcept { return computed_.load(std::memory_order_relaxed); }
  uint64_t written() const noexcept { return written_.load(std::memory_order_relaxed); }

private:
  struct State;  // per output table: its last params, coefficients cache, last written Hz
  void compute(const MtsTableDesc& d, State& st, const float p[4], bool fresh) noexcept;  // RT-safe

  std::shared_ptr<MtsOutput> out_;
  std::atomic<const MtsTableImage*> current_{nullptr};
  std::atomic<uint64_t> epoch_{0};
  std::atomic<uint64_t> done_{0};
  struct Retired {
    std::unique_ptr<const MtsTableImage> image;
    uint64_t until;
  };
  std::unique_ptr<const MtsTableImage> owned_;  // UI thread
  std::vector<Retired> retired_;                // UI thread
  // Audio thread.
  const MtsTableImage* seen_ = nullptr;
  uint64_t seenEpoch_ = 0;  // AU.1: with seen_ (an image freed while the device was stopped can come back at its address)
  bool idle_ = false;               // PX.3 (X8): no image and every table cleared: process() has nothing to do
  std::unique_ptr<State[]> state_;  // kMtsTables
  std::atomic<uint64_t> computed_{0}, written_{0};
};

}  // namespace pq::engine
