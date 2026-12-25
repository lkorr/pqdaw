#pragma once

// VS.52: hearing only what the processing of a group (or of the master) adds: what leaves its chain without what goes in
// (pq/dsp/chain_solo.h says which difference that is, and what of an EQ, a compressor, a reverb or a drive is in it).
//
//   where      ProjectProgram::process, after the graph, instead of the copy of the output bus into the device's block. No unit, no
//              bus, no edge of the graph: the units, their meters, prints, recordings and captures run on as they are, and nothing
//              is compiled. The metronome and the previews are mixed in later (Engine) and stay audible.
//   from what  the rings of the source taps (source_taps.h), which the same thread has filled right before: they are the delay
//              lines, up to half a second back. So it exists only while somebody looks, beside those taps.
//   when       a frame at a time and as late as that takes (ChainSolo::kFrame: 43 ms at 48 kHz), or as late as the way from the
//              chain to the device is anyway.
//   how loud   as loud as it is in the mix: times what the chains after it do to all of their sound (`through`), but never over the
//              highest peak the mix had lately (kFall).
//   switching  kFadeSeconds from the one to the other. It learns from the last kLearnSeconds of the rings first (a few blocks), until
//              then the mix goes on. A changed plan learns anew: silence for so long, not the mix; and from nothing that left the
//              chain before the plan was true (`since`): an old latency in the averages would leave the dry sound in what is added
//              for a second. Taken away between two blocks (the window closed): AddedStep lets the step die away.
//
// Threads: hear() and gone() any; the rest is the audio thread's, RT-safe. A plan is part of a SourceTaps and never changes.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/dsp/chain_solo.h"

namespace pq::engine {

struct SourceTap;

struct AddedPlan {
  struct Member {
    std::shared_ptr<SourceTap> tap;
    uint32_t back = 0;  // frames from its ring to `after`: its delay into the chain and the chain's latency
    bool operator==(const Member&) const = default;
  };
  struct Through {  // a chain it goes through on its way to the device
    std::vector<std::shared_ptr<SourceTap>> before;
    std::shared_ptr<SourceTap> after;
    bool operator==(const Through&) const = default;
  };
  uint64_t serial = 0;  // another one: it learns anew
  std::vector<Member> members;
  std::shared_ptr<SourceTap> after;
  std::vector<Through> through;
  uint32_t late = 0;  // frames from `after` to the device
  uint64_t since = 0;  // the tap frame it holds from: `after` has nothing of an older chain from there on. Can be still to come
  bool same(const AddedPlan& o) const { return serial == o.serial && members == o.members && after == o.after && through == o.through && late == o.late; }  // but `since`
  // That source has a new ring from now on. True: it is read here (and the plan needs another serial).
  bool replace(const SourceTap* was, const std::shared_ptr<SourceTap>& now) {
    bool any = false;
    const auto in = [&](std::shared_ptr<SourceTap>& x) { if (x.get() == was) x = now, any = true; };
    in(after);
    for (Member& m : members) in(m.tap);
    for (Through& t : through) {
      in(t.after);
      for (auto& x : t.before) in(x);
    }
    return any;
  }
  bool uses(const SourceTap* t) const noexcept {
    const auto in = [t](const auto& v) { return std::any_of(v.begin(), v.end(), [t](const auto& x) { return x.get() == t; }); };
    return after.get() == t || std::any_of(members.begin(), members.end(), [t](const Member& m) { return m.tap.get() == t; }) ||
           std::any_of(through.begin(), through.end(), [&](const Through& x) { return x.after.get() == t || in(x.before); });
  }
};

class AddedSolo {
public:
  static constexpr double kFadeSeconds = 0.01, kLearnSeconds = 0.25, kFall = 6.0;  // dB a second
  static constexpr size_t kMostThrough = 8;  // (deeper in: as loud as it leaves the eighth)
  AddedSolo(double sampleRate, uint32_t maxBlockFrames);  // allocates

  void hear(bool on) noexcept { on_.store(on, std::memory_order_relaxed); }
  // Not heard and faded out: whoever holds it may let go of it.
  bool gone() const noexcept { return gone_.load(std::memory_order_relaxed); }

  struct Played {
    bool heard = false;  // not only the mix
    bool broke = false;  // what is heard does not follow on the last block (AddedStep)
    bool hides = false;  // the mix sounds and is not heard: the engine must not take the silence for a rest
  };
  // The first two channels of `out` hold the block's `n` frames of the mix; `end`: the tap frame after them (SourceClock::frame).
  // RT-safe.
  Played play(const AddedPlan& plan, uint64_t end, float* const* out, uint32_t channels, uint32_t n) noexcept;

private:
  static constexpr uint32_t kHop = dsp::ChainSolo::kHop, kFrame = dsp::ChainSolo::kFrame;
  void begin(const AddedPlan& plan, uint64_t end) noexcept;
  bool learn(const AddedPlan& plan) noexcept;
  bool add(const SourceTap& tap, uint32_t back, float* const to[2]) noexcept;
  float* hop(uint32_t i) noexcept { return hops_.data() + size_t{i} * kHop; }

  dsp::ChainSolo fit_;
  AlignedBuffer<float> hops_;  // kHop frames each: before L, R, after L, R, added L, R, and one to read into
  AlignedBuffer<float> done_;  // L, then R: a ring of what is ready, by tap frame
  AlignedBuffer<float> x_;     // L, then R: a block
  uint32_t mask_ = 0, room_ = 0, learnFrames_ = 0;
  float fade_ = 0.0f, fall_ = 0.0f, open_ = 0.0f;  // a frame: of a fade; of the held peak and of the limit, as exponents
  double forget_ = 0.0;                            // a hop: of the powers

  // Tap frames (of `after`): where it began to learn, the next hop.
  uint64_t serial_ = 0, from_ = 0, next_ = 0;
  uint32_t extra_ = 0;                               // of AddedPlan::late, what a frame's time does not cover
  bool was_ = false, played_ = false;
  float mix_ = 1.0f, added_ = 0.0f;                  // how much is heard of each
  float held_ = 0.0f, level_ = 1.0f, limit_ = 1.0f;  // the mix's peak; what `through` does to it; what keeps it under the peak
  float levelNow_ = 1.0f;
  std::array<std::array<double, 2>, kMostThrough> power_{};  // before and after each of `through`

  std::atomic<bool> on_{true}, gone_{false};
};

}  // namespace pq::engine
