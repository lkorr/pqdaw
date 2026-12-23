// MX.3 (docs/plans/MX.md "MX.3"; pq/document/panel.h "Trace taps"): the TRACE SCOPE — a "scope" element bound to two or
// three Signals (doc::elementTraces) draws one (or all) of them from the ONE tap the lowering gives those signals
// (signal_tap(beat, s0, s1, s2): one ring, so the traces are the same samples). Any panel can place it; the Math
// module's face places three (A, B, Out) and they line up in time:
//
//   window   every trace scope of one tap SHARES one window (TraceWindow, by the feed): its newest frames of the three
//            signals and ONE frame (start, span) from dsp::ScopeTracker run on slot 0 (PQ Meter's pitch-aligned 52 ms
//            span, the Oscilloscope's defaults) — computed once per feed update, whichever scope polls first; the
//            panel repaints whole after a poll, so all of them draw the same samples.
//   style    `trace` first | second | third | all (which slot it draws; colours: slot 0 the waveform green, 1 salmon,
//            2 the accent blue, then again); `slot` (MX.7a) ≥ 0: the slot it draws, whatever `trace` says — any slot of
//            a tap of up to doc::kMaxTraceSignals signals (a slot the tap does not have draws nothing); `scale` auto |
//            gate (a 0 / 1 trace: 0 at the bottom rule, 1 at the top rule); `colour` (MX.7) auto (by slot, as above) |
//            first | second | third: that colour whatever the slot (a face of many strips says which are inputs and
//            which the output instead of repeating three colours down its rows); `name` (MX.7): what the hover info
//            calls the trace ("" = A / B / Out / Trace n by slot).
//   slots    (MX.7a) the window copies slot 0 (the trigger's) and the slots its scopes draw, not all of a wide tap.
//   scroll   (TD.2) style `mode` trigger (the frame above) | scroll: the newest `seconds` (0.25 … 10, default 2)
//            across the width, the newest at the right edge. Each poll folds only the frames new since the last into
//            kScrollColumns min / max columns per drawn slot (ScrollHistory): no history of samples, no re-read of it.
//   colours  (TD.2) `colours` "a|b|c": slot k's colour, overriding `colour` — first / second / third (the slot
//            colours), grey (a quiet reference trace), or a theme token (accent, value, signal, …).
//   ticks    (TD.2) `ticks` = slot k ≥ 0: that slot (a 0 / 1 signal: a bang, a gate) is drawn as short vertical marks
//            at the top of the plot where it is > 0.5, not as a trace.
//   level    (TD.2) a CONTROL binding after the signals (doc::elementTraces stops at it: no tap): a horizontal line at
//            the control's value on the scope's scale, dragged up and down (one gesture: one undo step; Shift: fine) —
//            a threshold drawn over what it is the threshold of. The scope is interactive only within kLevelHit of
//            the line, so a press elsewhere still moves the block.
//   range    (BR.A) auto: −1 … 1 by default; a value beyond it widens the range SLOWLY to what the drawn signals spanned
//            over the last ~5 s (RangeTracker: the min / max of each frame shown into 20 buckets of 0.25 s, the range
//            eased toward theirs — out with τ 0.4 s, back toward ±1 with τ 1.2 s as old extremes age out). Per frame:
//            one pass over the shown samples (the trace walks them anyway) and 20 compares; no sort, no history of
//            samples.
//   costs    the feed is acquired on the first paint and let go when the scope stops being painted (a poll finds no
//            paint for 0.5 s, asks for one, none comes: the Oscilloscope face's rule), so a panel off screen or a hidden
//            element reads nothing; the tap then costs the audio thread one relaxed load per block. A paint draws the
//            static backdrop from tiles and one trace (≤ one point per device px column: the min / max envelope when
//            denser). UI thread only.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "elements_internal.h"
#include "pq/dsp/scope.h"
#include "pq/ui/lines.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/panel/trace_scope.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kTraces[] = {"first", "second", "third", "all"};
constexpr std::string_view kScales[] = {"auto", "gate"};
constexpr std::string_view kColourChoices[] = {"auto", "first", "second", "third"};
constexpr std::string_view kModes[] = {"trigger", "scroll"};  // TD.2
constexpr float kInset = 3.0f;    // the plot inside the box (units)
constexpr double kEnvelopeSpp = 4.0;  // denser than this: the min / max envelope

// BR.A: the auto range — −1 … 1, widened to the extremes of the last kBuckets · kBucketSeconds, eased.
class RangeTracker {
public:
  static constexpr int kBuckets = 20;
  static constexpr double kBucketSeconds = 0.25;   // 20 · 0.25 s = the 5 s window
  static constexpr double kOutTau = 0.4, kInTau = 1.2;  // seconds: widening, relaxing

