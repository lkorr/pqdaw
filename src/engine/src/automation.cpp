#include "pq/engine/automation.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace pq::engine {

namespace {

// Curved segments with |K·curve| at least this use the geometric recurrence (e^{k·x} advances by one constant factor
// per sample under a constant tempo); below it the recurrence's E − 1 would lose too many digits relative to
// expm1(k), so the law is evaluated per sample (straight lines below kAutomationLinearK are a separate fast path).
constexpr double kGeometricMinK = 1e-3;

constexpr double kInf = std::numeric_limits<double>::infinity();  // AutomationRenderer::rest_: -kInf = not known

// Index of the last point with tick ≤ t, or −1.
int64_t lastAtOrBefore(std::span<const AutomationPoint> pts, double t) noexcept {
  const auto it = std::upper_bound(pts.begin(), pts.end(), t, [](double v, const AutomationPoint& p) noexcept {
    return v < static_cast<double>(p.tick);
  });
  return static_cast<int64_t>(it - pts.begin()) - 1;
}

// The cursor for tick t, from the previous one (O(1) when t moved forward by less than a segment).
int64_t seekCursor(std::span<const AutomationPoint> pts, int64_t c, double t) noexcept {
  const int64_t n = static_cast<int64_t>(pts.size());
  if (c < -1 || c >= n) return lastAtOrBefore(pts, t);
  if (c >= 0 && static_cast<double>(pts[static_cast<size_t>(c)].tick) > t) return lastAtOrBefore(pts, t);  // backwards
  for (int k = 0; k < 4; ++k) {  // a few steps forward, then a binary search
    if (c + 1 >= n || static_cast<double>(pts[static_cast<size_t>(c + 1)].tick) > t) return c;
    ++c;
  }
  return lastAtOrBefore(pts, t);
}

// evalAutomation at t with the cursor already at the last point ≤ t.
double valueWithCursor(std::span<const AutomationPoint> pts, int64_t c, double t) noexcept {
  if (c < 0) return pts.front().value;
  const size_t i = static_cast<size_t>(c);
  if (i + 1 >= pts.size() || static_cast<double>(pts[i].tick) == t) return pts[i].value;
  return automationSegmentValue(pts[i], pts[i + 1], t);
}

}  // namespace

Result<std::unique_ptr<AutomationImage>> AutomationImage::build(std::span<const AutomationLaneDesc> lanes) {
  auto img = std::unique_ptr<AutomationImage>(new AutomationImage());
  size_t total = 0;
  for (const AutomationLaneDesc& l : lanes) total += l.points.size();
  if (total >= 0xFFFFFFFFull) return Error{ErrorCode::InvalidArgument, "AutomationImage: too many points", {}};
  img->lanes_.reserve(lanes.size());
  img->points_.reserve(total);
  for (const AutomationLaneDesc& l : lanes) {
    if (!std::isfinite(l.emptyValue))
      return Error{ErrorCode::InvalidArgument, "AutomationImage: lane " + std::to_string(l.target) + ": bad value", {}};
    Lane lane{l.target, l.emptyValue, static_cast<uint32_t>(img->points_.size()), 0, l.tap,
              l.perSample || l.tap != nullptr, l.shiftFrames, l.warpTrack};
    for (const AutomationPoint& p : l.points) {
      if (!std::isfinite(p.value) || !std::isfinite(p.curve))
        return Error{ErrorCode::InvalidArgument,
                     "AutomationImage: lane " + std::to_string(l.target) + ": non-finite point", {}};
      img->points_.push_back(p);
    }
    lane.end = static_cast<uint32_t>(img->points_.size());
    const auto b = img->points_.begin() + lane.begin, e = img->points_.begin() + lane.end;
    auto byTick = [](const AutomationPoint& x, const AutomationPoint& y) noexcept { return x.tick < y.tick; };
    if (!std::is_sorted(b, e, byTick)) std::stable_sort(b, e, byTick);
    if (lane.shift != 0) img->shifted_.push_back(static_cast<uint32_t>(img->lanes_.size()));  // T6.2b
    img->lanes_.push_back(lane);
  }
  // PX.8: where some lane's value moves — a segment between points of different values, or a jump (points of different
  // values on one tick) — as sorted, merged tick intervals (Timeline::subBlocksAhead). Before the first and after the
  // last point a lane holds.
  std::vector<std::pair<Ticks, Ticks>> moving;
  std::vector<std::tuple<uint32_t, uint32_t, Ticks, uint32_t>> steps;  // CP.10: shift, warp, tick (kNoStep: only that it moves), lane
  for (uint32_t l = 0; l < img->lanes_.size(); ++l) {
    const Lane& lane = img->lanes_[l];
    img->maxShift_ = std::max(img->maxShift_, lane.shift);
    bool moves = false;
    for (uint32_t i = lane.begin; i + 1 < lane.end; ++i) {
      const Ticks a = img->points_[i].tick, b = img->points_[i + 1].tick;
      if (img->points_[i].value == img->points_[i + 1].value) continue;
      moving.emplace_back(a, b);
      moves = true;
      if (a == b) steps.emplace_back(lane.shift, lane.warpTrack, a, l);
    }
    if (moves && lane.shift != 0) steps.emplace_back(lane.shift, lane.warpTrack, kNoStep, l);
  }
  std::sort(steps.begin(), steps.end());
  for (const auto& [shift, warp, tick, lane] : steps) {
    if (img->steps_.empty() || img->steps_.back().shift != shift || img->steps_.back().warpTrack != warp) {
      const auto at = static_cast<uint32_t>(img->stepTicks_.size());
      img->steps_.push_back({shift, warp, lane, at, at});
    }
    Steps& g = img->steps_.back();
    if (tick == kNoStep || (g.end != g.begin && img->stepTicks_.back() == tick)) continue;
    img->stepTicks_.push_back(tick);
    ++g.end;
  }
  std::sort(moving.begin(), moving.end());
  for (const auto& [a, b] : moving) {
    if (!img->moveEnd_.empty() && a <= img->moveEnd_.back()) {
      img->moveEnd_.back() = std::max(img->moveEnd_.back(), b);
      continue;
    }
    img->moveBegin_.push_back(a);
    img->moveEnd_.push_back(b);
  }
  return img;
}

