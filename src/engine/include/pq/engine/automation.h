#pragma once

// Automation as a signal source (T3.16, SPEC §9.6): breakpoint lanes described as plain data (filled by T3.17's
// lowering), built into an immutable AutomationImage off the audio thread, published by the Timeline (timeline.h)
// and rendered per sample into audio-rate buffers, one per automated target. Unautomated params are not touched:
// they stay param-rate in the param block.
//
// The curve law is pq/core/automation_curve.h (Q39), shared with the document's edit operations and the views:
// evalAutomation(points, tick) is the reference every rendered sample matches (within 1e-6 relative; the renderer
// takes fast paths for constant, straight and curved segments under a constant tempo, and evaluates the law per
// sample otherwise). A sample's tick is the fractional tick of its exact time (TempoMap::samplesToTicks).

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/automation_curve.h"
#include "pq/core/grown_buffer.h"
#include "pq/core/result.h"
#include "pq/core/time.h"

namespace pq::engine {

using pq::evalAutomation;

// GR.5 / GR.12: AutomationLaneDesc::warpTrack of a lane without a home track (tuning params): never warped.
inline constexpr uint32_t kNoWarpTrack = 0xFFFFFFFFu;

struct AutomationPoint {
  Ticks tick = 0;       // arrangement ticks
  float value = 0.0f;   // in the target's own unit
  float curve = 0.0f;   // [−1, 1] curvature of the segment to the next point (Q39)
};

struct AutomationLaneDesc {
  // What the lane drives. The renderer only carries it: Timeline::writeAutomatedParams writes the lane's frame-0
  // value into params[target] (param-rate consumers).
  uint32_t target = 0;
  float emptyValue = 0.0f;              // the value of a lane without points
  std::vector<AutomationPoint> points;  // sorted by tick (points on one tick keep their order: a jump)
  // T2.6-fix2 (M3 review M6): an audio-rate consumer of the lane. Each block, Timeline::writeAutomatedParams stores
  // the lane's buffer in *tap while the block's values move, and null while the block is one constant (the consumer
  // then reads the param, which holds that constant). Set to null when the image is replaced. The pointee must
  // outlive every image that names it (the tuning node's TuningLiveInputs, pq/dsp/tuning_table.h). Audio thread.
  const float** tap = nullptr;
  // false: only the frame-0 value is rendered (the param is all any consumer reads): one value per lane per block
  // instead of a buffer nobody reads. Lanes with a tap always render per sample.
  bool perSample = true;
  // T6.2 (PDC): the lane's target sits behind this many frames of compensation (its unit's A_u, latency_plan.h): while
  // the transport plays, the timeline renders the lane at the song samples this many frames earlier
  // (AutomationRenderer::renderLane), so its param and (T6.2b) its tap's buffer are shifted alike, per sample.
  uint32_t shiftFrames = 0;
  // GR.5 (groove regions): whose automation warp the lane follows — the id of its owning track (the published
  // SequenceImage's automationWarp of that track), or kNoWarpTrack (straight). The timeline plays the
  // lane's points (unwarped song ticks u) at R(u): it reads the lane at R⁻¹ of the playhead (timeline.h "Automation").
  // GR.6: an owner that is not a track of the image follows its SequenceBuildOptions::laneWarps entry (none: unwarped;
  // SequenceImage::automationWarpOf).
  uint32_t warpTrack = kNoWarpTrack;
};

class AutomationImage {
public:
  struct Lane {
    uint32_t target;
    float emptyValue;
    uint32_t begin, end;  // into points()
    const float** tap;    // AutomationLaneDesc::tap
    bool perSample;       // AutomationLaneDesc::perSample || tap
    uint32_t shift;       // T6.2: AutomationLaneDesc::shiftFrames
    uint32_t warpTrack;   // GR.5: AutomationLaneDesc::warpTrack
  };

  // Off the audio thread (allocates). Points are stably sorted by tick. Errors: a non-finite value or curve.
  static Result<std::unique_ptr<AutomationImage>> build(std::span<const AutomationLaneDesc> lanes);