  // The extremes of one frame shown at time `now` (seconds).
  void add(float lo, float hi, double now) {
    advance(now);
    Bucket& b = buckets_[static_cast<size_t>(index_ % kBuckets)];
    b.lo = std::min(b.lo, lo);
    b.hi = std::max(b.hi, hi);
  }
  // Eases the range toward the window's extremes (at least −1 … 1); true: it moved visibly (a repaint is due).
  bool step(double now) {
    advance(now);
    float tlo = -1.0f, thi = 1.0f;
    for (const Bucket& b : buckets_) tlo = std::min(tlo, b.lo), thi = std::max(thi, b.hi);
    const double dt = last_ > 0.0 ? std::clamp(now - last_, 0.0, 0.5) : 0.0;
    last_ = now;
    const float lo0 = lo_, hi0 = hi_;
    auto ease = [&](float& v, float target, bool out) {
      const double a = 1.0 - std::exp(-dt / (out ? kOutTau : kInTau));
      v += static_cast<float>((target - v) * a);
      if (std::fabs(v - target) < 1e-3f * std::max(1.0f, std::fabs(target))) v = target;
    };
    ease(lo_, tlo, tlo < lo_);
    ease(hi_, thi, thi > hi_);
    return std::fabs(lo_ - lo0) + std::fabs(hi_ - hi0) > 1e-4f * (hi_ - lo_);
  }
  bool settled() const noexcept {
    float tlo = -1.0f, thi = 1.0f;
    for (const Bucket& b : buckets_) tlo = std::min(tlo, b.lo), thi = std::max(thi, b.hi);
    return lo_ == tlo && hi_ == thi;
  }
  float lo() const noexcept { return lo_; }
  float hi() const noexcept { return hi_; }

private:
  struct Bucket {
    float lo = 0.0f, hi = 0.0f;
  };
  void advance(double now) {
    const auto k = static_cast<int64_t>(std::floor(now / kBucketSeconds));
    if (index_ < 0 || k - index_ >= kBuckets) {
      buckets_.fill(Bucket{});
    } else {
      for (int64_t i = index_ + 1; i <= k; ++i) buckets_[static_cast<size_t>(i % kBuckets)] = Bucket{};
    }
    if (k > index_) index_ = k;
  }
  std::array<Bucket, kBuckets> buckets_{};
  int64_t index_ = -1;
  double last_ = 0.0;
  float lo_ = -1.0f, hi_ = 1.0f;
};

// The newest frames of one trace tap and the frame every trace scope of it shows.
class TraceWindow {
public:
  static constexpr uint32_t kMaxFrames = 1u << 15;  // the most the window reads (≥ the tracker's need at 48 kHz)

  // The window of `f` (one per feed: made at the first ask, gone with its last scope).
  static std::shared_ptr<TraceWindow> of(devices::SpectrumFeed& f) {
    static std::vector<std::weak_ptr<TraceWindow>> all;
    std::erase_if(all, [](const std::weak_ptr<TraceWindow>& w) { return w.expired(); });
    for (const std::weak_ptr<TraceWindow>& w : all)
      if (std::shared_ptr<TraceWindow> s = w.lock(); s->feed_ == &f && s->serial_ == f.serial()) return s;
    auto s = std::make_shared<TraceWindow>(f);
    all.push_back(s);
    return s;
  }
  explicit TraceWindow(devices::SpectrumFeed& f)
      : feed_(&f), serial_(f.serial()), ch_(std::max<uint32_t>(f.scopeChannels(), 2u) - 1u), fresh_(ch_.size()) {}
  ~TraceWindow() {
    if (users_ > 0) feed_->release(devices::kWantScope);
  }
  TraceWindow(const TraceWindow&) = delete;
  TraceWindow& operator=(const TraceWindow&) = delete;