bool AutomationImage::movesIn(double t0, double t1) const noexcept {  // RT-safe
  // The last interval starting before t1 (the intervals are disjoint and sorted, so their ends are sorted too).
  const auto it = std::lower_bound(moveBegin_.begin(), moveBegin_.end(), t1,
                                   [](Ticks a, double t) noexcept { return static_cast<double>(a) < t; });
  if (it == moveBegin_.begin()) return false;
  return static_cast<double>(moveEnd_[static_cast<size_t>(it - moveBegin_.begin()) - 1]) >= t0;
}

Ticks AutomationImage::stepAfter(const Steps& g, double tick) const noexcept {  // RT-safe
  const Ticks *b = stepTicks_.data() + g.begin, *e = stepTicks_.data() + g.end;
  const Ticks* it = std::upper_bound(b, e, tick, [](double t, Ticks a) noexcept { return t < static_cast<double>(a); });
  return it != e ? *it : kNoStep;
}

void AutomationRenderer::prepare(uint32_t maxLanes, uint32_t maxBlockFrames, uint32_t lanesNow) {
  maxLanes_ = maxLanes;
  maxBlock_ = std::max(maxBlockFrames, 1u);
  stride_ = (static_cast<size_t>(maxBlock_) + 15u) & ~size_t{15};
  buf_ = GrownBuffer<float>(stride_ * maxLanes);
  growLanes(lanesNow);
  exact_ = AlignedBuffer<double>(maxBlock_);
  lanes_.assign(std::max(maxLanes, 1u), LaneState{-2, 0.0f, 0, 0, {}});
  rest_.assign(lanes_.size(), -kInf);
  image_ = nullptr;
}

void AutomationRenderer::attach(const AutomationImage* image) noexcept {  // RT-safe
  image_ = image;
  allConst_ = false;
  const uint32_t n = numLanes();  // (the image's: a state beyond them is read by nothing until an image has that lane)
  for (uint32_t i = 0; i < n; ++i) {
    LaneState& l = lanes_[i];
    l.cursor = -2;  // re-seek
    l.constValid = 0;
    l.separate = image->lanes()[i].shift != 0 ? 1 : 0;  // T6.2b: shifted lanes render at their own samples
    rest_[i] = -kInf;
  }
}

void AutomationRenderer::setSeparate(uint32_t lane, bool separate) noexcept {  // RT-safe
  LaneState& l = lanes_[lane];
  if ((l.separate != 0) == separate) return;
  l.separate = separate ? 1 : 0;
  rest_[lane] = -kInf;
  allConst_ = false;  // render()'s all-constant shortcut covered (or skipped) this lane: re-check every lane
}