  // RT-safe accessors.
  std::span<const Lane> lanes() const noexcept { return lanes_; }
  // T6.2b: the lanes with a shift (rendered one by one at their own samples), ascending.
  std::span<const uint32_t> shiftedLanes() const noexcept { return shifted_; }
  uint32_t numLanes() const noexcept { return static_cast<uint32_t>(lanes_.size()); }
  std::span<const AutomationPoint> points(uint32_t lane) const noexcept {
    return {points_.data() + lanes_[lane].begin, points_.data() + lanes_[lane].end};
  }
  // evalAutomation on lane `lane` (the empty value for a lane without points). RT-safe.
  double valueAt(uint32_t lane, double tick) const noexcept {
    return evalAutomation(points(lane), tick, lanes_[lane].emptyValue);
  }
  // PX.8: whether some lane's value moves (a segment between different values, or a jump) anywhere in the ticks
  // [t0, t1) — a binary search over the image's merged motion intervals. RT-safe.
  bool movesIn(double t0, double t1) const noexcept;
  bool anyMotion() const noexcept { return !moveBegin_.empty(); }
  uint32_t maxShift() const noexcept { return maxShift_; }  // the largest Lane::shift
  // CP.10: where lanes step: two values on one tick (the points of a slope are no steps, however steep it is). By the clock
  // that reads them: the lanes of one shift and one warp together, a shifted clock also when its lanes move without a step.
  struct Steps {
    uint32_t shift, warpTrack;
    uint32_t lane;        // the first of them
    uint32_t begin, end;  // into the image's ticks
  };
  std::span<const Steps> steps() const noexcept { return steps_; }
  // The first step of `g` after `tick`; kNoStep: none. A binary search. RT-safe.
  static constexpr Ticks kNoStep = std::numeric_limits<Ticks>::max();
  Ticks stepAfter(const Steps& g, double tick) const noexcept;

private:
  std::vector<Lane> lanes_;
  std::vector<AutomationPoint> points_;
  std::vector<uint32_t> shifted_;
  std::vector<Ticks> moveBegin_, moveEnd_;  // PX.8: disjoint closed tick intervals of motion, ascending
  uint32_t maxShift_ = 0;
  std::vector<Steps> steps_;      // CP.10
  std::vector<Ticks> stepTicks_;  // per group ascending, each once
};

// The ticks of a run of consecutive samples: tick(i) = first + step · i under a constant tempo (exact up to
// rounding), or perSample[i] (exact per sample) while the tempo ramps. `exact` (optional) writes the exact tick of
// each sample: the renderer asks for it, once per run, when a breakpoint falls inside the run, so a sample right at
// a jump lands on the same side of it as evalAutomation(TempoMap::samplesToTicks(sample)) puts it.
struct TickSpan {
  double first = 0.0;
  double step = 0.0;
  const double* perSample = nullptr;
  void (*exact)(const void* user, double* out, uint32_t len) noexcept = nullptr;
  const void* user = nullptr;
  double at(uint32_t i) const noexcept { return perSample != nullptr ? perSample[i] : first + step * i; }  // RT-safe
};

// Renders an AutomationImage's lanes into one audio-rate buffer per lane (the Timeline owns one). Per lane an
// incremental cursor (the segment of the last rendered sample), so a block costs O(frames) for a moving value and
// O(1) for a constant one: a lane whose block is constant (before the first point, after the last, on a flat
// stretch, or while the transport is stopped) fills its buffer once; until its next point is reached (rest_) render()
// spends one compare on it, whatever the other lanes do.
class AutomationRenderer {
public:
  // Off the audio thread: buffers for up to maxLanes lanes of maxBlockFrames frames.
  // OPT E1: `lanesNow` of them have their buffer at once; the owner then calls growLanes before it hands an image over.
  void prepare(uint32_t maxLanes, uint32_t maxBlockFrames, uint32_t lanesNow = 0xFFFFFFFFu);
  // Off the audio thread, which may be rendering: buffers for images of up to `lanes` lanes (≤ maxLanes()).
  void growLanes(uint32_t lanes) { buf_.grow(stride_ * std::min(lanes, maxLanes_)); }
  size_t bufferBytes() const noexcept { return buf_.size() * sizeof(float); }  // the growing thread's