  bool is(const devices::SpectrumFeed* f) const noexcept { return f == feed_ && f != nullptr && f->serial() == serial_; }
  // `slot`: the one the scope draws (−1: all of them). The window reads it from now on (until its last scope lets go).
  void acquire(int slot) {
    if (users_++ == 0) feed_->acquire(devices::kWantScope);
    const uint32_t want = slot < 0 ? ~0u : slot < 32 ? 1u << slot : 0u;
    if ((wanted_ | want) != wanted_) {
      wanted_ |= want;
      end_ = 0;  // (the next update reads the new slot's frames too)
      have_ = 0;
    }
  }
  void release() {
    if (users_ > 0 && --users_ == 0) {
      feed_->release(devices::kWantScope);
      end_ = 0;
      have_ = 0;
      wanted_ = 1u;
    }
  }
  // The tap's signals (its channels after the clock).
  size_t slots() const noexcept { return ch_.size(); }
  bool acquired() const noexcept { return users_ > 0; }
  // MX.5 (bug 2026-12-06_10-03-18): live while the feed's worker still has something to show, or this window has not read
  // its last frames (scopeEnd's `settled`): the host keeps polling the scopes as long as the tap streams. Before, nothing
  // kept the canvas's face poll armed for them — they moved only while another live face was on screen, so zooming that
  // one out of view froze them blank.
  bool live() const noexcept { return users_ > 0 && (feed_->live() || !settled_); }
  void unsettle() noexcept { settled_ = false; }  // the feed woke (sound again)
  devices::SpectrumFeed& feed() const noexcept { return *feed_; }
  // Reads the newest frames when the feed moved and places the frame; true: a new frame (version() moved).
  // SW.P8: only the frames new since the last update are read (each slot a mirrored ring: the newest n frames are one
  // contiguous span, as src/views/src/meta/scope_mirror.h); nothing on silence the worker has settled on (drawn flat
  // already), and no tracker while every slot has held one value for the whole window (a constant: a knob's value, a
  // held gate) with the tracker at rest — its frame would be the last one again.
  bool update() {
    if (users_ == 0) return false;
    bool settled = true;
    const uint64_t end = feed_->scopeEnd(settled);
    const bool wasSettled = settledRead_;
    settledRead_ = settled;
    settled_ = settled && end == end_;  // (new frames: not settled yet, whatever the worker last said)
    if (end == end_ && version_ != 0) return false;
    if (settled && wasSettled && version_ != 0 && have_ > 0) return false;  // (silence, already drawn flat)
    const double sr = feed_->config().sampleRate;
    const auto need = static_cast<uint32_t>(std::min<uint64_t>(kMaxFrames, tracker_.need(sr)));
    if (need > cap_) {
      cap_ = std::bit_ceil(std::max<uint32_t>(need, 4096));
      have_ = 0;
    }
    const auto want = static_cast<uint32_t>(std::min<uint64_t>(end, need));
    const bool full = have_ == 0 || end < end_ || end - end_ >= cap_ || have_ + (end - end_) < want;
    const uint64_t from = full ? end - want : end_;
    const auto k = static_cast<uint32_t>(end - from);
    if (full) {
      have_ = 0;
      constant_ = 0;
    }
    float* out[devices::SpectrumFeed::kMaxScopeChannels] = {};
    for (size_t c = 0; c < ch_.size(); ++c) {
      const bool read = c >= 32 || ((wanted_ >> c) & 1u) != 0;
      if (!read) {
        ch_[c].clear();
        continue;
      }
      if (ch_[c].size() != 2 * size_t{cap_}) ch_[c].assign(2 * size_t{cap_}, 0.0f);
      fresh_[c].resize(k);
      out[c + 1] = fresh_[c].data();
    }
    if (k > 0) (void)feed_->scopeRead(from, k, out);
    // (frames not held read NaN in a 4-channel tap's channel 1: no signal there.) The constant run: how many of the
    // newest frames all slots held their newest value for.
    bool same = have_ > 0;
    for (size_t c = 0; c < ch_.size(); ++c) {
      if (ch_[c].empty()) continue;
      float* f = fresh_[c].data();
      for (uint32_t i = 0; i < k; ++i)
        if (!std::isfinite(f[i])) f[i] = 0.0f;
      const float last = have_ > 0 ? ch_[c][static_cast<size_t>((end_ - 1) & (cap_ - 1))] : 0.0f;
      for (uint32_t i = 0; i < k && same; ++i) same = f[i] == last;
      put(ch_[c], f, from, k);
    }
    constant_ = same ? constant_ + k : 0;
    end_ = end;
    have_ = std::min<size_t>(cap_, have_ + k);
    n_ = std::min<size_t>(want, have_);
    // Still (every slot constant over the whole window, the tracker at rest): the frame would be the last one again —
    // no tracker; the tail still moved (a scroll scope scrolls on).
    const bool still = same && constant_ >= n_ && version_ != 0 && tracker_.smoothedPeriod() <= 0.0;
    if (!still) {
      frame_ = n_ >= 2 ? tracker_.frame(window(0), sr, 0.0f, false) : dsp::ScopeFrame{};
      if (frame_.start + frame_.span > n_) frame_ = dsp::ScopeFrame{};
      ++framesAnalysed_;
    }
    ++version_;
    return true;
  }
  uint64_t version() const noexcept { return version_; }
  // MX.12: slot k's newest sample (NaN: none read).
  float newest(size_t k) const noexcept {
    return n_ > 0 && k < ch_.size() && !ch_[k].empty() ? window(k).back() : std::numeric_limits<float>::quiet_NaN();
  }
  // MX.20: slot k's mean and RMS over its newest `frames` (fewer when fewer are read). False: none read.
  bool level(size_t k, uint32_t frames, double& mean, double& rms) const noexcept {
    if (k >= ch_.size() || ch_[k].empty() || n_ == 0) return false;
    const std::span<const float> w = window(k);
    const size_t n = std::min<size_t>(frames, w.size());
    const float* x = w.data() + (w.size() - n);
    double s = 0.0, s2 = 0.0;
    for (size_t i = 0; i < n; ++i) s += x[i], s2 += static_cast<double>(x[i]) * x[i];
    mean = s / static_cast<double>(n);
    rms = std::sqrt(s2 / static_cast<double>(n));
    return true;
  }
  // TD.2: the frame after the newest read (free-running, as SpectrumFeed::scopeEnd) and slot k's newest frames read
  // (its last sample is frame end() − 1; empty: not read).
  uint64_t end() const noexcept { return end_; }
  std::span<const float> tail(size_t k) const noexcept { return k < ch_.size() ? window(k) : std::span<const float>{}; }
  uint64_t framesAnalysed() const noexcept { return framesAnalysed_; }  // SW.P8 (tests)
  double sampleRate() const noexcept { return feed_->config().sampleRate; }
  // Slot k's samples of the frame shown (empty: none).
  std::span<const float> shown(size_t k) const noexcept {
    const std::span<const float> w = k < ch_.size() ? window(k) : std::span<const float>{};
    if (frame_.span < 2 || w.size() < static_cast<size_t>(frame_.start) + frame_.span) return {};
    return w.subspan(frame_.start, frame_.span);
  }

private:
  devices::SpectrumFeed* feed_;
  uint64_t serial_;
  int users_ = 0;
  uint64_t end_ = 0, version_ = 0;
  bool settled_ = false;
  // Slot k's newest n_ frames (empty: not read).
  std::span<const float> window(size_t k) const noexcept {
    if (ch_[k].empty() || n_ == 0) return {};
    return {ch_[k].data() + static_cast<size_t>((end_ - n_) & (cap_ - 1)), n_};
  }
  // Frames [from, from + n) (n ≤ cap_) into both halves of slot ring m.
  void put(std::vector<float>& m, const float* src, uint64_t from, size_t n) noexcept {
    const auto p = static_cast<size_t>(from & (cap_ - 1));
    const size_t first = std::min<size_t>(n, cap_ - p);
    std::copy_n(src, first, m.data() + p);
    std::copy_n(src, first, m.data() + p + cap_);
    std::copy_n(src + first, n - first, m.data());
    std::copy_n(src + first, n - first, m.data() + cap_);
  }

  uint32_t wanted_ = 1u;  // bit k: slot k is read (slot 0 always: the trigger runs on it)
  // SW.P8: per slot (the tap's channel 1 + k) a mirrored ring of 2 · cap_ (frame i at i mod cap_ and cap_ above it);
  // have_ frames held, the window the newest n_ of them; fresh_: one update's new frames per slot.
  std::vector<std::vector<float>> ch_, fresh_;
  uint32_t cap_ = 0;
  size_t have_ = 0, n_ = 0;
  uint64_t constant_ = 0, framesAnalysed_ = 0;
  bool settledRead_ = false;
  dsp::ScopeTracker tracker_;
  dsp::ScopeFrame frame_;
};