void AutomationRenderer::fillConst(uint32_t lane, float v, uint32_t frame, uint32_t len,
                                   bool wholeBlock) noexcept {  // RT-safe
  LaneState& st = lanes_[lane];
  if (st.constValid && st.constValue == v) return;  // the whole buffer already holds v
  float* b = buf_.data() + static_cast<size_t>(lane) * stride_;
  if (wholeBlock) {
    std::fill(b, b + maxBlock_, v);
    st.constValue = v;
    st.constValid = 1;
  } else {
    std::fill(b + frame, b + frame + len, v);
    st.constValid = 0;
  }
}

void AutomationRenderer::renderHold(double tick, uint32_t frame, uint32_t len, bool wholeBlock) noexcept {  // RT-safe
  allConst_ = false;  // the next render() re-checks every lane
  const uint32_t n = numLanes();
  for (uint32_t l = 0; l < n; ++l) holdOne(l, tick, frame, len, wholeBlock);
}

void AutomationRenderer::renderHoldLane(uint32_t lane, double tick, uint32_t frame, uint32_t len,
                                        bool wholeBlock) noexcept {  // RT-safe
  if (lane >= numLanes()) return;
  allConst_ = false;
  holdOne(lane, tick, frame, len, wholeBlock);
}

void AutomationRenderer::holdOne(uint32_t l, double tick, uint32_t frame, uint32_t len, bool wholeBlock) noexcept {  // RT-safe
  rest_[l] = -kInf;  // (the value at one tick: what plays next looks again)
  const auto pts = image_->points(l);
  float v = image_->lanes()[l].emptyValue;
  if (!pts.empty()) {
    lanes_[l].cursor = seekCursor(pts, lanes_[l].cursor, tick);
    v = static_cast<float>(valueWithCursor(pts, lanes_[l].cursor, tick));
  }
  fillConst(l, v, frame, len, wholeBlock);
}

void AutomationRenderer::render(const TickSpan& ticks, uint32_t frame, uint32_t len, bool wholeBlock) noexcept {  // RT-safe
  if (len == 0) return;
  const uint32_t n = numLanes();
  const double t0 = ticks.at(0);
  const double tLast = ticks.at(len - 1);
  // Interpolated ticks may differ from the exact ones in the last bits: a breakpoint within this margin of the run
  // counts as inside it, so that run takes the exact per-sample path.
  const double margin = ticks.perSample != nullptr ? 0.0 : 1e-6 + 1e-12 * std::abs(tLast);
  // Every lane constant through this whole block (the last block was, nothing moved backwards, no lane's next point
  // is reached): the buffers already hold the values. O(1) per block.
  if (wholeBlock && allConst_ && t0 >= lastTick_ && tLast + margin < holdUntil_) {
    lastTick_ = tLast;
    return;
  }
  if (t0 < lastTick_) std::fill_n(rest_.begin(), n, -kInf);  // backwards (a locate, a loop wrap): look again
  bool allConst = wholeBlock;
  double holdUntil = kInf;
  const double* exact = ticks.perSample;  // fetched on first need
  for (uint32_t l = 0; l < n; ++l) {
    if (wholeBlock && tLast + margin < rest_[l]) {  // at rest: the buffer holds its value already
      holdUntil = std::min(holdUntil, rest_[l]);
      continue;
    }
    if (lanes_[l].separate) continue;  // T6.2b / GR.5: renderLane, at its own samples / ticks
    double hold = kInf;
    const bool still = renderOne(l, ticks, frame, len, wholeBlock, margin, exact, hold);
    // Whole blocks only: a run after a loop wrap or a count-in's end may hold no frame a block-rate lane is read at; it
    // looks nothing up then, and says nothing about where the lane stands.
    rest_[l] = wholeBlock && still && lanes_[l].constValid != 0 ? hold : -kInf;
    if (still) holdUntil = std::min(holdUntil, hold);
    else allConst = false;
  }
  allConst_ = allConst;
  holdUntil_ = holdUntil;
  lastTick_ = tLast;
}

double AutomationRenderer::renderLane(uint32_t lane, const TickSpan& ticks, uint32_t frame, uint32_t len,
                                      bool wholeBlock) noexcept {  // RT-safe
  if (len == 0 || lane >= numLanes()) return -kInf;
  const double tLast = ticks.at(len - 1);
  const double margin = ticks.perSample != nullptr ? 0.0 : 1e-6 + 1e-12 * std::abs(tLast);
  const double* exact = ticks.perSample;
  double hold = kInf;
  const bool still = renderOne(lane, ticks, frame, len, wholeBlock, margin, exact, hold);
  return still && wholeBlock && lanes_[lane].constValid != 0 ? hold : -kInf;
}

