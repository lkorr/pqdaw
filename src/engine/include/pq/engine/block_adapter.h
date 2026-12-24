#pragma once

#include <cstdint>

#include "pq/core/aligned_buffer.h"
#include "pq/engine/audio_block.h"

namespace pq::engine {

// PX.8: the largest engine block (the images' maxBlockFrames in the app, LinkConfig::blockFrames).
inline constexpr uint32_t kEngineMaxBlockFrames = 256;
// PX.8: the block below kEngineMaxBlockFrames (a device buffer < 256), and the sub-block a larger block runs as when
// something evaluated once per block would get coarser at the large one (Engine::process, Timeline::subBlocksAhead:
// moving automation, a loop wrap, a count-in's end). ≈ 1.3 ms at 48 kHz.
inline constexpr uint32_t kEngineSubBlockFrames = 64;
// CP.10: the steps of automation lanes begin blocks (Timeline::cutAhead), but not less than this after such a block's first
// frame: 0.3 ms late is not heard, and a song full of steps costs at most five blocks where it cost one.
inline constexpr uint32_t kCutApart = 16;

// PX.8 (user, Q?-PX.0-c): the engine block for a device buffer of `deviceFrames`. Below 256 frames: 64. From 256 on:
// the buffer's largest divisor in [64, min(maxBlock, 256)] that is a multiple of 16 (whole 64-byte lines per block) —
// 256 for 256 / 512 / 1024, 240 for 480 (shared WASAPI at 48 kHz), 192 for 384 — so the adapter runs direct: whole
// engine blocks per callback, no added latency, an even load; without one (441, …): 64, through the FIFO (+64 frames)
// unless 64 divides the buffer, as before PX.8. Never above maxBlock (≥ 1).
constexpr uint32_t engineBlockFor(uint32_t deviceFrames, uint32_t maxBlock) noexcept {
  if (maxBlock < kEngineSubBlockFrames) return maxBlock == 0 ? 1u : maxBlock;
  if (deviceFrames < kEngineMaxBlockFrames) return kEngineSubBlockFrames;
  const uint32_t hi = maxBlock < kEngineMaxBlockFrames ? maxBlock : kEngineMaxBlockFrames;
  for (uint32_t d = hi - hi % 16; d > kEngineSubBlockFrames; d -= 16)
    if (deviceFrames % d == 0) return d;
  return kEngineSubBlockFrames;
}

// PX.8: the images' block (their maxBlockFrames) for an engine block: 64 for 64 (a 64-frame block in 256-frame images
// costs more: the buffers' footprint), else 256. Two geometries, both in the AOT seed.
constexpr uint32_t engineImageBlockFor(uint32_t block) noexcept {
  return block <= kEngineSubBlockFrames ? kEngineSubBlockFrames : kEngineMaxBlockFrames;
}

// Runs an engine callback at a fixed internal block size (SPEC §2). Sits between a device (which calls
// deviceCallback() with whatever frame count it uses) and the engine (which is always called with exactly
// blockFrames frames for the life of a stream). PX.8: the block is chosen per stream from the device buffer
// (engineBlockFor: up to 256, a divisor of the buffer), in images of engineImageBlockFor's block (the app rebuilds its
// engine when the device's block needs other images: ProjectLink::setBlockFrames).
// Nothing the engine evaluates once per block is coarser at 256 than at 64 (docs/plans/PX.md "X3 inventory"): events,
// voice signals, transport jumps and kernels are sample-accurate within the block; params step once per block and
// every audio-rate read of them is ramped, over 20 ms or from call to call (pq/graph/schedule.h "Param ramps"); a block in which automation
// moves (or the loop wraps, or a count-in ends) runs as 64-frame sub-blocks (Engine::process). Live playback at
// another block than an offline render is not bit-identical to it.
//
// Two modes, chosen in prepare() from the device buffer size:
// - Direct (deviceFrames is a multiple of blockFrames, e.g. 480 = 15 × 32, 256 = 8 × 32): the engine runs
//   deviceFrames / blockFrames times on pointers into the device buffers. No copies, no added latency.
// - FIFO (any other size, e.g. 37 or 1): input is gathered into a blockFrames FIFO and output is played from the
//   previous engine block. Adds exactly blockFrames frames of latency, costs one copy in and one copy out.
// If a direct-mode stream ever delivers a frame count that is not a multiple of blockFrames (backends with a
// fixed buffer never do), the adapter switches to FIFO mode for the rest of the stream: output shifts by
// blockFrames frames once, and modeSwitches() counts it.
class BlockAdapter {
public:
  static constexpr uint32_t kMaxBlockFrames = 4096;

  // Off the audio thread. Allocates the FIFOs (zeroed). blockFrames in [1, kMaxBlockFrames], channel counts
  // ≤ kMaxChannels. Returns false on invalid arguments.
  bool prepare(AudioCallback engine, uint32_t numIn, uint32_t numOut, uint32_t blockFrames, uint32_t deviceFrames);

  // The callback to give to an AudioDevice. Its numIn/numOut must match prepare().
  AudioCallback deviceCallback() noexcept { return {&BlockAdapter::onDevice, this}; }

  // One device callback. RT-safe.
  void process(const AudioBlock& device) noexcept;

  // TB.2: as after prepare() with nothing gathered and nothing left to play (another engine runs from the next callback
  // on); the mode and the engine time go on. The audio thread, or while it does not run. RT-safe.
  void reset() noexcept;

  bool directMode() const noexcept { return direct_; }
  uint32_t latencyFrames() const noexcept { return direct_ ? 0 : blockFrames_; }
  uint32_t blockFrames() const noexcept { return blockFrames_; }
  uint64_t modeSwitches() const noexcept { return modeSwitches_; }
  int64_t engineFrames() const noexcept { return engineTime_; }

private:
  static void onDevice(void* self, const AudioBlock& block) noexcept {  // RT-safe
    static_cast<BlockAdapter*>(self)->process(block);
  }
  void runEngine(const float* const* in, float* const* out, int64_t hostTime, int32_t hostOffset) noexcept;
  void processFifo(const AudioBlock& device) noexcept;

  AudioCallback engine_{};
  uint32_t numIn_ = 0;
  uint32_t numOut_ = 0;
  uint32_t blockFrames_ = 0;
  uint32_t pos_ = 0;  // FIFO fill position in [0, blockFrames)
  bool direct_ = false;
  uint64_t modeSwitches_ = 0;
  int64_t engineTime_ = 0;
  AlignedBuffer<float> fifo_;  // numIn + numOut channels × blockFrames
  float* inFifo_[kMaxChannels] = {};
  float* outFifo_[kMaxChannels] = {};
};

}  // namespace pq::engine