// TD.2: the scroll mode's history — per slot, kScrollColumns columns of min / max over `seconds`, folded from the frames
// each update adds (TraceWindow::tail): one pass over the new frames, nothing re-read.
class ScrollHistory {
public:
  static constexpr int kColumns = 512;
  // Folds the window's frames new since the last call. `slots`: bit k = slot k is kept.
  void feed(const TraceWindow& w, double seconds, uint32_t slots) {
    const double fpc = std::max(1.0, seconds * w.sampleRate() / kColumns);
    const size_t n = w.slots();
    if (fpc != fpc_ || n != lo_.size() || slots != slots_) reset(fpc, n, slots);
    const uint64_t end = w.end();
    if (end < end_) end_ = end;  // (a new stream)
    uint64_t count = end - end_;
    end_ = end;
    size_t avail = SIZE_MAX;
    for (size_t k = 0; k < n; ++k)
      if (keeps(k)) avail = std::min(avail, w.tail(k).size());
    if (avail == SIZE_MAX) avail = 0;
    const auto take = static_cast<size_t>(std::min<uint64_t>(count, avail));
    advance(static_cast<double>(count - take));  // frames the window no longer holds: empty columns
    for (size_t i = avail - take; i < avail; ++i) {
      for (size_t k = 0; k < n; ++k)
        if (keeps(k)) {
          const float v = w.tail(k)[i];
          float& lo = lo_[k][static_cast<size_t>(head_)];
          float& hi = hi_[k][static_cast<size_t>(head_)];
          lo = std::min(lo, v);
          hi = std::max(hi, v);
        }
      advance(1.0);
    }
  }
  // Slot k's column `age` (0: the newest, still filling); false: empty (no frame in it yet).
  bool column(size_t k, int age, float& lo, float& hi) const noexcept {
    if (k >= lo_.size() || lo_[k].empty() || age < 0 || age >= kColumns) return false;
    const auto c = static_cast<size_t>((head_ - age + kColumns) % kColumns);
    lo = lo_[k][c];
    hi = hi_[k][c];
    return lo <= hi;
  }
  // Where the newest column is filled to (0 … 1 of a column): the plot scrolls smoothly by it.
  float fill() const noexcept { return static_cast<float>(acc_ / fpc_); }

private:
  bool keeps(size_t k) const noexcept { return k >= 32 || ((slots_ >> k) & 1u) != 0; }
  void reset(double fpc, size_t n, uint32_t slots) {
    fpc_ = fpc;
    slots_ = slots;
    acc_ = 0.0;
    head_ = 0;
    lo_.assign(n, {});
    hi_.assign(n, {});
    for (size_t k = 0; k < n; ++k)
      if (keeps(k)) {
        lo_[k].assign(kColumns, kEmptyLo);
        hi_[k].assign(kColumns, kEmptyHi);
      }
  }
  // `frames` more frames: whole columns passed are closed and the next ones emptied.
  void advance(double frames) {
    acc_ += frames;
    int steps = 0;
    while (acc_ >= fpc_ && steps <= kColumns) {
      acc_ -= fpc_;
      head_ = (head_ + 1) % kColumns;
      for (size_t k = 0; k < lo_.size(); ++k)
        if (!lo_[k].empty()) lo_[k][static_cast<size_t>(head_)] = kEmptyLo, hi_[k][static_cast<size_t>(head_)] = kEmptyHi;
      ++steps;
    }
    if (acc_ >= fpc_) acc_ = std::fmod(acc_, fpc_);  // (more than the whole width passed: all empty already)
  }
  static constexpr float kEmptyLo = std::numeric_limits<float>::infinity(), kEmptyHi = -std::numeric_limits<float>::infinity();
  double fpc_ = 0.0, acc_ = 0.0;
  uint64_t end_ = 0;
  uint32_t slots_ = 0;
  int head_ = 0;
  std::vector<std::vector<float>> lo_, hi_;
};

class TraceScope final : public Element {
public:
  using Element::Element;
  ~TraceScope() override { letGo(); }