bool AutomationRenderer::renderOne(uint32_t l, const TickSpan& ticks, uint32_t frame, uint32_t len, bool wholeBlock,
                                   double margin, const double*& exact, double& holdUntil) noexcept {  // RT-safe
  // A block-rate lane (AutomationLaneDesc::perSample false) is read at frame 0 only: later runs of the block skip
  // it, and its value paths below compute one sample (cnt), the same value the per-sample paths give frame 0.
  const bool blockRate = !image_->lanes()[l].perSample;
  if (blockRate && frame != 0) return true;
  const uint32_t cnt = blockRate ? 1u : len;
  ++lookups_;
  const auto pts = image_->points(l);
  if (pts.empty()) {
    fillConst(l, image_->lanes()[l].emptyValue, frame, len, wholeBlock);
    return true;
  }
  const double t0 = ticks.at(0);
  const double tLast = ticks.at(len - 1);
  LaneState& st = lanes_[l];
  int64_t c = seekCursor(pts, st.cursor, t0);
  const int64_t np = static_cast<int64_t>(pts.size());
  const bool crosses = c + 1 < np && static_cast<double>(pts[static_cast<size_t>(c + 1)].tick) <= tLast + margin;
  // Constant: before the first point, after the last, or on a flat segment.
  if (!crosses && (c < 0 || c + 1 >= np || pts[static_cast<size_t>(c)].value == pts[static_cast<size_t>(c + 1)].value)) {
    st.cursor = c;
    fillConst(l, pts[static_cast<size_t>(c < 0 ? 0 : c)].value, frame, len, wholeBlock);
    if (c + 1 < np) holdUntil = std::min(holdUntil, static_cast<double>(pts[static_cast<size_t>(c + 1)].tick));
    return true;
  }
  float* out = buf_.data() + static_cast<size_t>(l) * stride_ + frame;
  st.constValid = 0;
  if (!crosses && ticks.perSample == nullptr) {
    // One segment a → b and a constant tempo: x is linear in the sample index.
    const AutomationPoint& a = pts[static_cast<size_t>(c)];
    const AutomationPoint& b = pts[static_cast<size_t>(c + 1)];
    const double ta = static_cast<double>(a.tick);
    const double inv = 1.0 / static_cast<double>(b.tick - a.tick);
    const double va = a.value, dv = static_cast<double>(b.value) - a.value;
    const double k = kAutomationCurveK * a.curve;
    if (std::abs(k) < kAutomationLinearK) {
      for (uint32_t i = 0; i < cnt; ++i) out[i] = static_cast<float>(va + dv * ((ticks.first + ticks.step * i - ta) * inv));
    } else if (std::abs(k) >= kGeometricMinK) {
      // e^{k·x(i)} = e^{k·x0} · (e^{k·dx})^i; relative error ≤ len · ulp, far below 1e-6 of the segment.
      const double x0 = (ticks.first - ta) * inv;
      const double r = std::exp(k * ticks.step * inv);
      const double scale = dv / std::expm1(k);
      double e = std::exp(k * x0);
      for (uint32_t i = 0; i < cnt; ++i) {
        out[i] = static_cast<float>(va + scale * (e - 1.0));
        e *= r;
      }
    } else {
      for (uint32_t i = 0; i < cnt; ++i) {
        const double x = (ticks.first + ticks.step * i - ta) * inv;
        out[i] = static_cast<float>(va + dv * automationShape(x, a.curve));
      }
    }
    st.cursor = c;
    return false;
  }
  // General case (a breakpoint inside the run, or a ramping tempo): the law per sample, at exact ticks.
  if (exact == nullptr && ticks.exact != nullptr) {
    ticks.exact(ticks.user, exact_.data(), len);
    exact = exact_.data();
  }
  for (uint32_t i = 0; i < cnt; ++i) {
    const double t = exact != nullptr ? exact[i] : ticks.at(i);
    while (c + 1 < np && static_cast<double>(pts[static_cast<size_t>(c + 1)].tick) <= t) ++c;
    out[i] = static_cast<float>(valueWithCursor(pts, c, t));
  }
  st.cursor = c;
  return false;
}

}  // namespace pq::engine