  // Audio thread: render `image` from now on (null: no lanes). Cursors re-seek, constant caches reset. RT-safe.
  void attach(const AutomationImage* image) noexcept;
  // Frames [frame, frame + len) of the block, whose samples have the ticks `ticks` (frame + len ≤ maxBlockFrames).
  // `wholeBlock`: this run is the whole block. Lanes with a shift are left to renderLane. RT-safe.
  void render(const TickSpan& ticks, uint32_t frame, uint32_t len, bool wholeBlock) noexcept;
  // T6.2b: one lane (a shifted one: its own ticks), the same paths as render(). Returns the tick before which the whole
  // buffer stays right for later runs (its next point; +inf: none), -inf when the run moved or was not the whole block.
  // RT-safe.
  double renderLane(uint32_t lane, const TickSpan& ticks, uint32_t frame, uint32_t len, bool wholeBlock) noexcept;
  // Every lane constant at its value at `tick` for frames [frame, frame + len) (transport stopped). RT-safe.
  void renderHold(double tick, uint32_t frame, uint32_t len, bool wholeBlock) noexcept;
  // GR.5: one lane constant at its value at `tick` (a warped lane's own tick). RT-safe.
  void renderHoldLane(uint32_t lane, double tick, uint32_t frame, uint32_t len, bool wholeBlock) noexcept;
  // GR.5: whether render() leaves `lane` to renderLane (attach sets it for lanes with a shift; the timeline also for
  // warped lanes, which read their own ticks). RT-safe.
  void setSeparate(uint32_t lane, bool separate) noexcept;
  bool separate(uint32_t lane) const noexcept { return lanes_[lane].separate != 0; }

  // RT-safe inspection. numLanes() is the attached image's lane count (capped at maxLanes()).
  uint32_t numLanes() const noexcept { return image_ != nullptr ? std::min(image_->numLanes(), maxLanes_) : 0u; }
  uint32_t maxLanes() const noexcept { return maxLanes_; }
  const float* buffer(uint32_t lane) const noexcept { return buf_.data() + static_cast<size_t>(lane) * stride_; }
  // True when the last block of `lane` was one constant (buffer() then holds it in every frame).
  bool constant(uint32_t lane) const noexcept { return lanes_[lane].constValid != 0; }
  // That constant, without a look into the buffer (constant(lane) only).
  float constantValue(uint32_t lane) const noexcept { return lanes_[lane].constValue; }
  uint64_t lookups() const noexcept { return lookups_; }  // lanes whose points were looked up so far (tests)
  uint32_t target(uint32_t lane) const noexcept { return image_->lanes()[lane].target; }
  const AutomationImage* image() const noexcept { return image_; }

private:
  struct LaneState {
    int64_t cursor;       // index (into the lane's points) of the last point with tick ≤ the last rendered tick; −1
    float constValue;
    uint8_t constValid;   // the whole buffer holds constValue
    uint8_t separate;     // GR.5: rendered by renderLane, not render() (setSeparate)
    uint8_t pad_[2];
  };
  void fillConst(uint32_t lane, float v, uint32_t frame, uint32_t len, bool wholeBlock) noexcept;
  void holdOne(uint32_t lane, double tick, uint32_t frame, uint32_t len, bool wholeBlock) noexcept;
  // One lane of a run: true when its values are one constant through it (holdUntil: its next point, if any).
  bool renderOne(uint32_t l, const TickSpan& ticks, uint32_t frame, uint32_t len, bool wholeBlock, double margin,
                 const double*& exact, double& holdUntil) noexcept;

  const AutomationImage* image_ = nullptr;
  uint32_t maxLanes_ = 0, maxBlock_ = 0;
  size_t stride_ = 0;
  GrownBuffer<float> buf_;       // maxLanes × stride (OPT E1: as many as the largest image so far)
  AlignedBuffer<double> exact_;  // TickSpan::exact's ticks for the current run
  bool allConst_ = false;        // the last render() found every lane constant over a whole block …
  double holdUntil_ = 0.0;       // … until this tick (the earliest next point of those lanes)
  double lastTick_ = 0.0;        // the tick of the last rendered sample
  // Per lane render() renders: the tick before which its buffer holds its value for every run that does not go back
  // (its next point; -inf: not known). Dense: a resting lane costs this one read.
  std::vector<double> rest_;
  uint64_t lookups_ = 0;
  std::vector<LaneState> lanes_;
};

}  // namespace pq::engine