  // ---- static layers: the well, the rules (centre and ± half; a gate's 0 and 1) ----
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? th.device.display : th.device.displayGrid;
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rgba white = ui::rgba(255, 255, 255);
    if (layer == 0) {
      p.roundedRect({0.0f, 0.0f, desc_.w, desc_.h}, 4.0f, white);
      return;
    }
    const Rect r = plot();
    if (gate()) {
      for (const float v : {0.0f, 1.0f}) p.line({r.x0, yOf(v)}, {r.x1, yOf(v)}, 0.6f, white);
      return;
    }
    // The quarter rules (±0.5 at the default range; BR.A: divisions of the plot as the range widens).
    for (const float f : {0.25f, 0.75f}) {
      const float y = r.y0 + f * (r.y1 - r.y0);
      p.line({r.x0, y}, {r.x1, y}, 0.5f, white);
    }
  }

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    paintTraces(p, env);
    paintLevel(p, env);
  }
  void paintTraces(ui::FacePainter& p, const ElementEnv& env) {
    const ui::Theme& th = *env.theme;
    const Rect r = plot();
    if (env.target == nullptr || env.ghost) {
      if (!gate()) p.line({r.x0, yOf(0.0f)}, {r.x1, yOf(0.0f)}, 0.7f, th.device.displayGridMajor);
      return;
    }
    painted_ = clock();
    probe_.seen(painted_);
    if (!sync(*env.target)) return;
    if (!held_) {
      window_->acquire(traceIndex());
      // MX.5: sound after a settled stretch wakes the scope (the feed's watch posts it): live again, a frame asked for.
      window_->feed().addWaker(this, [this] {
        if (window_) window_->unsettle();
        if (host_ != nullptr) host_->wakePoll();
      });
      held_ = true;
      (void)window_->update();  // a scope that just appeared draws its first frame complete
    }
    if (scroll() && window_->version() != scrolled_) {  // TD.2: fold the frames new since the last paint
      scrolled_ = window_->version();
      history_.feed(*window_, seconds(), drawnSlots());
    }
    if (!gate()) {  // BR.A: the range follows what the shown traces spanned
      if (window_->version() != ranged_) {
        ranged_ = window_->version();
        float lo = 0.0f, hi = 0.0f;
        const int which = traceIndex();
        for (int k = 0; k < static_cast<int>(window_->slots()); ++k)
          if (which < 0 || which == k) {
            if (scroll()) {
              float clo = 0.0f, chi = 0.0f;
              for (int a = 0; a < ScrollHistory::kColumns; ++a)
                if (history_.column(static_cast<size_t>(k), a, clo, chi)) lo = std::min(lo, clo), hi = std::max(hi, chi);
            } else {
              for (const float v : window_->shown(static_cast<size_t>(k))) lo = std::min(lo, v), hi = std::max(hi, v);
            }
          }
        range_.add(lo, hi, painted_);
      }
      (void)range_.step(painted_);
      p.line({r.x0, yOf(0.0f)}, {r.x1, yOf(0.0f)}, 0.7f, th.device.displayGridMajor);
    }
    const ui::FaceTransform& ft = p.transform();
    const Rect d{ft.origin.x + r.x0 * ft.scale, ft.origin.y + r.y0 * ft.scale, ft.origin.x + r.x1 * ft.scale,
                 ft.origin.y + r.y1 * ft.scale};
    ui::DrawList& dl = p.drawList();
    dl.pushClip({d.x0, d.y0 - 2.0f * ft.scale, d.x1, d.y1 + 2.0f * ft.scale});
    const int which = traceIndex(), ticks = tickSlot();
    for (int k = 0; k < static_cast<int>(window_->slots()); ++k) {
      if ((which >= 0 && which != k) || k == ticks) continue;
      const Rgba col = colourOf(th, k);
      if (scroll()) paintScroll(dl, d, ft.scale, static_cast<size_t>(k), col);
      else paintTrace(dl, d, ft.scale, window_->shown(static_cast<size_t>(k)), col);
    }
    if (ticks >= 0 && ticks < static_cast<int>(window_->slots()) && (which < 0 || which == ticks))  // (over the traces)
      paintTicks(dl, d, ft.scale, ticks, colourOf(th, ticks));
    dl.popClip();
    seen_ = window_->version();
  }

  // ---- TD.2: the level line (a Control binding after the signals) ----
  bool interactive() const noexcept override { return levelBinding() != nullptr; }
  bool hit(Vec2 l) const noexcept override {
    return levelBinding() != nullptr && levelY_ == levelY_ && l.x >= 0.0f && l.x <= desc_.w && std::fabs(l.y - levelY_) <= kLevelHit;
  }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::ResizeNS; }
  bool dragging() const noexcept override { return drag_; }
  void cancelDrag(PanelTarget& t) override {
    if (!drag_) return;
    drag_ = false;
    t.cancel();
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    const doc::Binding* b = levelBinding();
    if (b == nullptr) return false;
    if (e.kind == K::Down && e.button == ui::PointerButton::Left) {
      const BoundInfo& i = t.info(*b);
      if (!i.valid || !i.editable) return false;
      if (e.clicks >= 2) {  // a double-click: the default (one step)
        t.reset(*b);
        return true;
      }
      drag_ = true;
      grabDev_ = e.device.y;
      grabValue_ = valueOf(t, *b);
      t.begin(*b, "Threshold");
      return true;
    }
    if (e.kind == K::Move && drag_) {
      // The value under the pointer, relative to the grab (the line does not jump to the press); Shift: a tenth.
      const Rect r = plot();
      const float span = gate() ? 1.0f : range_.hi() - range_.lo();
      const float perUnit = (r.y1 - r.y0) * e.pxPerUnit / std::max(span, 1e-6f);  // device px per value unit
      const float fine = (e.mods & ui::mod::kShift) != 0 ? 0.1f : 1.0f;
      const double v = grabValue_ - static_cast<double>((e.device.y - grabDev_) / perUnit * fine);
      const BoundInfo& i = t.info(*b);
      t.setPosition(*b, std::clamp(dsp::curvePosition(i.curve, dsp::curveOutput(i.curve, v), t.position(*b)), 0.0, 1.0));
      return true;
    }
    if (e.kind == K::Up && drag_) {
      drag_ = false;
      t.end();
      return true;
    }
    return e.kind == K::Move;  // (hover over the line: the cursor)
  }
  std::pair<float, float> range() const noexcept { return {range_.lo(), range_.hi()}; }  // (tests)
  uint64_t analysed() const noexcept { return window_ ? window_->framesAnalysed() : 0; }  // (tests, SW.P8)
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  void bind(PanelTarget& /*t*/, FaceHost* host) override { host_ = host; }  // MX.5: woken through it

  // ---- the feed ----
  bool pollVoices(PanelTarget& t) override {
    if (!held_) return false;
    if (!sync(t)) return true;  // (its feed went: one repaint)
    const PaintProbe::Seen seen = probe_.poll(clock());
    if (seen == PaintProbe::Seen::Hidden) {
      letGo();
      return false;
    }
    const bool fresh = window_->update();
    return fresh || seen == PaintProbe::Seen::Ask || window_->version() != seen_ || !range_.settled();  // (BR.A: the range still easing)
  }
  void setShown(bool shown) override {  // AQ.9: off the screen: the tap goes at once (the next paint takes it again)
    if (!shown) letGo();
  }
  void stillShown() override { probe_.seen(clock()); }
  bool animating() const noexcept override { return held_ && window_ && (window_->live() || !range_.settled()); }
  // (The host polls while a reader exists: one as soon as the target has the tap, so the first paint is followed.)
  VoiceTapReader* voiceReader(PanelTarget& t) const override {
    reader_.window = held_ ? window_.get() : nullptr;
    return held_ || t.traceFeed(desc_) != nullptr ? &reader_ : nullptr;
  }
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return kAnyChange; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    static constexpr const char* kNames[] = {"A", "B", "Out"};
    const int which = traceIndex();
    if (const std::string_view name = txt("name", ""); !name.empty()) title = "Scope: " + std::string(name);
    else title = which < 0 ? "Scope: Traces" : which < 3 ? std::string("Scope: ") + kNames[which] : "Scope: Trace " + std::to_string(which + 1);
    body = scroll() ? "The signals scrolling: the newest at the right." : "The signals on one time base, aligned to the first.";
    if (const doc::Binding* b = levelBinding(); b != nullptr && t.info(*b).valid)
      body += " The line is " + t.info(*b).label + ": drag it up or down (Shift: fine; double-click: default).";
    (void)t;
  }

