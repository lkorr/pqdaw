#pragma once

// VS.1 (docs/plans/VS.md): what the Visualizer hears of the engine. While somebody looks, the program copies the bus of
// every looked-at SOURCE SLOT (ProjectLayout::busView: a track's `out`) into that slot's ring, once per image block
// after every unit ran, and says beside it which part of the song the block was.
//
//   who          ProjectProgram::setSourceTaps hands a SourceTaps over by one atomic pointer (no compile, no topology); null,
//                nobody looks: one load per block for all of it. A changed set of slots is a new SourceTaps that shares
//                the rings that stay and the clock.
//   which bus    the slot is the publisher's number for a track. What carries it is the topology the audio thread runs,
//                so a ring never gets another track's bus, whatever is being published. A slot without a bus there (a
//                track not compiled yet, or gone) gets silence.
//   tap frames   the frames counted while somebody looks: SourceClock::frame. They stand still while the engine sleeps
//                (then no block runs): that is a pause for the reader, not a gap. Every ring of the set moves with every
//                block, so ring frame i is tap frame origin + i.
//   silence      a silent bus writes zeros and leaves `loud` where it is: the reader knows without looking at them.
//
// These taps have no TapActivity (tap_activity.h): what moves on an `out` is heard, and then the engine is awake; what is
// not heard (a muted group's member) prints nothing while the transport stands still, so the engine may sleep on it. They
// sit on the bus and never in UnitImage::signalTaps: listening to a track's `out` does not count as reading its inside.
//
// Threads: the audio thread writes (RT-safe: copies, no allocation), one reader (the app's analysis worker).
//
// VS.52: `solo` (null: one compare per block): only what a chain adds is heard. It is made of these rings, which the audio thread
// reads back itself, and stands in the place of the output bus where that is copied into the device's block: added_solo.h.

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "pq/core/cache_line.h"
#include "pq/core/spsc_ring.h"
#include "pq/core/tap_ring.h"
#include "pq/engine/added_solo.h"

namespace pq::engine {

inline constexpr uint32_t kMaxSourceSlots = 4096;  // slots are below this
inline constexpr uint32_t kNoSourceSlot = 0xFFFFFFFFu;

// Where in the song the tapped frames were: one piece per image block, two where the position jumps inside it.
struct SourceClock {
  struct Piece {
    uint64_t frame = 0;          // the tap frame it starts at
    uint32_t frames = 0;
    bool playing = false;
    double tick = 0.0;           // the song position at its first frame
    double ticksPerFrame = 0.0;  // 0 while stopped
  };
  // Allocates. The reader may fall this many blocks behind before pieces are lost (their frames then print nothing).
  explicit SourceClock(uint32_t capacityPow2 = 4096) : pieces(capacityPow2) {}
  SpscRing<Piece> pieces;
  // Frames tapped so far; the audio thread's, stored after the block's rings and pieces.
  alignas(kHotLineSeparation) std::atomic<uint64_t> frame{0};
};

struct SourceTap {
  static constexpr uint64_t kNever = ~uint64_t{0};
  explicit SourceTap(uint32_t capacityPow2, uint32_t maxWriteFrames) : ring(2, capacityPow2, maxWriteFrames) { ring.addReader(); }
  TapRing ring;                         // L, R (a mono bus: twice the same)
  std::atomic<uint64_t> origin{kNever};  // the tap frame of ring frame 0: known from its first block on
  std::atomic<uint64_t> loud{0};         // the ring frame after the newest block that was not silent; stored before it
};

struct SourceTaps {
  struct Entry {
    uint32_t slot = kNoSourceSlot;
    std::shared_ptr<SourceTap> tap;
  };
  std::vector<Entry> taps;
  std::shared_ptr<SourceClock> clock;  // never null
  std::shared_ptr<AddedSolo> solo;     // the same one from set to set; its state is the audio thread's
  AddedPlan added;                     // … what it plays: every ring of it is in `taps`
};

}  // namespace pq::engine