private:
  static constexpr Rgba kColours[3] = {ui::signal_theme::kWaveform, ui::signal_theme::kWaveformR, ui::signal_theme::kAccent};
  struct Reader final : VoiceTapReader {
    TraceWindow* window = nullptr;
    uint32_t read(std::span<FaceVoice>) override { return 0; }
    uint64_t serial() const noexcept override { return 0; }
    bool live() const noexcept override { return window != nullptr && window->live(); }
  };

  static double clock() { return MetaFace::clockNow(); }
  bool gate() const noexcept { return txt("scale", "auto") == "gate"; }
  bool scroll() const noexcept { return txt("mode", "trigger") == "scroll"; }  // TD.2
  double seconds() const noexcept { return std::clamp(num("seconds", 2.0), 0.25, 10.0); }
  int tickSlot() const noexcept { return static_cast<int>(std::clamp(num("ticks", -1.0), -1.0, 31.0)); }
  // The slots the scope draws (bit k).
  uint32_t drawnSlots() const noexcept {
    const int which = traceIndex();
    return which < 0 ? ~0u : 1u << which;
  }
  // TD.2: the level line's binding — the first binding after the signals, when it is a Control.
  const doc::Binding* levelBinding() const noexcept {
    const doc::Binding* b = binding(1 + doc::elementTraces(desc_).size());
    return b != nullptr && b->kind == doc::BindingKind::Control && b->device.valid() ? b : nullptr;
  }
  static double valueOf(const PanelTarget& t, const doc::Binding& b) {
    const BoundInfo& i = t.info(b);
    return i.valid ? dsp::evalCurveUnits(i.curve, std::clamp(t.position(b), 0.0, 1.0)) : 0.0;
  }
  void paintLevel(ui::FacePainter& p, const ElementEnv& env) {
    const doc::Binding* b = levelBinding();
    levelY_ = std::numeric_limits<float>::quiet_NaN();
    if (b == nullptr || env.target == nullptr || !env.target->info(*b).valid) return;
    const Rect r = plot();
    const float y = yOf(static_cast<float>(valueOf(*env.target, *b)));
    levelY_ = y;
    const ui::Theme& th = *env.theme;
    const Rgba c = ui::mulAlpha(th.face.handle, drag_ || env.hovered ? 1.0f : 0.8f);
    // A dashed line across the plot and a grip at the right end.
    constexpr float kDash = 4.0f, kGap = 2.5f;
    for (float x = r.x0; x < r.x1; x += kDash + kGap) p.line({x, y}, {std::min(x + kDash, r.x1), y}, drag_ ? 1.4f : 1.0f, c);
    p.disc({r.x1 - 3.0f, y}, 2.6f, c);
  }
  void paintScroll(ui::DrawList& dl, const Rect& d, float scale, size_t k, Rgba col) {
    const Rect r = plot();
    auto y = [&](float v) { return d.y0 + (yOf(v) - r.y0) * scale; };
    const float w = d.x1 - d.x0, colW = w / static_cast<float>(ScrollHistory::kColumns);
    const float shift = history_.fill() * colW;  // the newest column's share of its width: a smooth scroll
    up_.clear();
    dn_.clear();
    auto flush = [&] {
      if (up_.size() >= 2) ui::scopeEnvelope(dl, up_.data(), dn_.data(), static_cast<uint32_t>(up_.size()), col, 1.1f * scale, 0.0f);
      up_.clear();
      dn_.clear();
    };
    for (int a = ScrollHistory::kColumns - 1; a >= 0; --a) {
      float lo = 0.0f, hi = 0.0f;
      if (!history_.column(k, a, lo, hi)) {
        flush();
        continue;
      }
      float yHi = y(hi), yLo = y(lo);
      if (yLo - yHi < 0.5f) {
        const float m = 0.5f * (yHi + yLo);
        yHi = m - 0.25f;
        yLo = m + 0.25f;
      }
      const float px = d.x1 - (static_cast<float>(a) + 0.5f) * colW - shift + colW;
      up_.push_back({px, yHi});
      dn_.push_back({px, yLo});
    }
    flush();
  }
  // Slot k as marks at the top of the plot where it is > 0.5 (a column of the scroll history, a sample of the frame).
  void paintTicks(ui::DrawList& dl, const Rect& d, float scale, int k, Rgba col) {
    // A faint line through the plot (where in the traces it fell) and a bold mark at its top edge, above the traces.
    const float top = d.y0 - 2.0f * scale, len = 7.0f * scale;
    const Rgba faint = ui::mulAlpha(col, 0.3f);
    auto mark = [&](float x) {
      const Vec2 line[2] = {{x, d.y0}, {x, d.y1}};
      ui::scopeTrace(dl, line, faint, 1.0f * scale, 0.0f);
      const Vec2 pts[2] = {{x, top}, {x, top + len}};
      ui::scopeTrace(dl, pts, col, 2.4f * scale, 0.0f);
    };
    const float w = d.x1 - d.x0;
    if (scroll()) {
      const float colW = w / static_cast<float>(ScrollHistory::kColumns), shift = history_.fill() * colW;
      for (int a = 0; a < ScrollHistory::kColumns; ++a) {
        float lo = 0.0f, hi = 0.0f;
        if (history_.column(static_cast<size_t>(k), a, lo, hi) && hi > 0.5f) mark(d.x1 - (static_cast<float>(a) + 0.5f) * colW - shift + colW);
      }
      return;
    }
    const std::span<const float> x = window_->shown(static_cast<size_t>(k));
    if (x.size() < 2) return;
    const float step = w / static_cast<float>(x.size() - 1);
    for (size_t i = 0; i < x.size(); ++i)
      if (x[i] > 0.5f) mark(d.x0 + static_cast<float>(i) * step);
  }
  // The slot it draws; −1: all of them.
  int traceIndex() const noexcept {
    if (const double slot = num("slot", -1.0); slot >= 0.0) return static_cast<int>(std::min(slot, 31.0));  // MX.7a
    const std::string_view s = txt("trace", "first");
    for (int k = 0; k < 4; ++k)
      if (s == kTraces[k]) return k == 3 ? -1 : k;
    return 0;
  }
  // Slot k's colour: TD.2 its entry of `colours`, else the `colour` style's, else by slot.
  Rgba colourOf(const ui::Theme& th, int k) const noexcept {
    const std::string_view list = txt("colours", "");
    std::string_view entry;
    {
      size_t at = 0;
      for (int i = 0; at <= list.size() && !list.empty(); ++i) {
        const size_t bar = list.find('|', at);
        const std::string_view e = list.substr(at, bar == std::string_view::npos ? std::string_view::npos : bar - at);
        if (i == k) {
          entry = e;
          break;
        }
        if (bar == std::string_view::npos) break;
        at = bar + 1;
      }
    }
    if (!entry.empty() && entry != "auto") {
      for (int i = 0; i < 3; ++i)
        if (entry == kColourChoices[i + 1]) return kColours[i];
      if (entry == "grey") return ui::rgba(150, 156, 166, 200);
      return themeToken(th, entry, kColours[k % 3]);
    }
    const std::string_view c = txt("colour", "auto");
    for (int i = 0; i < 3; ++i)
      if (c == kColourChoices[i + 1]) return kColours[i];
    return kColours[k % 3];
  }
  Rect plot() const noexcept { return {kInset, kInset, desc_.w - kInset, desc_.h - kInset}; }
  // The y of value v (gate: 0 … 1 bottom to top; auto: the range lo … hi bottom to top, −1 … 1 by default), units.
  float yOf(float v) const noexcept {
    const Rect r = plot();
    if (gate()) return r.y1 - std::clamp(v, -0.1f, 1.1f) * (r.y1 - r.y0);
    const float lo = range_.lo(), hi = range_.hi();
    const float u = (v - lo) / std::max(hi - lo, 1e-6f);  // 0 … 1
    return r.y1 - std::clamp(u, -0.025f, 1.025f) * (r.y1 - r.y0);
  }
  // Follows the target's feed for this element (a new one: a new window). True: there is one.
  bool sync(PanelTarget& t) {
    devices::SpectrumFeed* f = t.traceFeed(desc_);
    if (window_ && window_->is(f)) return true;
    letGo();
    window_.reset();
    if (f == nullptr) return false;
    window_ = TraceWindow::of(*f);
    return true;
  }
  void letGo() {
    if (held_ && window_) {
      window_->feed().removeWaker(this);
      window_->release();
    }
    held_ = false;
  }
  void paintTrace(ui::DrawList& dl, const Rect& d, float scale, std::span<const float> x, Rgba col) {
    if (x.size() < 2) return;
    const float w = d.x1 - d.x0;
    const Rect r = plot();
    auto y = [&](float v) { return d.y0 + (yOf(v) - r.y0) * scale; };
    // WF.2: no glow passes (glow was 0.35: the two passes came out at alpha 4 / 255 and 1 / 255 — four of an envelope's
    // seven ribbons, drawn every frame for nothing visible).
    const float lw = 1.1f * scale, glow = 0.0f;
    const double spp = static_cast<double>(x.size()) / std::max(1.0f, w);
    if (spp > kEnvelopeSpp) {
      const int cols = std::max(2, static_cast<int>(w));
      up_.clear();
      dn_.clear();
      for (int c = 0; c < cols; ++c) {
        const size_t a = static_cast<size_t>(static_cast<double>(c) * spp);
        const size_t b = std::min(x.size(), static_cast<size_t>(static_cast<double>(c + 1) * spp));
        if (a >= b) continue;
        float lo = x[a], hi = x[a];
        for (size_t i = a + 1; i < b; ++i) {
          lo = std::min(lo, x[i]);
          hi = std::max(hi, x[i]);
        }
        float yHi = y(hi), yLo = y(lo);
        if (yLo - yHi < 0.5f) {
          const float m = 0.5f * (yHi + yLo);
          yHi = m - 0.25f;
          yLo = m + 0.25f;
        }
        const float px = d.x0 + static_cast<float>(c) + 0.5f;
        up_.push_back({px, yHi});
        dn_.push_back({px, yLo});
      }
      if (up_.size() >= 2) ui::scopeEnvelope(dl, up_.data(), dn_.data(), static_cast<uint32_t>(up_.size()), col, lw, glow);
      return;
    }
    pts_.clear();
    const float step = w / static_cast<float>(x.size() - 1);
    for (size_t i = 0; i < x.size(); ++i) pts_.push_back({d.x0 + static_cast<float>(i) * step, y(x[i])});
    ui::scopeTrace(dl, pts_, col, lw, glow);
  }

  std::shared_ptr<TraceWindow> window_;
  FaceHost* host_ = nullptr;
  bool held_ = false;
  double painted_ = 0.0;
  PaintProbe probe_;
  uint64_t seen_ = 0, ranged_ = 0;
  RangeTracker range_;  // BR.A: the auto range
  ScrollHistory history_;  // TD.2: the scroll mode's columns
  uint64_t scrolled_ = 0;
  // TD.2: the level line — where it was drawn (element-local y; NaN: none), a drag from the press.
  static constexpr float kLevelHit = 4.0f;
  float levelY_ = std::numeric_limits<float>::quiet_NaN();
  bool drag_ = false;
  float grabDev_ = 0.0f;
  double grabValue_ = 0.0;
  mutable Reader reader_;
  std::vector<Vec2> up_, dn_, pts_;
};

}  // namespace

// ---- MX.12: TraceTail (elements_internal.h) ----
struct TraceTail::Impl {
  std::shared_ptr<TraceWindow> window;
  bool held = false;
  FaceHost* host = nullptr;
  struct Reader final : VoiceTapReader {
    TraceWindow* window = nullptr;
    uint32_t read(std::span<FaceVoice>) override { return 0; }
    uint64_t serial() const noexcept override { return 0; }
    bool live() const noexcept override { return window != nullptr && window->live(); }
  } reader;
  bool sync(PanelTarget& t, const doc::PanelElement& twin) {
    devices::SpectrumFeed* f = t.traceFeed(twin);
    if (window && window->is(f)) return true;
    letGo();
    window.reset();
    if (f == nullptr) return false;
    window = TraceWindow::of(*f);
    return true;
  }
  void letGo() {
    if (held && window) {
      window->feed().removeWaker(this);
      window->release();
    }
    held = false;
  }
};

TraceTail::TraceTail() : impl_(std::make_unique<Impl>()) {}
TraceTail::~TraceTail() { impl_->letGo(); }
void TraceTail::attach(FaceHost* host) noexcept { impl_->host = host; }

bool TraceTail::hold(PanelTarget& t, const doc::PanelElement& twin) {
  if (!impl_->sync(t, twin)) return false;
  if (!impl_->held) {
    impl_->window->acquire(-1);  // (every slot: the face's strips and its Out scope read them all already)
    impl_->window->feed().addWaker(impl_.get(), [im = impl_.get()] {  // AQ.9: sound after silence: polled again
      if (im->window) im->window->unsettle();
      if (im->host != nullptr) im->host->wakePoll();
    });
    impl_->held = true;
    (void)impl_->window->update();
  }
  return true;
}

bool TraceTail::poll(PanelTarget& t, const doc::PanelElement& twin) {
  if (!impl_->held) return false;
  if (!impl_->sync(t, twin)) return true;  // (its feed went)
  const uint64_t before = seen_;
  (void)impl_->window->update();  // (shared: whichever reader polls first reads the ring)
  seen_ = impl_->window->version();
  return seen_ != before;
}

void TraceTail::letGo() { impl_->letGo(); }
bool TraceTail::held() const noexcept { return impl_->held; }
bool TraceTail::live() const noexcept { return impl_->held && impl_->window && impl_->window->live(); }

float TraceTail::newest(size_t slot) const noexcept {
  return impl_->held && impl_->window ? impl_->window->newest(slot) : std::numeric_limits<float>::quiet_NaN();
}

bool TraceTail::level(size_t slot, uint32_t frames, double& mean, double& rms) const noexcept {
  return impl_->held && impl_->window && impl_->window->level(slot, frames, mean, rms);
}

VoiceTapReader* TraceTail::reader(PanelTarget& t, const doc::PanelElement& twin) const {
  impl_->reader.window = impl_->held ? impl_->window.get() : nullptr;
  return impl_->held || t.traceFeed(twin) != nullptr ? &impl_->reader : nullptr;
}

std::span<const StyleSpec> traceScopeStyle() noexcept {
  static constexpr StyleSpec kStyle[] = {
      {"trace", StyleSpec::Type::Choice, 0, "first", kTraces},
      {"slot", StyleSpec::Type::Number, -1.0, {}, {}, -1.0, 31.0},  // MX.7a: ≥ 0: this slot (over `trace`)
      {"scale", StyleSpec::Type::Choice, 0, "auto", kScales},
      {"colour", StyleSpec::Type::Choice, 0, "auto", kColourChoices},  // MX.7
      {"name", StyleSpec::Type::Text, 0, ""},                          // MX.7
      {"mode", StyleSpec::Type::Choice, 0, "trigger", kModes},          // TD.2
      {"seconds", StyleSpec::Type::Number, 2.0, {}, {}, 0.25, 10.0},    // TD.2: the scroll span
      {"colours", StyleSpec::Type::Text, 0, ""},                        // TD.2: per slot ("a|b|c")
      {"ticks", StyleSpec::Type::Number, -1.0, {}, {}, -1.0, 31.0},     // TD.2: the slot drawn as marks
  };
  return kStyle;
}

std::unique_ptr<Element> makeTraceScope(const doc::PanelElement& desc) { return std::make_unique<TraceScope>(desc); }

namespace test {
std::optional<std::pair<float, float>> traceRange(const Element& e) {
  const auto* t = dynamic_cast<const TraceScope*>(&e);
  if (t == nullptr) return std::nullopt;
  return t->range();
}
std::optional<uint64_t> traceFramesAnalysed(const Element& e) {
  const auto* t = dynamic_cast<const TraceScope*>(&e);
  if (t == nullptr) return std::nullopt;
  return t->analysed();
}
}  // namespace test

}  // namespace pq::views::panel
