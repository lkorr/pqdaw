// The audio Clip View (T5.6; T6.8 warping): see pq/views/audio_clip/audio_clip_view.h.

#include "pq/core/file_io.h"
#include "pq/views/audio_clip/audio_clip_view.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <limits>
#include <span>

#include "../common/grid_menu.h"
#include "../common/hit_lines.h"
#include "pq/views/audio_clip/clip_quantize.h"
#include "../common/paint.h"
#include "../common/playhead_pace.h"
#include "../common/rendering_mark.h"
#include "../common/waveform_data.h"
#include "pq/core/automation_curve.h"
#include "pq/document/audio_clip.h"
#include "pq/document/commands.h"
#include "pq/document/pitch_resolve.h"
#include "pq/media/probe.h"
#include "pq/ui/lines.h"
#include "pq/ui/theme.h"
#include "pq/ui/overlay.h"
#include "pq/ui/waveform.h"
#include "pq/views/audio_clip/clip_controls.h"
#include "pq/views/audio_clip/clip_edits.h"
#include "pq/views/sample_analysis.h"
#include "pq/views/waveforms.h"
#include "pq/document/edit_clips.h"
#include "../common/drag.h"
#include "group_lane.h"
#include "warped_wave.h"

namespace pq::views {

using namespace pq::ui;

namespace {

constexpr float kBoxWidth = 384.0f;   // logical px: the three cards (AC.look), stacked in one column
constexpr float kBoxPadX = 8.0f;      // the box's side padding
constexpr float kBoxPadBottom = 8.0f;
constexpr float kHeaderH = 20.0f + 17.0f + 17.0f;  // the name strip, the file and the format lines above the cards
constexpr float kWarpCardW = 290.0f;  // AC.fix: card widths in a column of their own (the cards flowed side by side)
constexpr float kMinDisplayW = 240.0f;  // the waveform keeps at least this when the cards flow into columns
constexpr float kRulerH = 16.0f;      // the loop strip (start marker, loop brace)
constexpr float kTimeH = 16.0f;       // AC.look: the time ruler under it
constexpr double kFitMargin = 0.03, kHighlightMargin = 0.2;  // ZW.1: of the fitted part, shown each side of it
constexpr float kGrab = 5.0f;          // logical px around the marker / brace ends

std::string_view trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
  return s;
}

bool parseNumber(std::string_view s, double& out) {
  s = trim(s);
  if (s.starts_with("+-")) return false;  // (one sign)
  if (!s.empty() && s.front() == '+') s.remove_prefix(1);
  const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
  return ec == std::errc{} && p == s.data() + s.size();
}

}  // namespace

std::optional<doc::AudioTranspose> parseTranspose(std::string_view text) {
  std::string_view s = trim(text);
  if (s.empty()) return std::nullopt;
  doc::AudioTranspose t;
  auto endsWith = [&](std::string_view suf) { return s.size() >= suf.size() && s.substr(s.size() - suf.size()) == suf; };
  double v = 0.0;
  if (endsWith("\xC2\xA2") || endsWith("c")) {  // cents
    const std::string_view num = endsWith("c") ? s.substr(0, s.size() - 1) : s.substr(0, s.size() - 2);
    if (!parseNumber(num, v)) return std::nullopt;
    t.unit = doc::TransposeUnit::Cents;
    t.cents = v;
    return t;
  }
  if (endsWith("st")) {  // semitones
    if (!parseNumber(s.substr(0, s.size() - 2), v)) return std::nullopt;
    t.unit = doc::TransposeUnit::Cents;
    t.cents = 100.0 * v;
    return t;
  }
  if (const size_t slash = s.find('/'); slash != std::string_view::npos) {
    int64_t n = 0, d = 0;
    const std::string_view a = trim(s.substr(0, slash)), b = trim(s.substr(slash + 1));
    const auto ra = std::from_chars(a.data(), a.data() + a.size(), n);
    const auto rb = std::from_chars(b.data(), b.data() + b.size(), d);
    if (ra.ec != std::errc{} || rb.ec != std::errc{} || ra.ptr != a.data() + a.size() || rb.ptr != b.data() + b.size() || n <= 0 ||
        d <= 0)
      return std::nullopt;
    t.unit = doc::TransposeUnit::Ratio;
    t.ratio = tuning::Rational(n, d);
    return t;
  }
  int64_t steps = 0;
  std::string_view num = s;
  if (num.starts_with("+-")) return std::nullopt;
  if (!num.empty() && num.front() == '+') num.remove_prefix(1);
  const auto [p, ec] = std::from_chars(num.data(), num.data() + num.size(), steps);
  if (ec != std::errc{} || p != num.data() + num.size()) return std::nullopt;
  t.unit = doc::TransposeUnit::Steps;
  t.steps = static_cast<int32_t>(std::clamp<int64_t>(steps, -doc::kMaxTransposeSteps, doc::kMaxTransposeSteps));
  return t;
}

std::string formatTranspose(const doc::AudioTranspose& t) {
  char buf[48];
  switch (t.unit) {
    case doc::TransposeUnit::Steps: std::snprintf(buf, sizeof buf, "%d", t.steps); break;
    case doc::TransposeUnit::Cents:  // M6 review L19: "0 st" / "+7 st" for whole semitones, else "386.3 ¢"
      if (t.cents == std::round(t.cents / 100.0) * 100.0) std::snprintf(buf, sizeof buf, "%g st", t.cents / 100.0);
      else std::snprintf(buf, sizeof buf, "%g \xC2\xA2", t.cents);
      break;
    case doc::TransposeUnit::Ratio:
      std::snprintf(buf, sizeof buf, "%lld/%lld", static_cast<long long>(t.ratio.num()), static_cast<long long>(t.ratio.den()));
      break;
  }
  return buf;
}

std::string transposeReadout(const doc::AudioTranspose& t, double cents) {
  char buf[64];
  switch (t.unit) {
    case doc::TransposeUnit::Steps:
      if (t.steps == 0) std::snprintf(buf, sizeof buf, "0 stp");
      else std::snprintf(buf, sizeof buf, "%+d stp", t.steps);
      break;
    case doc::TransposeUnit::Cents:
      if (t.cents == 0.0) std::snprintf(buf, sizeof buf, "0 st");
      else if (t.cents == std::round(t.cents / 100.0) * 100.0) std::snprintf(buf, sizeof buf, "%+g st", t.cents / 100.0);
      else std::snprintf(buf, sizeof buf, "%+.1f \xC2\xA2", t.cents);
      break;
    case doc::TransposeUnit::Ratio:
      std::snprintf(buf, sizeof buf, "%lld/%lld \xC2\xB7 %.1f \xC2\xA2", static_cast<long long>(t.ratio.num()),
                    static_cast<long long>(t.ratio.den()), cents);
      break;
  }
  return buf;
}

int32_t loopBarsFor(double seconds, double bpm, double beatsPerBar) {
  if (!(seconds > 0.0) || !(beatsPerBar > 0.0)) return 1;
  const auto tempoOf = [&](int32_t bars) { return bars * beatsPerBar * 60.0 / seconds; };
  if (bpm > 0.0) {  // any whole number of bars: the nearest to the detected tempo, kept in range
    const double exact = bpm * seconds / (60.0 * beatsPerBar);
    int32_t best = 1;
    double bestD = 1e300;
    for (const double cand : {std::floor(exact), std::ceil(exact)}) {
      const auto bars = static_cast<int32_t>(std::clamp(cand, 1.0, 1024.0));
      const double t = tempoOf(bars);
      const double d = std::abs(std::log2(t / bpm)) + (t < kMinBpm || t > kMaxBpm ? 1e6 : 0.0);
      if (d < bestD - 1e-9) {
        bestD = d;
        best = bars;
      }
    }
    if (bestD < 1e6) return best;
  }
  int32_t best = 1;
  double bestD = 1e300;
  for (int32_t bars = 1; bars <= 64; bars *= 2) {
    const double t = tempoOf(bars);
    if (t < kMinBpm || t > kMaxBpm) continue;
    const double d = std::abs(std::log2(t / 120.0));
    if (d < bestD - 1e-9) {
      bestD = d;
      best = bars;
    }
  }
  return best;
}

// ---- the sample display ------------------------------------------------------------------------------------------

namespace audio_clip {

namespace {
constexpr float kWarpStripH = 16.0f;     // logical px: the warp markers' strip (warped clips)
constexpr double kMaxPxPerSample = 64.0;  // WF.1: the deepest zoom
}  // namespace

// An Off clip shows its whole file on a frame axis; a warped one its content on a content-tick axis
// [axis0_, axis1_] (the file's ends through the warp law, widened to the clip's region and loop), frozen during a warp
// marker drag so the view does not rescale under the pointer.
// WF.1: the VIEW is the fractions z0_ … z1_ of that whole axis (0 … 1 until zoomed): the wheel zooms about the pointer
// (to kMaxPxPerSample), Shift + wheel (or a sideways wheel) scrolls, a drag on the time ruler scrolls sideways and
// zooms up / down, a double-click on it shows everything again. View state: no undo step, not saved; another clip
// starts whole.
class SampleDisplay : public Control {
public:
  explicit SampleDisplay(AudioClipView& v, std::string name = "sample") : Control(std::move(name)), v_(v) {
    setFocusable(true);  // a press focuses it, so Esc / Delete reach it (M5 review M8)
    setInfo("Sample", "The sample, the part this clip plays lit. Drag the start marker in the strip above it to choose "
                      "where the clip starts; drag the loop brace or its ends (on the grid; hold Shift: off it). Warped clips: "
                      "double-click to add a warp marker, or drag a hit from the strip above the waveform; drag a marker to stretch the audio around it, Ctrl-drag to slide "
                      "the audio under it, double-click or Delete removes it; right-click for Warp From Here and Warp "
                      "as Loop. Each edit is one undo step. The wheel zooms about the pointer, down to single samples "
                      "(Shift: scroll), a middle drag moves it; drag the time ruler to scroll and zoom. Click to place the "
                      "playhead, drag to select time; Ctrl+E cuts the clip there. Ctrl+Shift-drag slides the audio under "
                      "the clip, which stays where it is (Alt too: off the grid).");
  }
  void paint(PaintContext& ctx) override;
  bool onPointer(const PointerEvent& e) override;
  bool onKey(const KeyEvent& e) override;
  void onCaptureLost() override { cancel(); }
  // ZW.7: the ends of a tile's clip trim it, as in the arrangement: they are the group's (its lane). Not in the strip: a warp
  // marker there may stand on the clip's end.
  bool hitsAt(Vec2 p) const noexcept override {
    if (!tile_ || drag_ != Drag::None || p.y < static_cast<float>(wave().y)) return true;
    const float e = std::min(static_cast<float>(tree() ? tree()->uiScale().px(arrangement::kEdgeGrabBody) : static_cast<int32_t>(arrangement::kEdgeGrabBody)),
                             std::floor((tile_->x1 - tile_->x0) / 4.0f));
    return e < 1.0f || (p.x >= tile_->x0 + e && p.x < tile_->x1 - e);
  }
  // The clip it shows (the view's; a tile's: one of the group's).
  void setClip(const doc::ClipRef& ref, doc::AudioClipPtr clip) {
    if (!(ref.clip == ref_.clip && ref.track == ref_.track)) {
      (void)cancel();
      selected_ = -1;
      ghost_ = -1.0;
      playhead_.reset(), insert_.reset();
    }
    ref_ = ref;
    clip_ = std::move(clip);
    renderKey_.reset();
    if (!clip_) playhead_.reset(), insert_.reset();  // (the clip is gone, its lines with it: there is no place left to erase them at)
  }
  // ZW.5: a tile of the group (GroupDisplay): it shows one unbroken stretch of the clip where the song plays it, song0 … song1
  // over its width, from pos0 to pos1 on the clip's own axis (pos0 > pos1: a reversed clip). No strips but the warp
  // markers'; the view, the grid and the lines are the group's.
  struct Tile {
    Ticks song0 = 0, song1 = 1;
    double pos0 = 0.0, pos1 = 1.0;
    Ticks clip0 = 0, clip1 = 1;   // the whole clip, where the song plays it, and the x of its ends (they may lie outside)
    float x0 = 0.0f, x1 = 1.0f;
    double at = 0.0;              // ZW.8: the song tick pos0 lies on as written, without the track's groove
  };
  void setTile(const Tile& t) noexcept { tile_ = t; }
  bool panBegin(Vec2) override { return clip_ && sample() && drag_ == Drag::None; }  // ZW.4: a middle drag (BR.AJ)
  void panBy(Vec2 d) override {
    if (tile_) return v_.panGroup(d.x);
    if (const IRect w = wave(); w.w > 0) setZoom(z0_ - static_cast<double>(d.x) / w.w * (z1_ - z0_), z1_ - z0_);
  }
  void onHoverChanged(bool hovered) override {
    if (!hovered) setGhost(-1.0);
    Control::onHoverChanged(hovered);
  }
  // WF.2: a marker or brace held past the display's side keeps the view scrolling under it (zoomed in, the place it is
  // going to is outside the view), a frame at a time while the pointer rests there.
  void onFrame(double now) override {
    if (!edgeScrolling()) return;
    edgeStep(now);
    dragTo(lastDrag_);
    requestFrame();
  }
  bool edgeScrolling() const noexcept {
    if (tile_ || drag_ == Drag::None || drag_ == Drag::View || drag_ == Drag::Slide || !begun() || z1_ - z0_ >= 1.0) return false;
    const IRect w = wave();
    return lastDrag_.pos.x < static_cast<float>(w.x) || lastDrag_.pos.x > static_cast<float>(w.right());
  }
  Cursor cursorAt(Vec2 p) const override {
    Drag d = drag_;
    if (d == Drag::None && inTimeline(p)) d = Drag::View;
    if (d == Drag::None) d = hit(p).drag;
    if (d == Drag::None && ghostAt(p) >= 0.0) d = Drag::WarpNew;
    if (d == Drag::Select) d = Drag::None;
    switch (d) {
      case Drag::None: return Cursor::Arrow;
      case Drag::View: return Cursor::ResizeNS;
      case Drag::Brace: return Cursor::Move;
      default: return Cursor::ResizeEW;
    }
  }
  bool dragging() const noexcept { return drag_ != Drag::None; }
  const doc::ClipRef& clipRef() const noexcept { return ref_; }
  bool cancel() {
    if (drag_ == Drag::None) return false;
    if (drag_ == Drag::View || drag_ == Drag::Slide) {  // WF.1: the view as it was
      z0_ = pressZ0_;
      z1_ = pressZ1_;
    }
    drag_ = Drag::None;
    frozen_ = selecting_ = false;
    pressDoc_.reset();
    if (gestureOpen_ && v_.ctx_.store().inGesture()) (void)v_.ctx_.store().cancelGesture();
    gestureOpen_ = false;
    markDirty();
    return true;
  }
  int32_t selected() const noexcept {
    return clip_ && selected_ >= 0 && static_cast<size_t>(selected_) < clip_->markers.size() ? selected_ : -1;
  }

  // Geometry (device px), from the last layout.
  bool warped() const noexcept { return clip_ && doc::isWarped(clip_->warp); }
  IRect ruler() const noexcept {
    const IRect r = rect();
    const int32_t h = tile_ ? 0 : tree() ? tree()->uiScale().px(kRulerH) : static_cast<int32_t>(kRulerH);
    return {r.x, r.y, r.w, std::min(h, r.h)};
  }
  // AC.look: the time ruler (bar.beat / seconds) under the loop strip.
  IRect timeline() const noexcept {
    const IRect r = rect(), u = ruler();
    const int32_t h = tile_ ? 0 : tree() ? tree()->uiScale().px(kTimeH) : static_cast<int32_t>(kTimeH);
    return {r.x, u.bottom(), r.w, std::max(0, std::min(h, r.bottom() - u.bottom()))};
  }
  IRect strip() const noexcept {
    const IRect r = rect(), u = timeline();
    if (!warped() && !tile_) return {r.x, u.bottom(), r.w, 0};
    const int32_t h = tree() ? tree()->uiScale().px(kWarpStripH) : static_cast<int32_t>(kWarpStripH);
    if (!warped()) return {r.x, std::min(r.bottom(), u.bottom() + h), r.w, 0};  // (a tile's waveform as high as its neighbours')
    return {r.x, u.bottom(), r.w, std::max(0, std::min(h, r.bottom() - u.bottom()))};
  }
  IRect wave() const noexcept {
    const IRect r = rect(), s = strip();
    return {r.x, s.bottom(), r.w, std::max(0, r.bottom() - s.bottom())};
  }
  double frames() const noexcept {
    const doc::SampleRef* s = sample();
    return s ? static_cast<double>(std::max<int64_t>(1, s->frames)) : 1.0;
  }
  double rate() const noexcept {
    const doc::SampleRef* s = sample();
    return s ? s->rate : 48000.0;
  }
  // Content (warped) of a source frame and back, through the clip's law.
  double contentOf(double frame) const noexcept { return clip_ ? doc::warpContentAt(*clip_, rate(), frame) : 0.0; }
  double frameOf(double content) const noexcept { return clip_ ? doc::warpFrameAt(*clip_, rate(), content) : 0.0; }
  // The whole axis (warped: content ticks), and the part of it in view.
  void fullAxis(double& a0, double& a1) const noexcept {
    a0 = 0.0;
    a1 = 1.0;
    if (!clip_ || !sample()) return;
    const doc::AudioClip& c = *clip_;
    // The file, widened to what the clip plays (a looped clip: its brace; else its length from the start marker).
    const bool looped = contentLooped(doc::contentLoop(c));
    const double end = static_cast<double>(looped ? c.loop.end : c.contentStart + c.length);
    a0 = std::min({contentOf(0.0), static_cast<double>(c.contentStart), looped ? static_cast<double>(c.loop.start) : 1e300});
    a1 = std::max(contentOf(frames()), end);
    if (!(a1 > a0)) a1 = a0 + 1.0;
  }
  void axis(double& a0, double& a1) const noexcept {
    if (frozen_) {
      a0 = axis0_;
      a1 = axis1_;
      return;
    }
    if (tile_) {
      a0 = tile_->pos0;
      a1 = tile_->pos1;
      return;
    }
    double f0 = 0, f1 = 1;
    fullAxis(f0, f1);
    a0 = f0 + z0_ * (f1 - f0);
    a1 = f0 + z1_ * (f1 - f0);
  }
  // ZW.1: on the display's own axis (warped: content ticks; Off: source frames), the part the clip plays, and the
  // highlighted part of it (false: none, or it is all of it). A highlight over a loop's wrap: every pass it meets.
  bool playedRange(double& lo, double& hi) const noexcept {
    const doc::SampleRef* s = sample();
    if (!s) return false;
    const doc::AudioClip& c = *clip_;
    if (warped()) {
      lo = static_cast<double>(c.contentStart);
      hi = static_cast<double>(contentLooped(doc::contentLoop(c)) ? c.loop.end : c.contentStart + c.length);
    } else {
      lo = c.contentStartFrame;
      hi = c.contentStartFrame + c.seconds * s->rate * speedRatio();
    }
    return hi > lo;
  }
  bool highlightRange(double& lo, double& hi) const noexcept {
    if (!v_.highlight_ || !sample() || tile_ || v_.several()) return false;
    const doc::AudioClip& c = *clip_;
    Ticks a = std::max(v_.highlight_->start, c.start), b = std::min(v_.highlight_->end, c.start + c.length);
    if (a >= b || (a == c.start && b == c.start + c.length)) return false;
    if (warped()) {
      if (c.reverse) {  // it plays the window backwards
        const Ticks a0 = a;
        a = c.start + (c.start + c.length - b);
        b = c.start + (c.start + c.length - a0);
      }
      lo = std::numeric_limits<double>::max(), hi = std::numeric_limits<double>::lowest();
      forEachClipSegment(c.start, c.length, c.contentStart, doc::contentLoop(c), a, b, [&](const ClipSegment& g) {
        lo = std::min(lo, static_cast<double>(g.contentFrom));
        hi = std::max(hi, static_cast<double>(g.contentTo));
      });
      return hi > lo;
    }
    const TempoMap& tm = v_.snap_->timeline->tempoMap;
    const double t0 = tm.ticksToSeconds(c.start), k = rate() * speedRatio();
    double s0 = tm.ticksToSeconds(a) - t0, s1 = std::min(tm.ticksToSeconds(b) - t0, c.seconds);
    if (c.reverse) {
      const double s = s0;
      s0 = c.seconds - s1;
      s1 = c.seconds - s;
    }
    lo = c.contentStartFrame + s0 * k;
    hi = c.contentStartFrame + s1 * k;
    return hi > lo;
  }
  std::optional<std::pair<float, float>> highlightX() const noexcept {
    double lo = 0.0, hi = 0.0;
    if (!highlightRange(lo, hi)) return std::nullopt;
    return warped() ? std::pair(xOfContent(lo), xOfContent(hi)) : std::pair(xOf(lo), xOf(hi));
  }
  // ZW.4: the song tick at which the clip plays the place `pos` on the display's axis (its first pass there); `clamp`: a
  // place it does not play gives the nearer end of the clip, else nullopt. And the place a song tick inside it plays.
  std::optional<double> songAt(double pos, bool clamp) const noexcept {
    if (tile_ && clip_ && sample()) {
      const double u = tile_->pos1 != tile_->pos0 ? (pos - tile_->pos0) / (tile_->pos1 - tile_->pos0) : 0.0;
      if (!clamp && !(u >= -1e-9 && u <= 1.0 + 1e-9)) return std::nullopt;
      return static_cast<double>(tile_->song0) + std::clamp(u, 0.0, 1.0) * static_cast<double>(tile_->song1 - tile_->song0);
    }
    double lo = 0.0, hi = 0.0;
    if (!playedRange(lo, hi)) return std::nullopt;
    const doc::AudioClip& c = *clip_;
    if (!warped()) {
      if (!clamp && (pos < lo || pos > hi)) return std::nullopt;
      double s = (std::clamp(pos, lo, hi) - lo) / (rate() * speedRatio());
      if (c.reverse) s = c.seconds - s;
      const TempoMap& tm = v_.snap_->timeline->tempoMap;
      return std::clamp(tm.secondsToTicks(tm.ticksToSeconds(c.start) + s), static_cast<double>(c.start), static_cast<double>(c.start + c.length));
    }
    const ContentLoop l = doc::contentLoop(c);
    const auto first = static_cast<double>(clipContentAt(c.contentStart, l, 0)), len = static_cast<double>(c.length);
    double o = pos - first;
    if (contentLooped(l)) {
      const auto ls = static_cast<double>(l.start), le = static_cast<double>(l.end);
      if (!clamp && (pos < std::min(first, ls) || pos > le)) return std::nullopt;
      o = std::min(pos, le) - first;
      if (o < 0.0 && pos >= ls) o = le - first + (pos - ls);  // before the start marker, inside the loop: the first repeat
    }
    if (!clamp && (o < 0.0 || o > len)) return std::nullopt;
    o = std::clamp(o, 0.0, len);
    return static_cast<double>(c.start) + (c.reverse ? len - o : o);
  }
  double posOfSong(Ticks t) const noexcept {
    const doc::AudioClip& c = *clip_;
    const Ticks o = std::clamp<Ticks>(t - c.start, 0, c.length), w = c.reverse ? c.length - o : o;
    if (warped()) return static_cast<double>(clipContentAt(c.contentStart, doc::contentLoop(c), w));
    const TempoMap& tm = v_.snap_->timeline->tempoMap;
    const double s = std::min(tm.ticksToSeconds(c.start + o) - tm.ticksToSeconds(c.start), c.seconds);
    return c.contentStartFrame + (c.reverse ? c.seconds - s : s) * rate() * speedRatio();
  }
  double posAtX(float x) const noexcept { return warped() ? contentAtX(x) : frameAt(x); }
  float xOfSong(Ticks t) const noexcept { return warped() ? xOfContent(posOfSong(t)) : xOf(posOfSong(t)); }
  // The tick a click or a drag to x picks: a transient within reach, else the grid; Shift: as it is.
  std::optional<Ticks> pickAt(float x, Mods mods, bool clamp) const {
    const bool free = mod::snapFree(mods);
    double pos = posAtX(x);
    const double onset = free ? -1.0 : transientNear(x, 1.0f);
    if (onset >= 0.0) pos = warped() ? contentOf(onset) : onset;
    const std::optional<double> song = songAt(pos, clamp);
    if (!song) return std::nullopt;
    const doc::AudioClip& c = *clip_;
    auto t = static_cast<Ticks>(std::llround(*song));
    if (const Grid g = contentGrid(*v_.snap_); !free && onset < 0.0 && g.snapping()) t = g.snap(std::max<Ticks>(0, t));
    if (tile_) return std::clamp(t, tile_->clip0, tile_->clip1);
    return std::clamp<Ticks>(t, c.start, c.start + c.length);
  }
  // The transients drawn from px x0 to x1, a pixel more on both sides: found by search (the onsets ascend, and so does the
  // frame along the display, or it falls: a reversed clip's tile).
  std::span<const double> onsetsIn(const std::vector<double>& onsets, float x0, float x1) const noexcept {
    double a = frameAt(x0 - 1.0f), b = frameAt(x1 + 1.0f);
    if (b < a) std::swap(a, b);
    const auto lo = std::lower_bound(onsets.begin(), onsets.end(), a);
    return {lo, std::upper_bound(lo, onsets.end(), b)};
  }
  // The transient's frame nearest x within `reach` grab widths (−1: none).
  double transientNear(float x, float reach) const {
    const SampleAnalysisResult* an = clip_ ? v_.ctx_.sampleAnalysis().get(clip_->sample) : nullptr;
    if (an == nullptr || !an->transients) return -1.0;
    double best = -1.0;
    float bd = reach * grab() + 0.5f;
    for (const double f : onsetsIn(an->transients->onsets, x - bd, x + bd))
      if (const float d = std::abs(xOf(f) - x); d < bd) bd = d, best = f;
    return best;
  }
  // ZW.4: the transient whose pale marker the pointer is on in the warp strip (−1: none there, or it has its marker).
  double ghostAt(Vec2 p) const {
    const IRect s = strip();
    if (s.h <= 0 || p.y < static_cast<float>(s.y) || p.y >= static_cast<float>(s.bottom()) || markerNear(p.x) >= 0) return -1.0;
    return transientNear(p.x, 2.0f);
  }
  void setGhost(double frame) {
    if (frame == ghost_) return;
    ghost_ = frame;
    markDirty();
  }
  // The playhead (nullopt: not in this clip), the insert marker: a line each; only their columns are repainted.
  void setLines(std::optional<Ticks> playhead, std::optional<Ticks> insert) {
    auto inside = [this](std::optional<Ticks> t) -> std::optional<Ticks> {
      if (!t || !clip_ || !sample() || rect().w <= 0) return std::nullopt;
      return *t > clip_->start && *t < clip_->start + clip_->length ? t : std::nullopt;
    };
    playhead = inside(playhead), insert = inside(insert);
    auto move = [this](std::optional<Ticks>& at, std::optional<Ticks> to) {
      if (at == to) return;
      if (at && to && std::round(xOfSong(*at)) == std::round(xOfSong(*to))) return void(at = to);
      damageLine(at);
      at = to;
      damageLine(at);
    };
    move(playhead_, playhead);
    move(insert_, insert);
  }
  std::optional<Ticks> playhead() const noexcept { return playhead_; }
  void damageLine(std::optional<Ticks> t) {
    if (!t || tree() == nullptr) return;
    const IRect r = rect(), d = intersect(r, {static_cast<int32_t>(std::round(xOfSong(*t))) - 1, r.y, tree()->uiScale().px(1.0f) + 3, r.h});
    if (!d.empty()) tree()->damage().add(d.toRect());
  }
  double pxPerSongTick() const noexcept {
    double a0 = 0, a1 = 1;
    if (warped()) axis(a0, a1);
    const doc::AudioClip& c = *clip_;
    if (warped()) return a1 > a0 ? wave().w / (a1 - a0) : 0.0;
    return c.length > 0 ? std::abs(xOf(c.contentStartFrame + c.seconds * rate() * speedRatio()) - xOf(c.contentStartFrame)) / static_cast<double>(c.length) : 0.0;
  }
  // The view on the highlighted part, else on what the clip plays, with a little around it.
  void fit() {
    double lo = 0.0, hi = 0.0, a0 = 0.0, a1 = frames();
    const bool part = highlightRange(lo, hi);
    if (!part && !playedRange(lo, hi)) return resetView();
    if (warped()) fullAxis(a0, a1);
    if (!(a1 > a0)) return resetView();
    const double m = (part ? kHighlightMargin : kFitMargin) * (hi - lo);
    const double f0 = std::clamp((lo - m - a0) / (a1 - a0), 0.0, 1.0), f1 = std::clamp((hi + m - a0) / (a1 - a0), 0.0, 1.0);
    if (f1 > f0) setZoom(f0, f1 - f0);
    else resetView();
  }
  // WF.1: the view.
  void viewRange(double& z0, double& z1) const noexcept {
    z0 = z0_;
    z1 = z1_;
  }
  void resetView() noexcept {
    z0_ = 0.0;
    z1_ = 1.0;
  }
  void setZoom(double z0, double span) {
    const IRect w = wave();
    const double least = std::min(1.0, static_cast<double>(std::max(1, w.w)) / (kMaxPxPerSample * frames()));
    span = std::clamp(span, least, 1.0);
    z0_ = std::clamp(z0, 0.0, 1.0 - span);
    z1_ = z0_ + span;
    markDirty();
  }
  bool inTimeline(Vec2 p) const noexcept {
    const IRect t = timeline();
    return t.h > 0 && p.y >= static_cast<float>(t.y) && p.y < static_cast<float>(t.bottom()) && p.x >= static_cast<float>(t.x) &&
           p.x < static_cast<float>(t.right());
  }
  // What the last paint drew of the waveform (tests).
  const WaveformStats& signalStats() const noexcept { return signalStats_; }
  void addSources(AudioClipView::SampleView& v) const noexcept {
    v.fromFile += columnsOf_[static_cast<size_t>(WaveFrom::File)];
    v.fromRender += columnsOf_[static_cast<size_t>(WaveFrom::Now)];
    v.fromLast += columnsOf_[static_cast<size_t>(WaveFrom::Last)];
    v.rendering = v.rendering || rendering_;
  }
  uint32_t onsetsSeen() const noexcept { return onsetsSeen_; }
  float xOfContent(double t) const noexcept {
    const IRect w = wave();
    double a0 = 0, a1 = 1;
    axis(a0, a1);
    return static_cast<float>(w.x) + static_cast<float>((t - a0) / (a1 - a0) * static_cast<double>(w.w));
  }
  // SW.7 (SW-A-12): the user's grid on the content's ticks, adaptive at the view's zoom (logical px per tick).
  Grid contentGrid(const doc::Project& p) const noexcept {
    const IRect w = wave();
    double a0 = 0, a1 = 1;
    axis(a0, a1);
    const double scale = tree() ? static_cast<double>(tree()->scale()) : 1.0;
    const double ppt = a1 != a0 && w.w > 0 ? static_cast<double>(w.w) / std::abs(a1 - a0) / scale : 0.0;
    return Grid(v_.ctx_.grid(), p.timeline->sigMap, ppt);
  }
  double contentAtX(float x) const noexcept {
    const IRect w = wave();
    double a0 = 0, a1 = 1;
    axis(a0, a1);
    return w.w > 0 ? a0 + (static_cast<double>(x) - w.x) / static_cast<double>(w.w) * (a1 - a0) : a0;
  }
  // An Off clip's axis: source frames.
  void frameAxis(double& f0, double& f1) const noexcept {
    f0 = tile_ ? tile_->pos0 : z0_ * frames();
    f1 = tile_ ? tile_->pos1 : z1_ * frames();
  }
  float xOf(double frame) const noexcept {
    if (warped()) return xOfContent(contentOf(frame));
    const IRect w = wave();
    double f0 = 0.0, f1 = 1.0;
    frameAxis(f0, f1);
    return static_cast<float>(w.x) + static_cast<float>((frame - f0) / (f1 - f0) * static_cast<double>(w.w));
  }
  double frameAt(float x) const noexcept {
    if (warped()) return frameOf(contentAtX(x));
    const IRect w = wave();
    double f0 = 0.0, f1 = 1.0;
    frameAxis(f0, f1);
    return w.w > 0 ? f0 + (static_cast<double>(x) - w.x) / static_cast<double>(w.w) * (f1 - f0) : f0;
  }
  const doc::SampleRef* sample() const noexcept {
    return clip_ && v_.snap_ ? doc::findSample(*v_.snap_, clip_->sample) : nullptr;
  }
  double speedRatio() const noexcept {
    if (!clip_ || !v_.snap_) return 1.0;
    const std::optional<doc::TrackPath> path = doc::findTrack(*v_.snap_, ref_.track);
    return path ? doc::audioRateRatio(*v_.snap_, *path, *clip_) : 1.0;
  }
  double markerFrame() const noexcept {
    if (!clip_) return 0.0;
    const doc::AudioClip& c = *clip_;
    return c.warp == doc::AudioWarp::Off ? c.contentStartFrame : frameOf(static_cast<double>(c.contentStart));
  }
  float startX() const noexcept {
    if (!clip_) return 0.0f;
    return warped() ? xOfContent(static_cast<double>(clip_->contentStart)) : xOf(clip_->contentStartFrame);
  }
  float warpMarkerX(size_t i) const noexcept {
    if (!clip_ || i >= clip_->markers.size()) return 0.0f;
    return xOfContent(static_cast<double>(clip_->markers[i].content));
  }
  Menu* openMenu(Vec2 at);

private:
  enum class Drag : uint8_t { None, Marker, LoopStart, LoopEnd, Brace, WarpMove, WarpSlide, View, Select, WarpNew, Slide };
  struct Hit {
    Drag drag = Drag::None;
    int32_t marker = -1;
  };
  float grab() const noexcept { return static_cast<float>(tree() ? tree()->uiScale().px(kGrab) : static_cast<int32_t>(kGrab)); }
  // The warp marker nearest x within reach (−1: none).
  int32_t markerNear(float x) const noexcept {
    if (!warped()) return -1;
    int32_t best = -1;
    float bd = grab() + 0.5f;
    for (size_t i = 0; i < clip_->markers.size(); ++i) {
      const float d = std::abs(warpMarkerX(i) - x);
      if (d < bd) {
        bd = d;
        best = static_cast<int32_t>(i);
      }
    }
    return best;
  }
  Hit hit(Vec2 p) const {
    if (!clip_ || !sample()) return {};
    const IRect u = ruler();
    const float g = grab();
    if (p.y < static_cast<float>(u.y) || p.y >= static_cast<float>(rect().bottom())) return {};
    const doc::AudioClip& c = *clip_;
    if (p.y < static_cast<float>(u.bottom())) {  // the ruler: loop brace, start marker
      if (warped() && c.loop.enabled) {
        const float xa = xOfContent(static_cast<double>(c.loop.start)), xb = xOfContent(static_cast<double>(c.loop.end));
        if (std::abs(p.x - xa) <= g) return {Drag::LoopStart};
        if (std::abs(p.x - xb) <= g) return {Drag::LoopEnd};
        if (p.x > xa && p.x < xb && std::abs(p.x - startX()) > g) return {Drag::Brace};
      }
      if (std::abs(p.x - startX()) <= g) return {Drag::Marker};
      return {};
    }
    if (const int32_t m = markerNear(p.x); m >= 0) return {Drag::WarpMove, m};
    if (!tile_ && std::abs(p.x - startX()) <= g && !warped()) return {Drag::Marker};
    return {};
  }
  // The drag went its first step: until then the press is a click, whatever it is on.
  bool begun() const noexcept { return gestureOpen_ || selecting_; }
  void dragTo(const PointerEvent& e);
  void slideTo(const PointerEvent& e);
  void doubleClick(Vec2 p);
  void pick(TickRange r);
  void pinAround(double content);
  bool forwardKey(const KeyEvent& e);
  WaveSources renders(double lo, double hi);
  void paintWaveform(PaintContext& ctx, float xa, float xb, Rgba colour);
  void paintTimeline(PaintContext& ctx);
  void paintStretch(PaintContext& ctx);
  void paintFades(PaintContext& ctx, float xa, float xb);

  bool wheel(const PointerEvent& e);
  AudioClipView& v_;
  doc::ClipRef ref_{};
  doc::AudioClipPtr clip_;
  std::optional<Tile> tile_;
  // WF.1: the view (fractions of the whole axis), a view drag's press, the last paint's waveform.
  double z0_ = 0.0, z1_ = 1.0;
  Vec2 pressPos_{0.0f, 0.0f};
  double pressZ0_ = 0.0, pressZ1_ = 1.0;
  WaveformStats signalStats_;
  uint32_t onsetsSeen_ = 0;  // the transients the last paint went through
  std::vector<float> onsetX_;  // (scratch: their columns, ascending, and the line of each)
  std::vector<Rgba> onsetInk_;
  std::vector<WavePiece> pieces_;  // (scratch: the painted view's linear pieces)
  // ZW.8: the clip's key in the waveform cache (0: it is not the document's; unset: not asked since the clip was set), what it
  // plays, whether its render is on its way, and the columns the last paint drew of the sample, the old render, the render.
  std::optional<uint64_t> renderKey_;
  PlayedPasses played_;
  bool rendering_ = false;
  std::array<uint32_t, kWaveFroms> columnsOf_{};
  Drag drag_ = Drag::None;
  float pressX_ = 0.0f;
  // WF.2: what was under the pointer at the press (content ticks / source frame): the drag is measured from there, so
  // it still is when the view has scrolled under the pointer; the last drag event and when the view last stepped.
  double pressContent_ = 0.0, pressFrame_ = 0.0;
  PointerEvent lastDrag_{};
  double edgeAt_ = -1.0;
  void edgeStep(double now);
  doc::AudioClipPtr pressClip_;
  // BR25.D: a Slide drag: the document at its press, song ticks per px (a tile, a warped clip) or source frames per px (Off),
  // the room the clip has, how far it slid. `selecting_`: it went its first step, so it is no click.
  doc::Snapshot pressDoc_;
  double slidePerPx_ = 0.0;
  doc::ops::SlideRange slideRoom_{};
  Ticks slideDt_ = 0;
  int32_t marker_ = -1;    // the warp marker being dragged
  int32_t selected_ = -1;  // the selected warp marker (Delete)
  // ZW.4: a Select drag: the tick pressed and whether it has moved; the ghost marker's frame (−1: none); the lines drawn.
  Ticks selectFrom_ = 0;
  bool selecting_ = false;
  double ghost_ = -1.0;
  std::optional<Ticks> playhead_, insert_;
  bool frozen_ = false;
  double axis0_ = 0.0, axis1_ = 1.0;
  bool gestureOpen_ = false;
};

// ZW.8: the renders a warped clip is drawn from now, with [lo, hi] of its content in view: its track's (one render for both:
// the first to ask starts it), and until that is there the one before. A clip that is not the document's (as a drag in the group
// would leave it) asks for none: it would be rendered under a document it is not in, once per step. Its last one is moved.
WaveSources SampleDisplay::renders(double lo, double hi) {
  WaveSources src;
  Waveforms& waves = v_.ctx_.waveforms();
  const doc::AudioClip& c = *clip_;
  if (!waves.hasClipRenderer() || !rendersWaveform(c.warp)) return src;
  if (tile_) {
    const double a = std::min(tile_->pos0, tile_->pos1), b = std::max(tile_->pos0, tile_->pos1), dir = tile_->pos1 < tile_->pos0 ? -1.0 : 1.0;
    played_.pass[0] = {a, b, tile_->at + (a - tile_->pos0) * dir, dir};
    played_.count = 1;
  } else {
    played_ = playedPasses(c);
  }
  if (!renderKey_) renderKey_ = clip_edits::findAudioClip(*v_.snap_, ref_) == clip_.get() ? clipRenderKey(*v_.snap_, ref_.track, c) : 0;
  const RenderedWave* last = nullptr;
  if (*renderKey_ == 0) {
    last = waves.lastRender(c.id);
  } else {
    double t0 = std::numeric_limits<double>::max(), t1 = std::numeric_limits<double>::lowest();
    for (const PlayedPass& p : played_.view())
      if (const double a = std::max(lo, p.c0), b = std::min(hi, p.c1); b > a) {
        t0 = std::min({t0, p.songAt(a), p.songAt(b)});
        t1 = std::max({t1, p.songAt(a), p.songAt(b)});
      }
    RenderFocus focus;
    if (t1 > t0) focus.from = static_cast<Ticks>(std::floor(t0)), focus.to = static_cast<Ticks>(std::ceil(t1));
    if (playhead_) focus.point = *playhead_, focus.hasPoint = true;
    const RenderedLookup r = waves.rendered(v_.snap_, ref_, c, *renderKey_, &focus);
    rendering_ = r.rendering;
    if (r.wave != nullptr && !r.stale) src.now = r.wave;
    else src.parts = r.partial, last = r.last;
  }
  if (last != nullptr && last->overview && last->clip && last->clip->sample == c.sample) src.last = last;
  // An arriving part has no frames, only its overview: closer in, the render before (or the sample) is the clearer picture until
  // the whole of it is there.
  if (src.parts != nullptr) {
    WaveformLevel lv[kMaxOverviewLevels];
    const double perTick = src.parts->wave.rate * 60.0 / (v_.snap_->timeline->tempoMap.bpmAt(c.start) * static_cast<double>(kPpq));
    if (waveformLevelFor(waveformData(*src.parts->wave.overview, nullptr, lv), perTick * (hi - lo) / std::max(1, wave().w)) < 0) src.parts = nullptr;
  }
  return src;
}

// BR25.D: the waveform is the sample's own values at every zoom, in one ink: each column's min and max, closer in the curve
// through the samples and a dot on each (ui::drawWaveform, as the arrangement's clips and the Sampler draw theirs). It makes
// the columns of the painted rect only, so nothing is kept between paints. ZW.8: what a time-stretched clip plays, from its
// render (warped_wave.h). The clip's gain scales all of it, as on the track; the fades do not (they are curves over the ends).
void SampleDisplay::paintWaveform(PaintContext& ctx, float xa, float xb, Rgba colour) {
  const Theme& th = *ctx.res.theme;
  DrawList& dl = ctx.dl;
  const IRect w = wave();
  const media::WaveformOverview* ov = v_.ctx_.waveforms().overview(clip_->sample);
  if (!ov) {
    const FontId font = ctx.res.uiFonts ? ctx.res.uiFonts->small : kNoFont;
    paint::text(ctx, font, w, "Loading waveform\xE2\x80\xA6", th.face.ink, TextAlign::Center, 8, 8);
    return;
  }
  // The view's linear pieces: from warp marker to warp marker (content ticks from a0; an Off clip: the view, in frames),
  // ZW.8: or of the clip's renders.
  double a0 = 0.0, a1 = 1.0;
  if (warped()) axis(a0, a1);
  else frameAxis(a0, a1);
  const double pxPerUnit = static_cast<double>(w.w) / (a1 - a0), lo = std::min(a0, a1), hi = std::max(a0, a1);
  WaveSources src;
  rendering_ = false;
  if (warped()) {
    src = renders(lo, hi);
    wavePieces(*clip_, rate(), v_.snap_->timeline->tempoMap, played_.view(), src, lo, hi, 32.0 / std::abs(pxPerUnit), pieces_);
  } else {
    pieces_.assign(1, {lo, hi, lo, hi, WaveFrom::File});
  }
  // WF.1: of each source the frames in view, and below the overview's resolution their samples (the file's are read in the
  // background; the overview meanwhile). The piece with the fewest frames a px decides, as in the arrangement: the view's
  // average would leave a stretched one in steps.
  struct Source {
    WaveformLevel lv[kMaxOverviewLevels];
    WaveformData data;
    double lo = 1e300, hi = -1e300, fpp = 1e300;
    void set(const media::WaveformOverview& o, const media::SampleWindow* s) { data = waveformData(o, s, lv); }
    bool closer() const { return waveformLevelFor(data, fpp) < 0; }
  } from[kWaveFroms];
  for (const WavePiece& p : pieces_) {
    Source& s = from[static_cast<size_t>(p.from)];
    s.lo = std::min({s.lo, p.f0, p.f1});
    s.hi = std::max({s.hi, p.f0, p.f1});
    if (const double px = (p.c1 - p.c0) * std::abs(pxPerUnit); px >= 1.0) s.fpp = std::min(s.fpp, std::abs(p.f1 - p.f0) / px);
  }
  Source &file = from[static_cast<size_t>(WaveFrom::File)], &now = from[static_cast<size_t>(WaveFrom::Now)], &old = from[static_cast<size_t>(WaveFrom::Last)];
  Waveforms& waves = v_.ctx_.waveforms();
  file.set(*ov, nullptr);
  uint32_t channels = std::max<uint32_t>(1, file.data.channels);
  file.lo = std::clamp(file.lo, 0.0, frames());
  file.hi = std::clamp(file.hi, 0.0, frames());
  if (file.hi > file.lo && file.closer())
    if (const media::SampleWindow* s = waves.window(clip_->sample, static_cast<int64_t>(std::floor(file.lo)) - kWaveformSampleMargin,
                                                    static_cast<int64_t>(std::ceil(file.hi)) + kWaveformSampleMargin))
      file.set(*ov, s);
  if (src.parts != nullptr) now.set(*src.parts->wave.overview, nullptr);
  if (src.now != nullptr) {
    now.set(*src.now->overview, nullptr);
    if (now.hi > now.lo && now.closer()) {
      const media::SampleWindow* s = waves.renderedFrames(v_.snap_, ref_, *clip_, *src.now);  // (without them it may render anew)
      now.data = {};
      if (src.now->overview) now.set(*src.now->overview, s);
    }
  }
  if (src.last != nullptr) old.set(*src.last->overview, src.last->frames.get());
  if (waves.hasClipRenderer() && rendersWaveform(clip_->warp)) channels = std::min(channels, 2u);  // (a clip plays two at most)
  for (Source& s : from) {  // each in the file's lanes
    for (WaveformLevel& l : s.lv)
      for (uint32_t c = std::max(1u, s.data.channels); c < channels; ++c) l.minMax[c] = l.minMax[c - 1];
    for (uint32_t c = std::max(1u, s.data.channels); c < channels; ++c) s.data.samples.channel[c] = s.data.samples.channel[c - 1];
    if (s.data.channels > 0) s.data.channels = channels;
  }
  signalStats_ = {};
  columnsOf_ = {};
  const float wy0 = static_cast<float>(w.y), wy1 = static_cast<float>(w.bottom());
  const float wx0 = static_cast<float>(w.x), wx1 = static_cast<float>(w.right());
  const float laneH = (wy1 - wy0) / static_cast<float>(channels);
  const float amp = 0.5f * laneH - static_cast<float>(ctx.scale.px(3.0f));
  const Rgba bg = th.face.body;
  const Rgba in = lerp(colour, rgba(255, 255, 255), 0.16f), out = lerp(bg, colour, 0.3f);  // the played part, the rest
  const float lw = std::max(1.0f, ctx.scale.factor);
  // The lanes' separators and zero lines (the zero line is the row ui::drawWaveform centres a lane on).
  for (uint32_t c = 0; c < channels; ++c) {
    const float top = wy0 + laneH * static_cast<float>(c);
    const float mid = std::floor(top + 0.5f * laneH);
    if (c > 0) dl.addRectFilled({wx0, std::round(top), wx1, std::round(top) + 1.0f}, th.face.track);
    dl.addRectFilled({wx0, mid, wx1, mid + 1.0f}, withAlpha(th.face.tick, 90));
  }
  // Each piece (px pa … pb show frames fa … fb) over its whole columns. A reversed clip in the group's view runs backwards.
  const auto piece = [&](WaveFrom of, double fa, double fb, double pa, double pb) {
    const WaveformData& data = from[static_cast<size_t>(of)].data;
    if (data.channels == 0 || std::max(pa, pb) < static_cast<double>(ctx.clip.x) - 1.0 || std::min(pa, pb) > static_cast<double>(ctx.clip.right()) + 1.0) return;
    if (pb < pa) {
      std::swap(pa, pb);
      std::swap(fa, fb);
    }
    const double ia = std::ceil(pa - 0.5), ib = std::ceil(pb - 0.5);
    if (ib <= ia || fa == fb) return;
    const double s = (fb - fa) / (pb - pa);
    const double ga = fa + (ia - pa) * s, gb = fa + (ib - pa) * s;
    WaveformDraw d;
    d.reverse = gb < ga;
    d.frame0 = std::min(ga, gb);
    d.frame1 = std::max(ga, gb);
    d.rect = {static_cast<float>(ia), wy0, static_cast<float>(ib), wy1};
    d.gain = amp / (0.5f * laneH) * doc::audioClipGain(clip_->gainDb);
    d.lineWidth = lw;
    const auto part = [&](float c0, float c1, Rgba col) {
      if (!(c1 > c0)) return;
      d.clipX0 = c0;
      d.clipX1 = c1;
      d.colour = col;
      const WaveformStats st = drawWaveform(dl, data, d);
      columnsOf_[static_cast<size_t>(of)] += st.columns;
      if (st.columns > signalStats_.columns || signalStats_.level == -2) {
        const uint32_t dots = signalStats_.dots;
        signalStats_ = st;
        signalStats_.dots += dots;
      } else {
        signalStats_.dots += st.dots;
      }
    };
    part(wx0, xa, out);
    part(xb, wx1, out);
    part(xa, xb, in);
  };
  for (const WavePiece& p : pieces_)
    piece(p.from, p.f0, p.f1, static_cast<double>(w.x) + (p.c0 - a0) * pxPerUnit, static_cast<double>(w.x) + (p.c1 - a0) * pxPerUnit);
  if (rendering_) paintRenderingMark(dl, ctx.scale, std::round(tile_ ? tile_->x0 : xa), xa, xb, wy1);
}

// The time ruler: warped, bar.beat of the content (1 = content tick 0, 4/4 as the beat grid); Off, seconds of the file.
// Labels at least 40 px apart (beats when they fit, else every 1, 2, 4 … bars); ticks at bars / beats (and 16ths when
// they are 6 px apart).
void SampleDisplay::paintTimeline(PaintContext& ctx) {
  const Theme& th = *ctx.res.theme;
  DrawList& dl = ctx.dl;
  const IRect t = timeline(), w = wave();
  if (t.h <= 0 || w.w <= 0) return;
  const FontId font = ctx.res.uiFonts ? ctx.res.uiFonts->small : kNoFont;
  const float minGap = static_cast<float>(ctx.scale.px(40.0f));
  const float ty1 = static_cast<float>(t.bottom());
  const float major = static_cast<float>(ctx.scale.px(6.0f)), minor = static_cast<float>(ctx.scale.px(3.0f));
  const float tx0 = static_cast<float>(t.x), tx1 = static_cast<float>(t.right());
  char num[32];
  auto label = [&](float x, const char* s, Rgba col) {
    if (font == kNoFont || x < tx0 - 0.5f || x >= tx1 - static_cast<float>(ctx.scale.px(12.0f))) return;
    paint::text(ctx, font, {static_cast<int32_t>(x), t.y, t.right() - static_cast<int32_t>(x), t.h - ctx.scale.px(3.0f)}, s, col,
                TextAlign::Left, ctx.scale.px(3.0f), 0);
  };
  auto tick = [&](float x, float h, Rgba col) {
    if (x >= tx0 && x < tx1) dl.addRectFilled({x, ty1 - h, x + 1.0f, ty1}, col);
  };
  if (warped()) {
    double a0 = 0, a1 = 1;
    axis(a0, a1);
    const double pxPerTick = static_cast<double>(w.w) / (a1 - a0);
    const double pxPerBeat = pxPerTick * static_cast<double>(kPpq);
    // Ticks: 16ths, beats, bars, as dense as they stay apart.
    const Ticks sub = kPpq / 4;
    const Ticks tickStep = pxPerTick * static_cast<double>(sub) >= 6.0 ? sub : pxPerBeat >= 5.0 ? kPpq : kTicksPerWhole;
    for (Ticks k = static_cast<Ticks>(std::ceil(a0 / static_cast<double>(tickStep))) * tickStep; static_cast<double>(k) <= a1; k += tickStep) {
      const float x = std::round(xOfContent(static_cast<double>(k)));
      const bool bar = k % kTicksPerWhole == 0, beat = k % kPpq == 0;
      tick(x, bar ? major : beat ? minor + 1.0f : minor - 1.0f, bar ? th.face.tick : withAlpha(th.face.tick, beat ? 170 : 110));
    }
    if (pxPerBeat >= static_cast<double>(minGap)) {  // every beat: "1", "1.2", "1.3", "1.4", "2"
      for (Ticks k = static_cast<Ticks>(std::ceil(a0 / static_cast<double>(kPpq))) * kPpq; static_cast<double>(k) <= a1; k += kPpq) {
        const int64_t bar = (k >= 0 ? k : k - kTicksPerWhole + 1) / kTicksPerWhole;
        const int64_t beat = (k - bar * kTicksPerWhole) / kPpq;
        if (beat == 0) std::snprintf(num, sizeof num, "%lld", static_cast<long long>(bar + 1));
        else std::snprintf(num, sizeof num, "%lld.%lld", static_cast<long long>(bar + 1), static_cast<long long>(beat + 1));
        label(std::round(xOfContent(static_cast<double>(k))), num, beat == 0 ? th.text.secondary : th.face.ink);
      }
    } else {
      const double pxPerBar = pxPerTick * static_cast<double>(kTicksPerWhole);
      int64_t every = 1;
      while (pxPerBar * static_cast<double>(every) < static_cast<double>(minGap) && every < (int64_t{1} << 30)) every *= 2;
      int64_t first = static_cast<int64_t>(std::ceil(a0 / static_cast<double>(kTicksPerWhole)));
      if (const int64_t rem = ((first % every) + every) % every; rem != 0) first += every - rem;
      for (int64_t bar = first; static_cast<double>(bar * kTicksPerWhole) <= a1; bar += every) {
        std::snprintf(num, sizeof num, "%lld", static_cast<long long>(bar + 1));
        label(std::round(xOfContent(static_cast<double>(bar * kTicksPerWhole))), num, th.text.secondary);
      }
    }
  } else {
    // WF.1: seconds over the view (zoomed in: down to 10 µs steps; only the view's ticks are walked).
    const double r = std::max(1.0, rate());
    const double s0 = frameAt(static_cast<float>(w.x)) / r, s1 = frameAt(static_cast<float>(w.right())) / r;
    const double pxPerSec = static_cast<double>(w.w) / std::max(1e-12, s1 - s0);
    static constexpr double kSteps[] = {1e-5, 2e-5, 5e-5, 1e-4, 2e-4, 5e-4, 0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.25, 0.5,
                                        1,    2,    5,    10,   15,   30,   60,    120,   300,   600,  1800, 3600};
    double every = kSteps[std::size(kSteps) - 1];
    for (const double s : kSteps)
      if (pxPerSec * s >= static_cast<double>(minGap)) {
        every = s;
        break;
      }
    const double mant = every / std::pow(10.0, std::floor(std::log10(every)));
    const double minorEvery = every / (std::abs(mant - 2.0) < 1e-9 ? 4.0 : 5.0);
    if (pxPerSec * minorEvery >= 5.0) {
      auto i = static_cast<int64_t>(std::ceil(s0 / minorEvery - 1e-9));
      for (int n = 0; static_cast<double>(i) * minorEvery <= s1 && n < 4000; ++i, ++n)
        tick(std::round(xOf(static_cast<double>(i) * minorEvery * r)), minor, withAlpha(th.face.tick, 130));
    }
    const int decimals = every >= 1.0 ? 0 : std::clamp(static_cast<int>(std::ceil(-std::log10(every) - 1e-9)), 1, 6);
    auto i = static_cast<int64_t>(std::ceil(s0 / every - 1e-9));
    for (int n = 0; static_cast<double>(i) * every <= s1 + 1e-9 && n < 1000; ++i, ++n) {
      const double s = static_cast<double>(i) * every;
      const float x = std::round(xOf(s * r));
      tick(x, major, th.face.tick);
      if (s >= 60.0 && every >= 1.0) std::snprintf(num, sizeof num, "%d:%02d", static_cast<int>(s) / 60, static_cast<int>(s) % 60);
      else if (s >= 60.0)
        std::snprintf(num, sizeof num, "%d:%0*.*f", static_cast<int>(s) / 60, decimals + 3, decimals, s - 60.0 * std::floor(s / 60.0));
      else std::snprintf(num, sizeof num, "%gs", s);
      label(x, num, th.text.secondary);
    }
  }
}

// Each segment between warp markers tinted by its speed against the source tempo (faster: accent.arm, slower:
// accent.solo; alpha by |log2 speed|, full at an octave), with its speed in the warp strip when it fits. The parts
// before the first and after the last marker run at their neighbour's slope (warpFrameAt).
void SampleDisplay::paintStretch(PaintContext& ctx) {
  const doc::AudioClip& c = *clip_;
  if (c.markers.size() < 2) return;
  const Theme& th = *ctx.res.theme;
  DrawList& dl = ctx.dl;
  const IRect st = strip(), w = wave();
  const float wx0 = static_cast<float>(w.x), wx1 = static_cast<float>(w.right());
  const double fpt = doc::framesPerContentTick(rate(), c.sourceBpm);
  if (!(fpt > 0.0)) return;
  const FontId font = ctx.res.uiFonts ? ctx.res.uiFonts->small : kNoFont;
  const bool backwards = tile_ && tile_->pos1 < tile_->pos0;  // a reversed clip's tile: later markers lie further left
  char buf[24];
  for (size_t i = 0; i + 1 < c.markers.size(); ++i) {
    const doc::WarpMarker &m0 = c.markers[i], &m1 = c.markers[i + 1];
    const double dc = static_cast<double>(m1.content - m0.content);
    if (!(dc > 0.0)) continue;
    const double speed = (m1.sourceFrame - m0.sourceFrame) / dc / fpt;
    if (!(speed > 0.0)) continue;
    const double oct = std::abs(std::log2(speed));
    float mx0 = std::round(warpMarkerX(i)), mx1 = std::round(warpMarkerX(i + 1));
    const bool first = i == 0, last = i + 2 == c.markers.size();
    if (backwards) std::swap(mx0, mx1);
    float x0 = mx0, x1 = mx1;
    if (backwards ? last : first) x0 = wx0;  // before the first marker: this segment's slope; after the last: the last one's
    if (backwards ? first : last) x1 = wx1;
    x0 = std::clamp(x0, wx0, wx1);
    x1 = std::clamp(x1, wx0, wx1);
    if (!(x1 > x0)) continue;
    const Rgba hue = speed > 1.0 ? th.accent.arm : th.accent.solo;
    if (oct > 0.004) {  // the red reads stronger than the blue at one alpha: each its own scale
      const double t = std::min(1.0, oct);
      const auto a = static_cast<uint32_t>(speed > 1.0 ? 12.0 + 40.0 * t : 22.0 + 60.0 * t);
      dl.addRectFilled({x0, static_cast<float>(st.y), x1, static_cast<float>(w.bottom())}, withAlpha(hue, a));
    }
    // The speed, centred between the two markers.
    if (font != kNoFont && st.h > 0 && mx1 - mx0 >= static_cast<float>(ctx.scale.px(52.0f))) {
      std::snprintf(buf, sizeof buf, "%.2f\xC3\x97", speed);
      paint::text(ctx, font, {static_cast<int32_t>(mx0), st.y, static_cast<int32_t>(mx1 - mx0), st.h}, buf,
                  oct > 0.004 ? lerp(hue, th.face.handle, 0.45f) : th.face.ink, TextAlign::Center, 6, 6);
    }
  }
}

// The fades as curves over the waveform's ends (the arrangement's automation-curve law), the faded part shaded. A
// reversed clip plays the region backwards: its fade-in is at the region's right end. A looped clip's fade-out happens
// in some later pass of the loop, so only its fade-in is drawn.
void SampleDisplay::paintFades(PaintContext& ctx, float xa, float xb) {
  const doc::AudioClip& c = *clip_;
  const Theme& th = *ctx.res.theme;
  DrawList& dl = ctx.dl;
  const IRect w = wave();
  const float wy0 = static_cast<float>(w.y) + 1.0f, wy1 = static_cast<float>(w.bottom()) - 1.0f;
  const Ticks fi = std::clamp<Ticks>(c.fadeIn.length, 0, c.length), fo = std::clamp<Ticks>(c.fadeOut.length, 0, c.length - fi);
  // A fade's width in px from the region's start (in) or end (out).
  auto width = [&](Ticks len, bool atStart) -> float {
    if (len <= 0) return 0.0f;
    if (tile_) return static_cast<float>(static_cast<double>(len) * (tile_->x1 - tile_->x0) / static_cast<double>(std::max<Ticks>(1, c.length)));
    if (warped()) {
      const double s = static_cast<double>(c.contentStart);
      const double e = static_cast<double>(c.contentStart + c.length);
      return atStart ? xOfContent(s + static_cast<double>(len)) - xOfContent(s) : xOfContent(e) - xOfContent(e - static_cast<double>(len));
    }
    const TempoMap& tm = v_.snap_->timeline->tempoMap;
    const double secs = atStart ? tm.ticksToSeconds(c.start + len) - tm.ticksToSeconds(c.start)
                                : tm.ticksToSeconds(c.start + c.length) - tm.ticksToSeconds(c.start + c.length - len);
    return xOf(c.contentStartFrame + secs * rate() * speedRatio()) - xOf(c.contentStartFrame);
  };
  const bool looped = !tile_ && warped() && contentLooped(doc::contentLoop(c));
  const float inW = width(fi, true), outW = looped ? 0.0f : width(fo, false);
  const Rgba shade = rgba(0, 0, 0, 96), line = withAlpha(th.face.handle, 150);
  const float lw = std::max(1.0f, ctx.scale.factor);
  Vec2 pts[65];
  auto fade = [&](float x0, float fw, float curve, bool rising) {
    if (fw < 1.0f) return;
    // WF.1: the part of the fade in view (zoomed in, a fade is many displays wide).
    const double ta = std::clamp(static_cast<double>(static_cast<float>(w.x) - 8.0f - x0) / fw, 0.0, 1.0);
    const double tb = std::clamp(static_cast<double>(static_cast<float>(w.right()) + 8.0f - x0) / fw, 0.0, 1.0);
    if (!(tb > ta)) return;
    const int n = std::clamp(static_cast<int>((tb - ta) * fw / 3.0), 2, 64);
    for (int i = 0; i <= n; ++i) {
      const double t = ta + (tb - ta) * static_cast<double>(i) / n;
      const double g = rising ? automationShape(t, curve) : 1.0 - automationShape(t, curve);
      pts[i] = {x0 + fw * static_cast<float>(t), wy1 - static_cast<float>(g) * (wy1 - wy0)};
    }
    for (int i = 0; i < n; ++i) {
      const Vec2 q[4] = {{pts[i].x, wy0}, {pts[i + 1].x, wy0}, pts[i + 1], pts[i]};
      dl.addConvexPolyFilled(q, shade);
    }
    smoothPolyline(dl, pts, static_cast<uint32_t>(n + 1), line, lw);
  };
  // Forward: in at the region's start rising, out at its end falling; reversed: mirrored.
  if (!c.reverse || tile_) {  // (a tile runs with the song)
    fade(xa, inW, c.fadeIn.curve, true);
    fade(xb - outW, outW, c.fadeOut.curve, false);
  } else {
    fade(xb - inW, inW, c.fadeIn.curve, false);
    fade(xa, outW, c.fadeOut.curve, true);
  }
}

void SampleDisplay::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  DrawList& dl = ctx.dl;
  const IRect r = rect();
  const Rgba bg = th->face.body;
  // WF.1: zoomed in, markers and braces lie outside the display: nothing of them is drawn past it.
  struct Clip {
    DrawList& dl;
    explicit Clip(DrawList& d, const Rect& rc) : dl(d) { dl.pushClip(rc); }
    ~Clip() { dl.popClip(); }
  } clipGuard(dl, r.toRect());
  dl.addRectFilled(r.toRect(), bg);
  const IRect u = ruler(), tl = timeline(), st = strip(), w = wave();
  dl.addRectFilled(u.toRect(), lerp(bg, th->face.track, 0.75f));
  dl.addRectFilled(tl.toRect(), lerp(bg, th->face.track, 0.4f));
  if (st.h > 0) dl.addRectFilled(st.toRect(), lerp(bg, th->face.track, 0.18f));
  dl.addRectFilled({static_cast<float>(r.x), static_cast<float>(tl.bottom()) - 1.0f, static_cast<float>(r.right()), static_cast<float>(tl.bottom())},
                   th->face.track);
  if (!clip_ || r.w <= 0) return;
  const doc::AudioClip& c = *clip_;
  const doc::SampleRef* s = sample();
  const Rgba colour = hex(c.colour.rgb);
  const FontId font = ctx.res.uiFonts ? ctx.res.uiFonts->small : kNoFont;
  if (!s || !v_.ctx_.sampleAvailable(c.sample)) {
    dl.addRectFilled(w.toRect(), rgba(200, 40, 35, 90));
    paint::text(ctx, font, w, "Sample missing: " + (s ? s->path : std::string("?")), th->text.primary, TextAlign::Center, 8, 8);
    return;
  }
  const bool isWarped = warped();
  const float wx0 = static_cast<float>(w.x), wx1 = static_cast<float>(w.right());
  const float wy0 = static_cast<float>(w.y), wy1 = static_cast<float>(w.bottom());
  // The region the clip plays: subtly lit in the clip colour (the rest stays dark and its waveform dim).
  float xa = 0.0f, xb = 0.0f;
  if (isWarped) {
    const Ticks end = contentLooped(doc::contentLoop(c)) ? c.loop.end : c.contentStart + c.length;
    xa = xOfContent(static_cast<double>(c.contentStart));
    xb = xOfContent(static_cast<double>(end));
  } else {
    xa = xOf(c.contentStartFrame);
    xb = xOf(c.contentStartFrame + c.seconds * s->rate * speedRatio());
  }
  if (tile_) xa = tile_->x0, xb = tile_->x1;  // (the fades hang there)
  // WF.1: zoomed in, the region's ends may lie far outside the display: the fades hang on the ends themselves.
  const float fxa = std::clamp(std::round(xa), wx0 - 1.0e6f, wx1 + 1.0e6f), fxb = std::clamp(std::round(xb), wx0 - 1.0e6f, wx1 + 1.0e6f);
  xa = tile_ ? wx0 : std::clamp(std::round(xa), wx0, wx1);
  xb = tile_ ? wx1 : std::clamp(std::round(xb), wx0, wx1);
  if (xb > xa) {
    dl.addRectFilled({xa, wy0, xb, wy1}, lerp(bg, colour, 0.075f));
    if (st.h > 0) dl.addRectFilled({xa, static_cast<float>(st.y), xb, static_cast<float>(st.bottom())}, withAlpha(colour, 18));
  }
  if (isWarped) paintStretch(ctx);
  // The sample's transients in view, a column each. ZW.8b: one line for it and a grid line beside it.
  onsetX_.clear();
  if (const SampleAnalysisResult* an = v_.ctx_.sampleAnalysis().get(c.sample); an && an->transients) {
    const std::span<const double> onsets = onsetsIn(an->transients->onsets, wx0, wx1);
    onsetsSeen_ = static_cast<uint32_t>(onsets.size());
    for (const double f : onsets)
      if (const float x = std::round(xOf(f)); x >= wx0 && x < wx1 && (onsetX_.empty() || x != onsetX_.back())) onsetX_.push_back(x);
    if (!onsetX_.empty() && onsetX_.back() < onsetX_.front()) std::reverse(onsetX_.begin(), onsetX_.end());  // (a reversed clip's tile)
  }
  onsetInk_.assign(onsetX_.size(), withAlpha(th->face.handle, 26));
  const HitLines hits{onsetX_, onsetInk_, bg, wy0, static_cast<float>(ctx.scale.px(2.0f))};
  // Warped: the content's beat grid (bars brighter), where beats are at least 6 px apart. ZW.7: a tile has the song's.
  if (tile_) {
    v_.paintGroupGrid(ctx, r, hits);
  } else if (isWarped) {
    double a0 = 0, a1 = 1;
    axis(a0, a1);
    if (a1 < a0) std::swap(a0, a1);
    const double pxPerTick = static_cast<double>(w.w) / (a1 - a0);
    Ticks step = kPpq;
    while (static_cast<double>(step) * pxPerTick < 6.0 && step < (Ticks{1} << 40)) step *= 2;
    for (Ticks t = static_cast<Ticks>(std::ceil(a0 / static_cast<double>(step))) * step; static_cast<double>(t) <= a1; t += step) {
      const float x = std::round(xOfContent(static_cast<double>(t)));
      if (x < wx0 || x >= wx1) continue;
      const bool bar = t % kTicksPerWhole == 0;
      const Rgba line = bar ? withAlpha(th->face.tick, 110) : withAlpha(th->face.tick, 45);
      if (!hits.take(x, line)) dl.addRectFilled({x, wy0, x + 1.0f, wy1}, line);
    }
    // ZW.8b: fainter, wherever else a dragged marker stops: the other lines of its grid (before tick 0: mirrored), thinned out as the
    // lanes thin theirs where they are less than 4 px apart; those in the columns painted.
    if (Grid g = contentGrid(*v_.snap_); g.enabled()) {
      const double zoom = pxPerTick / static_cast<double>(ctx.scale.factor);
      if (const TickRange cell = g.cellAt(0); static_cast<double>(cell.end - cell.start) * zoom < 4.0) g = Grid::adaptive(6.0, v_.snap_->timeline->sigMap, zoom);
      const auto faint = [&](Ticks t) {
        const float x = std::round(xOfContent(static_cast<double>(t)));
        const Rgba line = withAlpha(th->face.tick, 22);
        if (t % step != 0 && x >= wx0 && x < wx1 && !hits.take(x, line)) dl.addRectFilled({x, wy0, x + 1.0f, wy1}, line);
      };
      const IRect seen = intersect(w, ctx.clip);
      const auto more = static_cast<int32_t>(hits.reach) + 1;  // (and those within reach of a hit there)
      const auto lo = static_cast<Ticks>(std::floor(contentAtX(static_cast<float>(seen.x - more)))), hi = static_cast<Ticks>(std::ceil(contentAtX(static_cast<float>(seen.right() + more)))) + 1;
      if (lo < 0)
        for (const GridLine& l : g.lines(std::max<Ticks>(1, -hi), 1 - lo)) faint(-l.tick);
      if (hi > 0)
        for (const GridLine& l : g.lines(std::max<Ticks>(0, lo), hi)) faint(l.tick);
    }
  }
  // The transients: faint lines, a tick at the strip's foot.
  const Rgba tick = withAlpha(th->face.handle, 70);
  for (size_t i = 0; i < onsetX_.size(); ++i) {
    const float x = onsetX_[i];
    dl.addRectFilled({x, wy0, x + 1.0f, wy1}, onsetInk_[i]);
    if (st.h > 0) dl.addRectFilled({x, static_cast<float>(st.bottom() - st.h / 3), x + 1.0f, static_cast<float>(st.bottom())}, tick);
  }
  paintWaveform(ctx, xa, xb, colour);
  paintFades(ctx, fxa, fxb);
  paintTimeline(ctx);
  // Region edges.
  if (xb > xa) {
    const Rgba edge = withAlpha(th->face.handle, 110);
    dl.addRectFilled({xa, wy0, xa + 1.0f, wy1}, edge);
    dl.addRectFilled({xb - 1.0f, wy0, xb, wy1}, edge);
  }
  // ZW.1: a highlighted part: the rest of the display under a veil (the edits are the whole clip's all the same).
  if (const auto hx = highlightX()) {
    const float ha = std::clamp(std::round(hx->first), wx0, wx1), hb = std::clamp(std::round(hx->second), wx0, wx1);
    const float top = static_cast<float>(st.y);
    const Rgba veil = withAlpha(bg, 165), line = withAlpha(th->text.primary, 130);
    if (ha > wx0) {
      dl.addRectFilled({wx0, top, ha, wy1}, veil);
      dl.addRectFilled({ha - 1.0f, top, ha, wy1}, line);
    }
    if (hb < wx1) {
      dl.addRectFilled({hb, top, wx1, wy1}, veil);
      dl.addRectFilled({hb, top, hb + 1.0f, wy1}, line);
    }
  }
  // Warped: the loop brace in the loop strip (lit when on), its ends as grips.
  if (isWarped && !tile_) {
    const float la = std::clamp(std::round(xOfContent(static_cast<double>(c.loop.start))), wx0 - 64.0f, wx1 + 64.0f);
    const float lb = std::clamp(std::round(xOfContent(static_cast<double>(c.loop.end))), wx0 - 64.0f, wx1 + 64.0f);
    const Rgba braceCol = c.loop.enabled ? th->face.value : th->face.tick;
    const float by0 = static_cast<float>(u.y) + static_cast<float>(ctx.scale.px(4.0f)), by1 = static_cast<float>(u.bottom()) - static_cast<float>(ctx.scale.px(4.0f));
    if (lb > la) {
      dl.addRoundedRectFilled({la, by0, lb, by1}, ctx.scale.exact(2.0f), withAlpha(braceCol, c.loop.enabled ? 150 : 90));
      const float gw = std::max(2.0f, ctx.scale.exact(2.0f));
      dl.addRectFilled({la, static_cast<float>(u.y + 1), la + gw, static_cast<float>(u.bottom() - 1)}, braceCol);
      dl.addRectFilled({lb - gw, static_cast<float>(u.y + 1), lb, static_cast<float>(u.bottom() - 1)}, braceCol);
    }
  }
  // The clip gain as a readout.
  if (c.gainDb != 0.0f && font != kNoFont && !tile_) {
    const std::string g = (c.gainDb > 0.0f ? "Gain +" : "Gain ") + clip_edits::formatGain(c.gainDb);  // (the knob's number)
    paint::text(ctx, font, {w.x, w.y + ctx.scale.px(4.0f), w.w, ctx.scale.px(16.0f)}, g, th->text.secondary, TextAlign::Right,
                ctx.scale.px(8.0f), ctx.scale.px(8.0f));
  }
  // ZW.4: the playhead, and the insert marker where it is elsewhere.
  {
    const float lw = static_cast<float>(std::max(1, ctx.scale.px(1.0f))), top = static_cast<float>(tl.y);
    auto line = [&](std::optional<Ticks> t, Rgba col) {
      if (!t) return;
      if (const float x = std::round(xOfSong(*t)); x > wx0 - lw && x < wx1) dl.addRectFilled({x, top, x + lw, wy1}, col);
    };
    if (insert_ != playhead_) line(insert_, withAlpha(th->arrangement.playhead, 110));
    line(playhead_, th->arrangement.playhead);
  }
  // Warp markers: a tag with a point in the strip (Live's yellow), a line over the waveform; the selected one light.
  if (isWarped && st.h > 0) {
    const Rgba pin = th->accent.primary;
    const float hw = std::max(3.0f, ctx.scale.exact(4.5f));
    const float sy0 = static_cast<float>(st.y) + 2.0f, sy1 = static_cast<float>(st.bottom());
    const float neck = sy1 - std::max(3.0f, ctx.scale.exact(4.5f));
    for (size_t i = 0; i < c.markers.size(); ++i) {
      const float x = std::round(warpMarkerX(i));
      if (x < wx0 - hw || x > wx1 + hw) continue;
      const bool sel = static_cast<int32_t>(i) == selected();
      const Rgba body = sel ? th->face.handle : pin;
      dl.addRectFilled({x, wy0, x + 1.0f, wy1}, withAlpha(body, sel ? 230 : 150));
      dl.addRoundedRectFilled({x - hw + 0.5f, sy0, x + hw + 0.5f, neck}, ctx.scale.exact(2.0f), body);
      dl.addTriangleFilled({x - hw + 0.5f, neck - 0.5f}, {x + hw + 0.5f, neck - 0.5f}, {x + 0.5f, sy1}, body);
      dl.addRectFilled({x, sy0 + 2.0f, x + 1.0f, neck - 1.0f}, withAlpha(th->face.body, 120));  // a grip line
    }
    if (ghost_ >= 0.0) {  // ZW.4: the marker a drag here makes
      const float x = std::round(xOf(ghost_));
      const Rgba body = withAlpha(pin, 120);
      dl.addRectFilled({x, wy0, x + 1.0f, wy1}, withAlpha(pin, 70));
      dl.addRoundedRectFilled({x - hw + 0.5f, sy0, x + hw + 0.5f, neck}, ctx.scale.exact(2.0f), body);
      dl.addTriangleFilled({x - hw + 0.5f, neck}, {x + hw + 0.5f, neck}, {x + 0.5f, sy1}, body);
    }
  }
  if (tile_) return;
  // The start marker (M5 review UI 2): a flag in the accent colour filling the loop strip, and a 2-px line down.
  const float mx = std::clamp(std::round(startX()), wx0 - 4096.0f, wx1 + 4096.0f);
  const float fh = static_cast<float>(u.h);
  const float sz = std::max(static_cast<float>(ctx.scale.px(9.0f)), fh * 0.75f);
  const float lw = static_cast<float>(std::max(2, ctx.scale.px(2.0f)));
  const Rgba flag = th->accent.primary;
  dl.addTriangleFilled({mx, static_cast<float>(u.y)}, {mx + sz, static_cast<float>(u.y) + 0.5f * fh}, {mx, static_cast<float>(u.bottom())}, flag);
  dl.addRectFilled({mx, static_cast<float>(u.y), mx + lw, wy1}, flag);
}

bool SampleDisplay::onKey(const KeyEvent& e) {
  if (!e.down) return false;
  if ((e.key == key::kDelete || e.key == key::kBackspace) && drag_ == Drag::None && selected() >= 0) {
    const auto i = static_cast<size_t>(selected());
    selected_ = -1;
    (void)v_.removeWarpMarker(i);
    return true;
  }
  return drag_ == Drag::None && !tile_ && forwardKey(e);  // (a tile's: GroupDisplay::onKey)
}

// ZW.4: the clip's keys in the arrangement, which has this clip and the place picked here selected.
bool SampleDisplay::forwardKey(const KeyEvent& e) {
  if (e.repeat || (e.mods & mod::kChordMask) != mod::kCtrl) return false;
  const char* id = nullptr;
  switch (e.key) {
    case 'e': id = "arrangement.split"; break;
    case 'j': id = "arrangement.consolidate"; break;
    case 'l': id = "arrangement.loopSelection"; break;
    case 'd': id = "arrangement.duplicate"; break;
    case 'c': id = "arrangement.copy"; break;
    case 'x': id = "arrangement.cut"; break;
    case 'v': id = "arrangement.paste"; break;
    default: return false;
  }
  const ActionRegistry& a = v_.ctx_.actions();
  const ActionIndex i = a.find(id);
  if (i == kNoAction || !a.enabled(i)) return false;
  if (e.key == 'e' && v_.stacked_ && clip_) return v_.cutAtInsert(i);
  (void)a.invoke(i);
  return true;
}

void SampleDisplay::pick(TickRange r) {
  v_.picking_ = true;
  (void)v_.ctx_.pickClipTime(ref_, r, v_.group_);
  v_.picking_ = false;
}

// ZW.4: a marker at each end of what the clip plays where no other marker lies on that side of `content` (they change
// nothing by themselves): moving the one at `content` then stretches the audio between, and leaves the rest.
void SampleDisplay::pinAround(double content) {
  double lo = 0.0, hi = 0.0;
  if (!playedRange(lo, hi)) return;
  for (const double end : {lo, hi}) {
    const std::vector<doc::WarpMarker>& m = clip_->markers;
    const bool left = end == lo;
    if (left ? !(end < content) || (!m.empty() && static_cast<double>(m.front().content) < content)
             : !(end > content) || (!m.empty() && static_cast<double>(m.back().content) > content))
      continue;
    if (const double f = frameOf(end); f < 0.0 || f > frames()) continue;
    if (const doc::ops::EditResult e = doc::ops::addWarpMarker(*v_.ctx_.doc(), ref_, static_cast<Ticks>(std::llround(end))); e)
      (void)v_.dispatch(e, "Move Warp Marker");
  }
}

void SampleDisplay::doubleClick(Vec2 p) {
  if (p.y < static_cast<float>(ruler().bottom())) return;
  if (!warped()) {
    if (clip_ && sample()) v_.ctx_.setStatus("Warp markers need Warp on");
    return;
  }
  if (const int32_t m = markerNear(p.x); m >= 0) {  // on a marker: remove it (Live)
    selected_ = -1;
    (void)v_.removeWarpMarker(static_cast<size_t>(m));
    return;
  }
  // At a transient within reach, else where clicked.
  double content = contentAtX(p.x);
  if (const double f = transientNear(p.x, ghostAt(p) >= 0.0 ? 2.0f : 1.0f); f >= 0.0) content = contentOf(f);
  const auto t = static_cast<Ticks>(std::llround(content));
  if (v_.dispatch(doc::ops::addWarpMarker(*v_.ctx_.doc(), ref_, t), "Add Warp Marker") && clip_) {
    for (size_t i = 0; i < clip_->markers.size(); ++i)
      if (clip_->markers[i].content == t) selected_ = static_cast<int32_t>(i);
  }
  markDirty();
}

bool SampleDisplay::onPointer(const PointerEvent& e) {
  switch (e.type) {
    case PointerType::Down: {
      if (tile_ && (e.button == PointerButton::Left || e.button == PointerButton::Right)) v_.activate(ref_);  // ZW.5: the clip pressed is the one edited
      if (e.button == PointerButton::Right) {
        if (e.pos.y >= static_cast<float>(ruler().bottom())) (void)openMenu(e.pos);
        return true;
      }
      if (e.button != PointerButton::Left) return false;
      if (inTimeline(e.pos) && clip_ && sample()) {  // WF.1: the time ruler is the view's (scroll, zoom, fit)
        if (e.clickCount >= 2) {  // ZW.4 (ticket 2026-12-23_18-18-29): warped, a marker, as anywhere else over the audio
          if (warped()) doubleClick(e.pos);
          else resetView();
          markDirty();
          return true;
        }
        drag_ = Drag::View;
        pressPos_ = e.pos;
        pressZ0_ = z0_;
        pressZ1_ = z1_;
        return true;
      }
      const Hit h = hit(e.pos);
      // BR25.D: Ctrl + Shift on the waveform, as on the clip in the arrangement: a drag slides the audio under the clip (a warp
      // marker keeps its own Ctrl-drag). Several in a row are no double click. Without a drag it is the click it was.
      if ((e.mods & mod::kCtrl) != 0 && (e.mods & mod::kShift) != 0 && clip_ && sample() && e.pos.y >= static_cast<float>(wave().y) &&
          (h.drag == Drag::None || h.drag == Drag::Marker)) {
        drag_ = Drag::Slide;
        selecting_ = gestureOpen_ = false;
        pressX_ = e.pos.x;
        pressClip_ = clip_;
        pressDoc_ = v_.ctx_.doc();
        pressZ0_ = z0_;
        pressZ1_ = z1_;
        slideDt_ = 0;
        double a0 = 0.0, a1 = 1.0;
        if (warped()) axis(a0, a1);
        else frameAxis(a0, a1);
        axis0_ = a0;  // (not frozen_: the view goes with the audio)
        axis1_ = a1;
        const double w = std::max(1, wave().w);
        slidePerPx_ = tile_ ? static_cast<double>(tile_->song1 - tile_->song0) / w : (a1 - a0) / w;
        lastDrag_ = e;
        markDirty();
        return true;
      }
      if (e.clickCount >= 2) {
        doubleClick(e.pos);
        return true;
      }
      if (h.drag == Drag::None) {
        if (selected_ >= 0) {
          selected_ = -1;
          markDirty();
        }
        // ZW.4: a pale marker is dragged into a real one; else the press picks the place (a drag from it: time). In the
        // strip it waits for the release, so that a drag there warps without moving the playhead.
        ghost_ = ghostAt(e.pos);
        if (ghost_ < 0.0) {
          if (!clip_ || !sample() || e.pos.y < static_cast<float>(timeline().bottom())) return true;
          const std::optional<Ticks> t = pickAt(e.pos.x, e.mods, false);
          if (!t) return true;
          selectFrom_ = *t;
          pick({*t, *t});
          if (!clip_) return true;
        }
        drag_ = ghost_ >= 0.0 ? Drag::WarpNew : Drag::Select;
        selecting_ = gestureOpen_ = false;
        pressX_ = e.pos.x;
        pressClip_ = clip_;
        lastDrag_ = e;
        edgeAt_ = -1.0;
        return true;
      }
      drag_ = h.drag;
      marker_ = h.marker;
      if (drag_ == Drag::WarpMove) {
        selected_ = marker_;
        if ((e.mods & mod::kCtrl) != 0) drag_ = Drag::WarpSlide;
      }
      pressX_ = e.pos.x;
      pressClip_ = clip_;
      frozen_ = false;
      axis(axis0_, axis1_);
      frozen_ = true;  // the axis stays as pressed until the drag ends
      pressContent_ = contentAtX(pressX_);
      pressFrame_ = frameAt(pressX_);
      lastDrag_ = e;
      edgeAt_ = -1.0;
      gestureOpen_ = false;
      markDirty();
      return true;
    }
    case PointerType::Wheel: return wheel(e);
    case PointerType::Move:
      if (drag_ == Drag::View) {  // sideways scrolls, up / down zooms about the press (down: in)
        const IRect w = wave();
        const double span0 = pressZ1_ - pressZ0_;
        const double us = tree() ? static_cast<double>(tree()->uiScale().factor) : 1.0;
        const double span = span0 * std::exp(-static_cast<double>(e.pos.y - pressPos_.y) / (90.0 * std::max(0.1, us)));
        const double frac = (static_cast<double>(pressPos_.x) - w.x) / std::max(1, w.w);
        const double anchor = pressZ0_ + frac * span0;
        setZoom(0.0, span);  // (clamps the span)
        const double got = z1_ - z0_;
        setZoom(anchor - (frac + static_cast<double>(e.pos.x - pressPos_.x) / std::max(1, w.w)) * got, got);
        return true;
      }
      if (drag_ == Drag::None) setGhost(ghostAt(e.pos));
      if (drag_ != Drag::None) {
        lastDrag_ = e;
        dragTo(e);
        if (edgeScrolling()) requestFrame();  // (the view follows from the next frame on: onFrame)
      }
      return drag_ != Drag::None;
    case PointerType::Up:
      if (drag_ == Drag::None) return e.button == PointerButton::Right;
      if (drag_ == Drag::WarpNew)  // not dragged: a click on a transient
        if (const std::optional<Ticks> t = pickAt(xOf(ghost_), e.mods & ~mod::kShift, false)) pick({*t, *t});
      if (drag_ == Drag::Slide && !selecting_ && clip_) {  // not dragged: a click, exactly there (Shift)
        selected_ = -1;
        if (const std::optional<Ticks> t = pickAt(pressX_, mod::kShift, false)) pick({*t, *t});
      }
      if (drag_ == Drag::Slide && slideDt_ == 0) return cancel();  // there and back: no step
      drag_ = Drag::None;
      frozen_ = selecting_ = false;
      pressDoc_.reset();
      if (gestureOpen_ && v_.ctx_.store().inGesture()) (void)v_.ctx_.store().commitGesture();
      gestureOpen_ = false;
      markDirty();
      return true;
    default: return false;
  }
}

// WF.1: the wheel — zoom about the pointer (Ctrl too); Shift or a sideways wheel scrolls; Alt passes it on.
bool SampleDisplay::wheel(const PointerEvent& e) {
  if (!clip_ || !sample() || (e.mods & mod::kAlt) != 0 || drag_ != Drag::None) return false;
  if (tile_) return v_.wheelGroup(e);
  const IRect w = wave();
  if (w.w <= 0) return false;
  const double span = z1_ - z0_;
  if ((e.mods & mod::kShift) != 0 || e.wheel.x != 0.0f) {
    const double notches = e.wheel.x != 0.0f ? e.wheel.x : -e.wheel.y;  // Shift + wheel up = left (ScrollView's rule)
    setZoom(z0_ + notches * span * 0.125, span);
    return true;
  }
  if (e.wheel.y == 0.0f) return false;
  const double frac = std::clamp((static_cast<double>(e.pos.x) - w.x) / w.w, 0.0, 1.0);
  const double anchor = z0_ + frac * span;
  setZoom(0.0, span * std::pow(0.8, static_cast<double>(e.wheel.y)));  // (clamps the span)
  const double got = z1_ - z0_;
  setZoom(anchor - frac * got, got);
  return true;
}

// The view moves toward the side the pointer is past: by how far past, at most a tenth of the view per 1 / 60 s.
void SampleDisplay::edgeStep(double now) {
  const IRect w = wave();
  if (w.w <= 0) return;
  const double dt = edgeAt_ < 0.0 ? 1.0 / 60.0 : std::clamp(now - edgeAt_, 0.0, 0.05);
  edgeAt_ = now;
  const float x = lastDrag_.pos.x;
  const double over = x < static_cast<float>(w.x) ? static_cast<double>(x) - w.x : static_cast<double>(x) - w.right();
  const double span = z1_ - z0_;
  setZoom(z0_ + std::clamp(over / w.w, -0.1, 0.1) * span * dt * 60.0, span);
}

// BR25.D (ticket 2026-12-23_23-33-20): the audio goes with the hand under a clip that stays, by grid steps of the song (Alt too:
// off the grid), as far as the file goes, live and heard. The view goes with it where it is zoomed in, so what the clip plays
// stays in place and the waveform moves; with the whole file in view what it plays moves the other way.
void SampleDisplay::slideTo(const PointerEvent& e) {
  if (!pressDoc_ || !clip_) return;
  const doc::AudioClip& c0 = *pressClip_;
  const double dx = static_cast<double>(e.pos.x) - pressX_;
  if (!selecting_ && std::abs(dx) < 0.6 * grab()) return;
  // Song ticks under the hand's way: a tile's axis is the song; on the file's a reversed clip runs the other way.
  const TempoMap& tm = pressDoc_->timeline->tempoMap;
  double way = dx * slidePerPx_;
  if (!tile_ && !doc::isWarped(c0.warp)) {
    const double sec = std::abs(way) / std::max(1e-9, rate() * speedRatio());
    way = std::copysign(tm.secondsToTicks(tm.ticksToSeconds(c0.start) + sec) - static_cast<double>(c0.start), way);
  }
  if (!tile_ && c0.reverse) way = -way;
  const auto raw = static_cast<Ticks>(std::llround(std::clamp(way, -1e15, 1e15)));
  const double scale = tree() ? static_cast<double>(tree()->scale()) : 1.0;
  const Grid g(v_.ctx_.grid(), pressDoc_->timeline->sigMap, raw != 0 ? std::abs(dx / static_cast<double>(raw)) / scale : 0.0);
  const Ticks want = g.snapping() && (e.mods & mod::kAlt) == 0 ? g.snapDelta(c0.start, raw) : raw;
  if (!selecting_) {  // its first step
    if (want == 0) return;
    if (const doc::Track* t = doc::findTrackPtr(*pressDoc_, ref_.track); t != nullptr && t->frozen) {  // FZ.3
      v_.ctx_.refuseFrozen(ref_.track);
      (void)cancel();
      return;
    }
    selecting_ = true;
    slideRoom_ = doc::ops::clipSlideRange(*pressDoc_, ref_);
    if (slideRoom_.lo == 0 && slideRoom_.hi == 0) {
      v_.ctx_.setStatus("The clip plays all of its file: there is nothing to slide in");
    } else {
      if (const Status st = v_.ctx_.store().beginGesture("Slide Clip Content"); !st) v_.ctx_.setStatus("Slide: " + st.error().message);
      gestureOpen_ = true;
    }
  }
  const Ticks dt = std::clamp(want, slideRoom_.lo, slideRoom_.hi);
  if (dt == slideDt_) return;
  slideDt_ = dt;
  (void)v_.dispatch(doc::ops::slideClipContents(*v_.ctx_.doc(), std::span<const doc::ClipRef>(&ref_, 1), dt, pressDoc_.get()), "Slide");
  if (tile_ || !clip_ || contentLooped(doc::contentLoop(c0))) return;  // (a loop goes round: its brace stays in view)
  double f0 = 0.0, f1 = frames();
  if (warped()) fullAxis(f0, f1);
  if (!(f1 > f0)) return;
  const double by = warped() ? static_cast<double>(clip_->contentStart - c0.contentStart) : clip_->contentStartFrame - c0.contentStartFrame;
  // From the axis at the press: a warped clip that reaches past its file has another one with every step.
  setZoom((axis0_ + by - f0) / (f1 - f0), (axis1_ - axis0_) / (f1 - f0));
}

void SampleDisplay::dragTo(const PointerEvent& e) {
  if (!pressClip_ || !v_.snap_) return;
  if (drag_ == Drag::Slide) return slideTo(e);
  const doc::AudioClip& c0 = *pressClip_;
  const doc::SampleRef* s = sample();
  if (!s) return;
  // A click with a shaking hand is a click: a warp marker, the start marker or the loop off the grid would jump to it.
  if (!begun() && std::abs(e.pos.x - pressX_) < 0.6f * grab()) return;
  if (drag_ == Drag::Select) {  // ZW.4: time, from the place pressed
    selecting_ = true;
    const std::optional<Ticks> t = pickAt(e.pos.x, e.mods, true);
    if (!t) return;
    const TickRange r{std::min(selectFrom_, *t), std::max(selectFrom_, *t)};
    if (v_.highlight_ && *v_.highlight_ == r) return;
    pick(r);
    return;
  }
  const bool made = drag_ == Drag::WarpNew;
  if (!gestureOpen_) {  // the first move opens the gesture: a click alone records nothing
    const char* label = drag_ == Drag::Marker      ? "Clip Start"
                        : drag_ == Drag::WarpMove || made ? "Move Warp Marker"
                        : drag_ == Drag::WarpSlide ? "Slide Warp Marker"
                                                   : "Clip Loop";
    if (const Status st = v_.ctx_.store().beginGesture(label); !st) v_.ctx_.setStatus(std::string(label) + ": " + st.error().message);  // SW-A-03
    gestureOpen_ = true;
    // ZW.4: a marker made by its drag, and a clip's only marker: the ends of the part it plays are held.
    if (made || (drag_ == Drag::WarpMove && c0.markers.size() == 1)) {
      const auto at = made ? static_cast<Ticks>(std::llround(contentOf(ghost_))) : c0.markers.front().content;
      frozen_ = false;
      axis(axis0_, axis1_);
      frozen_ = true;
      pinAround(static_cast<double>(at));
      if (made) (void)v_.dispatch(doc::ops::addWarpMarker(*v_.ctx_.doc(), ref_, at), "Move Warp Marker");
      marker_ = -1;
      for (size_t i = 0; clip_ && i < clip_->markers.size(); ++i)
        if (clip_->markers[i].content == at) marker_ = static_cast<int32_t>(i);
      if (marker_ < 0) return void(cancel());
      if (made) pressContent_ = contentAtX(pressX_);
      ghost_ = -1.0;
      selected_ = marker_;
      drag_ = Drag::WarpMove;
      pressClip_ = clip_;
      return dragTo(e);
    }
  }
  // SW.7 (SW-A-12): the user's grid (adaptive at this view's zoom), on the clip's content ticks; Shift held
  // (mod::kSnapFree) = off it, as in every time view.
  const doc::Snapshot snap = v_.ctx_.doc();
  const Grid g = contentGrid(*snap);
  const bool free = mod::snapFree(e.mods) || !g.snapping();
  auto snapTicks = [&](double t) {
    const auto v = static_cast<Ticks>(std::llround(t));
    if (free) return v;
    return v >= 0 ? g.snap(v) : -g.snap(-v);  // (content before the clip's origin: mirrored, as the grid starts at 0)
  };
  const double r = rate();
  const double dContent = contentAtX(e.pos.x) - pressContent_;  // warped: ticks the pointer moved (WF.2: from the press's content)
  if (drag_ == Drag::WarpMove || drag_ == Drag::WarpSlide) {
    if (marker_ < 0 || static_cast<size_t>(marker_) >= c0.markers.size()) return;
    const doc::WarpMarker m0 = c0.markers[static_cast<size_t>(marker_)];
    if (drag_ == Drag::WarpMove) {
      const Ticks t = snapTicks(static_cast<double>(m0.content) + dContent);
      if (clip_ && static_cast<size_t>(marker_) < clip_->markers.size() && clip_->markers[static_cast<size_t>(marker_)].content == t) return;
      (void)v_.dispatch(doc::ops::moveWarpMarker(*snap, ref_, static_cast<size_t>(marker_), t), "Move Warp Marker");
    } else {
      // The source frame under the pointer follows it: the marker reads earlier source as the pointer moves right.
      const double df = doc::warpFrameAt(c0, r, contentAtX(e.pos.x)) - doc::warpFrameAt(c0, r, pressContent_);
      (void)v_.dispatch(doc::ops::slideWarpMarker(*snap, ref_, static_cast<size_t>(marker_), m0.sourceFrame - df),
                        "Slide Warp Marker");
    }
    return;
  }
  if (drag_ == Drag::Marker) {
    doc::AudioClip n = *clip_;
    if (c0.warp == doc::AudioWarp::Off) {
      const double df = frameAt(e.pos.x) - pressFrame_;
      const double span = c0.seconds * s->rate * speedRatio();
      n.contentStartFrame = std::clamp(c0.contentStartFrame + df, 0.0, std::max(0.0, static_cast<double>(s->frames) - span));
      if (n.contentStartFrame == clip_->contentStartFrame) return;
    } else {
      const auto fileTicks = static_cast<Ticks>(std::floor(doc::warpContentAt(c0, r, static_cast<double>(s->frames))));
      const auto firstTick = static_cast<Ticks>(std::ceil(doc::warpContentAt(c0, r, 0.0)));
      n.contentStart = std::clamp<Ticks>(snapTicks(static_cast<double>(c0.contentStart) + dContent), std::min<Ticks>(0, firstTick),
                                         std::max<Ticks>(firstTick, fileTicks - 1));
      if (n.contentStart == clip_->contentStart) return;
    }
    doc::Batch b;
    b.label = "Clip Start";
    b.commands.push_back(doc::SetAudioClip{ref_, std::make_shared<const doc::AudioClip>(std::move(n))});
    if (Status st = v_.ctx_.store().dispatch(doc::Command(std::move(b))); !st) v_.ctx_.setStatus("Clip Start: " + st.error().message);
    return;
  }
  const auto dt = static_cast<Ticks>(std::llround(dContent));
  doc::ClipLoop loop = c0.loop;
  // A snapped loop is at least one grid cell long (the cell at its start).
  const TickRange cell = g.cellAt(std::max<Ticks>(0, c0.loop.start));
  const Ticks minLen = free ? 1 : std::max<Ticks>(1, cell.end - cell.start);
  // L12: bounds ordered (a Shift-made loop can be shorter than minLen), and nothing past the file's end.
  const auto fileTicks = std::max<Ticks>(minLen, static_cast<Ticks>(std::floor(doc::warpContentAt(c0, r, static_cast<double>(s->frames)))));
  if (drag_ == Drag::LoopStart) {
    loop.start = std::clamp<Ticks>(snapTicks(static_cast<double>(c0.loop.start + dt)), 0, std::max<Ticks>(0, loop.end - minLen));
  } else if (drag_ == Drag::LoopEnd) {
    loop.end = std::clamp<Ticks>(snapTicks(static_cast<double>(c0.loop.end + dt)), loop.start + minLen,
                                 std::max(fileTicks, loop.start + minLen));
  } else {
    const Ticks len = c0.loop.end - c0.loop.start;
    loop.start = std::clamp<Ticks>(snapTicks(static_cast<double>(c0.loop.start + dt)), 0, std::max<Ticks>(0, fileTicks - len));
    loop.end = loop.start + len;
  }
  if (loop == clip_->loop) return;
  (void)v_.dispatch(doc::ops::setAudioClipLoop(*snap, ref_, loop), "Clip Loop");
}

Menu* SampleDisplay::openMenu(Vec2 at) {
  if (!clip_ || !sample()) return nullptr;
  const int32_t m = markerNear(at.x);
  const Ticks here = m >= 0 ? clip_->markers[static_cast<size_t>(m)].content
                            : static_cast<Ticks>(std::llround(warped() ? contentAtX(at.x) : 0.0));
  std::vector<MenuItem> items;
  MenuItem from = MenuItem::item("Warp From Here", [this, here] { (void)v_.warpFromHere(here); });
  from.enabled = warped();
  items.push_back(std::move(from));
  double a = 0, b = 0;
  {  // the region "Warp as Loop" uses, in seconds of source
    const doc::AudioClip& c = *clip_;
    if (warped()) {
      const bool looped = c.loop.enabled && c.loop.end > c.loop.start;
      a = frameOf(static_cast<double>(looped ? c.loop.start : c.contentStart));
      b = frameOf(static_cast<double>(looped ? c.loop.end : c.contentStart + c.length));
    } else {
      a = c.contentStartFrame;
      b = a + c.seconds * rate() * speedRatio();
    }
  }
  const int32_t bars = loopBarsFor((b - a) / rate(), v_.detectedBpm(), v_.beatsPerBarAtClip());
  items.push_back(MenuItem::item("Warp as " + std::to_string(bars) + "-Bar Loop", [this] { (void)v_.warpAsLoop(); }));
  items.push_back(MenuItem::sep());
  items.push_back(MenuItem::item("Quantize", [this] { v_.quantize(false); }, "Ctrl+U"));  // QZ.1
  items.push_back(MenuItem::item("Quantize Settings\xE2\x80\xA6", [this] { v_.quantize(true); }, "Ctrl+Shift+U"));
  items.push_back(MenuItem::sep());
  if (tile_) {
    items.push_back(MenuItem::item("Open This Clip Alone", [this] { v_.openAlone(ref_); }));
  } else {
    items.push_back(MenuItem::item("Show Whole Sample", [this] { resetView(), markDirty(); }));
    items.push_back(MenuItem::item("Show What Plays", [this] { fit(); }));
  }
  items.push_back(gridSubmenu(v_.ctx_));  // GZ.1
  if (m >= 0) {
    items.push_back(MenuItem::sep());
    items.push_back(MenuItem::item("Delete Warp Marker", [this, m] { (void)v_.removeWarpMarker(static_cast<size_t>(m)); }, "Delete"));
  }
  return openContextMenu(*this, at, std::move(items));
}

}  // namespace audio_clip

// ---- the transpose knob ----------------------------------------------------------------------------------------------

namespace audio_clip {

// AC.look: the transpose "wheel" (see the header): a ClipKnob whose value is the resolved cents; every change goes
// through `pending`, the exact doc::AudioTranspose the view's onChange stores.
class TransposeKnob final : public ClipKnob {
public:
  TransposeKnob(AudioClipView& v, ValueSpec spec) : ClipKnob("transpose", "Transpose", std::move(spec)), v_(v) {}
  doc::AudioTranspose pending;

  bool onPointer(const PointerEvent& e) override {
    switch (e.type) {
      case PointerType::Down:
        if (e.button != PointerButton::Left) return false;
        if (e.clickCount >= 2) {  // SW.7 (SW-A-14): 0, as Delete and every value control's double-click
          dragEnd();
          pending = doc::AudioTranspose{};
          resetToDefault();
          return true;
        }
        if (typingIn()) commitTypeIn();
        if ((e.mods & mod::kCtrl) != 0) {  // SW.7: Ctrl+click (or a digit) types a value
          beginTypeIn();
          return true;
        }
        dragStart(e.pos);
        return true;
      case PointerType::Move: {
        if (!dragging()) return false;
        const double s = tree() ? tree()->scale() : 1.0;
        const double d = static_cast<double>(last_.y - e.pos.y);
        last_ = e.pos;
        const bool fine = (e.mods & mod::kShift) != 0;
        raw_ = std::clamp(raw_ + d * (spec_.max - spec_.min) / (spec_.dragPixels * s) * (fine ? spec_.fineFactor : 1.0), spec_.min, spec_.max);
        if (fine) {  // free cents, to a tenth
          doc::AudioTranspose t;
          t.unit = doc::TransposeUnit::Cents;
          t.cents = std::round(raw_ * 10.0) / 10.0;
          apply(t);
        } else {  // the nearest step of the clip's tuning
          apply(v_.nearestStep(raw_));
        }
        return true;
      }
      case PointerType::Up:
        if (e.button != PointerButton::Left || !dragging()) return false;
        dragEnd();
        return true;
      case PointerType::Wheel: return wheel(e);
      default: return false;
    }
  }

  bool onKey(const KeyEvent& e) override {
    if (typingIn()) {
      if (e.down && (e.key == key::kReturn || e.key == key::kTab)) {
        commitTypeIn();
        return e.key == key::kReturn;  // Tab: focus traversal continues
      }
      return typeInKey(e);  // Esc cancels; the editing keys
    }
    const Mods chord = e.mods & mod::kChordMask;
    if (e.down && (e.key == key::kUp || e.key == key::kDown) && (chord & ~mod::kShift) == 0) {
      if (!enabled()) return false;
      finishWheel();  // a key step is its own gesture
      if (const std::optional<doc::AudioTranspose> t = v_.steppedTranspose(e.key == key::kUp ? 1 : -1, (chord & mod::kShift) != 0)) {
        apply(*t);
        endGesture();
      }
      return true;
    }
    if (e.down && (e.key == key::kDelete || e.key == key::kBackspace) && chord == mod::kNone) {
      pending = doc::AudioTranspose{};
      resetToDefault();
      return true;
    }
    return ClipKnob::onKey(e);  // a digit opens the type-in; Esc cancels a drag
  }

  void onFocusChanged(bool focused) override {
    if (!focused && typingIn()) commitTypeIn();  // focus loss commits
    markDirty();
  }

  void beginTypeIn() {
    if (!enabled()) return;
    finishWheel();
    typing_ = true;
    typeIn_.setText(v_.clip_ ? formatTranspose(v_.clip_->transpose) : std::string());
    typeIn_.selectAll();
    setAcceptsTextInput(true);
    if (tree() && !focused()) tree()->setFocus(this);
    markDirty();
  }

private:
  void apply(const doc::AudioTranspose& t) {
    pending = t;
    userSet(v_.transposeCents(t));
  }
  // The typed text through parseTranspose (the exact unit: "5/4" stays a ratio); one undo step; unparsable: the status
  // line says what parses, nothing changes.
  void commitTypeIn() {
    const std::string text = typeInBuffer().text();
    endTypeIn(false);
    (void)v_.setTranspose(text);
  }
  // The wheel: one step per notch (Shift: an octave), a run of notches one gesture (as ValueControl's wheel).
  bool wheel(const PointerEvent& e) {
    if (!wheelAdjusts() || dragging() || !enabled()) return false;
    if ((e.mods & (mod::kCtrl | mod::kAlt | mod::kSuper)) != 0 || e.wheel.y == 0.0f) return false;
    if (ui::UiTree* t = tree(); t && t->wheelRun() != this) t->finishWheelRun();  // SW-A-03: another run ends first
    if (!wheelTimer_) wheelRaw_ = 0.0;  // a new run: the notch accumulator (trackpads send fractions)
    wheelRaw_ += static_cast<double>(e.wheel.y);
    const auto n = static_cast<int>(std::trunc(wheelRaw_));
    if (n != 0) {
      wheelRaw_ -= n;
      if (const std::optional<doc::AudioTranspose> t = v_.steppedTranspose(n > 0 ? 1 : -1, (e.mods & mod::kShift) != 0, std::abs(n)))
        apply(*t);
    }
    if (wheelTimer_) cancelTimer(wheelTimer_);
    wheelTimer_ = requestTimer(kWheelGestureSeconds);  // ends the run (and its gesture, if one began)
    if (ui::UiTree* t = tree()) t->setWheelRun(this);  // SW-A-03: the next press or key ends it first
    return true;
  }

  AudioClipView& v_;
};

}  // namespace audio_clip

// ---- the view ---------------------------------------------------------------------------------------------------

// ZW.5: the group: the highlighted clips of one track side by side where the song plays them, magnified: a ruler of song time, a
// row of the clips' names, then a tile per unbroken stretch of each (a SampleDisplay: its warp markers, clicks and drags work as
// in the single view). The clip pressed is the active one, which the cards and the tiles edit, the others under a veil;
// none active ("All"): the cards edit every one.
class GroupDisplay final : public Widget {
  using Chip = audio_clip::Chip;
  using SampleDisplay = audio_clip::SampleDisplay;
  using GroupLane = audio_clip::GroupLane;

public:
  static constexpr float kTitles = 18.0f, kAllW = 40.0f;  // logical px
  static constexpr size_t kMaxTiles = 256;
  explicit GroupDisplay(AudioClipView& v)
      : Widget("group"), v_(v), lane_(v.ctx_, *this, [this] { return place(); }, [this](Ticks t) { reveal(t); }) {
    setLayout(LayoutKind::Custom);
    setVisible(false);
    setFocusable(true);  // (the lane's keys)
    all_ = &add<Chip>("all", "All");
    all_->setInfo("All Clips", "The controls edit every clip shown. Click a clip to edit that one alone.");
    all_->onPress = [this] { v_.activate(std::nullopt); };
  }
  InfoText info() const override {
    return {"Clips", "The highlighted piece of the track, magnified. Click a clip to edit it alone (its name again, or All: all "
                     "of them); double-click a name to open that clip by itself. As in the arrangement, drag a name to move the "
                     "clip (Alt: copy it, Shift: off the grid), an end to trim it; Shift- or Ctrl-click names to choose several; "
                     "click between the clips to place the start marker. Ctrl+E cuts where you clicked. The wheel zooms, a "
                     "middle drag scrolls."};
  }
  // The clips, or something in them, changed. ZW.7: while a drag moves or trims them, they are shown as its release would leave
  // them (the arrangement's own edit: what they cover is cut).
  void rebuild() {
    settle();
    step_ = lane_.step();
    const std::optional<GroupLane::Result> r = step_.runs ? lane_.result() : std::nullopt;
    const doc::Project& p = r ? *r->doc : *v_.snap_;
    shown_.clear();
    pieces_.clear();
    const TimeWarp groove = lane_.groove();
    if (const doc::Track* t = doc::findTrackPtr(p, v_.groupTrack_))
      for (const doc::ClipSlot& c : t->clips) {
        if (!c.isAudio() || c.start() >= span_.end || c.end() <= span_.start) continue;
        const Ticks p0 = groove.fwd(c.start()), p1 = std::max(p0 + 1, groove.fwd(c.end()));
        const doc::ClipRef ref{v_.groupTrack_, c.id};
        const bool held = r && std::any_of(r->clips.begin(), r->clips.end(), [&](const doc::ClipRef& d) { return d.clip == c.id; });
        shown_.push_back({ref, c.audio, p0, p1, held || lit(ref)});
        cut(p, groove, shown_.size() - 1);
      }
    while (made_.size() < pieces_.size()) made_.push_back(&add<SampleDisplay>(v_, "tile-" + std::to_string(made_.size() + 1)));
    // BR25.D: a loop slid round is cut into more or fewer pieces: the tile under the hand stays its clip's.
    SampleDisplay* const held = dragged();
    tiles_ = made_;
    if (held != nullptr) {
      const auto at = static_cast<size_t>(std::find(tiles_.begin(), tiles_.end(), held) - tiles_.begin());
      const auto its = [&](size_t i) { return i < pieces_.size() && shown_[pieces_[i].clip].ref.clip == held->clipRef().clip; };
      for (size_t i = 0; !its(at) && i < pieces_.size(); ++i)
        if (its(i)) {
          std::swap(tiles_[at], tiles_[i]);
          break;
        }
    }
    for (size_t i = 0; i < tiles_.size(); ++i) {
      if (i < pieces_.size()) tiles_[i]->setClip(shown_[pieces_[i].clip].ref, shown_[pieces_[i].clip].audio);
      tiles_[i]->setVisible(i < pieces_.size());
    }
    all_->setOn(!v_.active_ && v_.chosen_.empty());
    invalidateArrange();
    markDirty();
  }
  SampleDisplay* dragged() const noexcept {
    for (SampleDisplay* t : tiles_)
      if (t->dragging()) return t;
    return nullptr;
  }
  void addSources(AudioClipView::SampleView& v) const noexcept {
    for (const SampleDisplay* t : tiles_)
      if (t->visible() && t->rect().w > 0) t->addSources(v);
  }
  bool selected(const doc::ClipRef& r) const { return lane_.selected(r.clip); }
  bool allSelected() const {
    return std::all_of(v_.groupClips_.begin(), v_.groupClips_.end(), [this](const doc::ClipRef& r) { return selected(r); });
  }
  double pxPerTick() const noexcept { return rect().w / std::max(1.0, t1_ - t0_); }
  double x(double t) const noexcept { return rect().x + (t - t0_) * pxPerTick(); }
  double tickAt(float px) const noexcept { return t0_ + (static_cast<double>(px) - rect().x) / std::max(1e-12, pxPerTick()); }
  void setView(double t0, double span) {
    const double lo = static_cast<double>(span_.start), hi = static_cast<double>(span_.end);
    span = std::clamp(span, std::min(hi - lo, static_cast<double>(kPpq) / 64.0), hi - lo);
    t0 = std::clamp(t0, lo, hi - span);
    if (t0 == t0_ && t0 + span == t1_) return;
    t0_ = t0;
    t1_ = t0 + span;
    invalidateArrange();
    markDirty();
  }
  void pan(float dx) { setView(t0_ - static_cast<double>(dx) / std::max(1e-12, pxPerTick()), t1_ - t0_); }
  bool wheel(const PointerEvent& e) {
    const double span = t1_ - t0_;
    if ((e.mods & mod::kShift) != 0 || e.wheel.x != 0.0f) {
      setView(t0_ + (e.wheel.x != 0.0f ? e.wheel.x : -e.wheel.y) * span * 0.125, span);
      return true;
    }
    if (e.wheel.y == 0.0f || (e.mods & mod::kAlt) != 0) return false;
    zoomAt(e.pos.x, tickAt(e.pos.x), span * std::pow(0.8, static_cast<double>(e.wheel.y)));
    return true;
  }
  bool panBegin(Vec2) override { return true; }
  void panBy(Vec2 d) override { pan(d.x); }

  void arrange(LayoutPass& pass) override {
    const IRect r = rect();
    const int32_t top = r.y + pass.px(kTimeH) + pass.px(kTitles);
    pass.place(*all_, {r.right() - pass.px(kAllW), r.y, pass.px(kAllW), pass.px(kTimeH)});
    for (size_t i = 0; i < pieces_.size(); ++i) {
      const Piece& p = pieces_[i];
      const double a = std::max(static_cast<double>(p.s0), t0_), b = std::min(static_cast<double>(p.s1), t1_);
      const auto x0 = static_cast<int32_t>(std::lround(x(a))), x1 = static_cast<int32_t>(std::lround(x(b)));
      if (!(b > a) || x1 <= x0) {
        pass.place(*tiles_[i], {r.x, top, 0, 0});
        continue;
      }
      const Shown& c = shown_[p.clip];
      const double k = (p.p1 - p.p0) / static_cast<double>(p.s1 - p.s0);
      const auto s0 = static_cast<Ticks>(std::llround(a)), s1 = std::max(s0 + 1, static_cast<Ticks>(std::llround(b)));
      tiles_[i]->setTile({s0, s1, p.p0 + k * static_cast<double>(s0 - p.s0), p.p0 + k * static_cast<double>(s1 - p.s0), c.p0, c.p1,
                          static_cast<float>(std::round(x(static_cast<double>(c.p0)))), static_cast<float>(std::round(x(static_cast<double>(c.p1)))),
                          static_cast<double>(p.at) + std::abs(k) * static_cast<double>(s0 - p.s0)});
      pass.place(*tiles_[i], {x0, top, x1 - x0, std::max(0, r.bottom() - top)});
    }
  }

  void paintClipGrid(PaintContext& ctx, const IRect& over, const HitLines& hits) const { lane_.paintGrid(ctx, over, &hits); }

  void paint(PaintContext& ctx) override {
    const Theme* th = ctx.res.theme;
    if (!th || !v_.snap_) return;
    DrawList& dl = ctx.dl;
    const IRect lane = laneRect();
    const Rgba bg = th->face.body;
    dl.addRectFilled(lane.toRect(), th->arrangement.lane);
    lane_.paintGrid(ctx, lane, nullptr);
    const FontId font = ctx.res.uiFonts ? ctx.res.uiFonts->small : kNoFont;
    if (ctx.clip.y < lane.y) paintRuler(ctx, *th, font);
    if (font == kNoFont || ctx.clip.y >= lane.y + ctx.scale.px(kTitles)) return;
    // The names, each over its clip.
    const ArrangementView::ClipHover on = lane_.dragging() ? ArrangementView::ClipHover{} : lane_.hovered();
    forShown(ctx.clip, [&](const Shown& c) {
      const IRect t = titleRect(c);
      if (t.w <= 1) return;
      const Rgba fill = c.lit ? hex(c.audio->colour.rgb) : lerp(hex(c.audio->colour.rgb), bg, 0.55f);
      const Rect bar{static_cast<float>(t.x), static_cast<float>(t.y), static_cast<float>(t.right() - 1), static_cast<float>(t.bottom())};
      dl.addRectFilled(bar, fill);
      if (on.zone == 0 && on.clip.clip == c.ref.clip) dl.addRectFilled(bar, withAlpha(th->text.primary, 56));  // (as in the lanes)
      paint::text(ctx, font, {t.x, t.y, t.w - 1, t.h}, c.audio->name, textOn(*th, fill), TextAlign::Left, ctx.scale.px(5.0f), ctx.scale.px(3.0f));
    });
  }

  void paintOver(PaintContext& ctx) override {
    const Theme* th = ctx.res.theme;
    if (!th) return;
    DrawList& dl = ctx.dl;
    const IRect r = rect(), lane = laneRect();
    const Rgba veil = withAlpha(th->face.body, 150);
    const float wide = std::max(1.0f, ctx.scale.exact(1.0f));
    const ArrangementView::ClipHover on = lane_.dragging() ? ArrangementView::ClipHover{} : lane_.hovered();
    forShown(ctx.clip, [&](const Shown& c) {
      const IRect t = titleRect(c);
      if (t.w <= 0) return;
      const Rect body{static_cast<float>(t.x), static_cast<float>(t.bottom()), static_cast<float>(t.right()), static_cast<float>(r.bottom())};
      if (!c.lit) dl.addRectFilled(body, veil);
      dl.addRectFilled({body.x1 - 1.0f, static_cast<float>(t.y), body.x1, body.y1}, th->face.track);  // the cut
      if (c.lit && (v_.active_ || !v_.chosen_.empty()))
        dl.addRectStroke({body.x0, static_cast<float>(t.y), body.x1, body.y1}, withAlpha(th->text.primary, 170), wide);
      if (on.zone != 0 && on.clip.clip == c.ref.clip) {  // the end a drag trims, as in the lanes
        const float w = std::min(static_cast<float>(std::max(2, ctx.scale.px(3.0f))), std::floor(0.5f * (body.x1 - body.x0)));
        const float at = static_cast<float>(std::round(x(static_cast<double>(on.zone < 0 ? c.p0 : c.p1)))) - (on.zone < 0 ? 0.0f : w);
        if (at >= static_cast<float>(r.x) && at < static_cast<float>(r.right())) dl.addRectFilled({at, static_cast<float>(t.y), at + w, body.y1}, th->text.primary);
      }
    });
    if (const std::optional<TickRange> h = highlight(); h && *h != span_) {  // time picked in it: the rest dimmed
      const float top = static_cast<float>(lane.y + ctx.scale.px(kTitles)), y1 = static_cast<float>(r.bottom());
      const auto at = [&](Ticks t) { return std::clamp(static_cast<float>(std::round(x(static_cast<double>(t)))), static_cast<float>(r.x), static_cast<float>(r.right())); };
      const float a = at(h->start), b = at(h->end);
      if (a > static_cast<float>(r.x)) dl.addRectFilled({static_cast<float>(r.x), top, a, y1}, veil);
      if (b < static_cast<float>(r.right())) dl.addRectFilled({b, top, static_cast<float>(r.right()), y1}, veil);
    }
    // ZW.7: the playhead, and the insert marker where it is elsewhere: over the clips and the gaps alike.
    const auto line = [&](std::optional<Ticks> t, Rgba col) {
      if (const std::optional<int32_t> at = lineX(t))
        dl.addRectFilled({static_cast<float>(*at), static_cast<float>(lane.y), static_cast<float>(*at + std::max(1, ctx.scale.px(1.0f))), static_cast<float>(lane.bottom())}, col);
    };
    if (insert_ != playhead_) line(insert_, withAlpha(th->arrangement.playhead, 110));
    line(playhead_, th->arrangement.playhead);
  }
  // Only their columns are repainted.
  void setLines(Ticks playhead, Ticks insert) {
    const auto move = [this](std::optional<Ticks>& at, Ticks to) {
      const std::optional<int32_t> was = lineX(at), now = lineX(to);
      at = to;
      if (was == now) return;
      damageLine(was);
      damageLine(now);
    };
    move(playhead_, playhead);
    move(insert_, insert);
  }

  bool onPointer(const PointerEvent& e) override {
    if (e.type == PointerType::Wheel) return wheel(e);
    if (e.type == PointerType::Down) {
      again_ = false;
      press_ = e.pos;
      if (e.pos.y < static_cast<float>(laneRect().y)) {
        if (e.button != PointerButton::Left) return false;
        ruler_ = true;
        pressTick_ = tickAt(e.pos.x);
        pressSpan_ = t1_ - t0_;
        if (e.clickCount >= 2) setView(static_cast<double>(span_.start), static_cast<double>(span_.end - span_.start));
        return true;
      }
      if (e.button == PointerButton::Left)
        for (const Shown& c : shown_) {
          const IRect t = titleRect(c);
          if (!(e.pos.x >= static_cast<float>(t.x) && e.pos.x < static_cast<float>(t.right()) && e.pos.y < static_cast<float>(t.bottom()))) continue;
          if (e.clickCount >= 2) {
            v_.openAlone(doc::ClipRef(c.ref));
            return true;
          }
          again_ = v_.active_ && c.lit && (e.mods & mod::kChordMask) == mod::kNone;  // a click on the name of the one edited: all again
          break;
        }
      const bool took = lane_.pointer(e);
      if (took) v_.followSelection();
      return took;
    }
    if (e.type == PointerType::Move) {
      if (ruler_) {  // sideways scrolls, up / down zooms (as the single view's ruler)
        const double us = tree() ? static_cast<double>(tree()->uiScale().factor) : 1.0;
        zoomAt(e.pos.x, pressTick_, pressSpan_ * std::exp(-static_cast<double>(e.pos.y - press_.y) / (90.0 * std::max(0.1, us))));
        return true;
      }
      if (!lane_.dragging()) {
        if (!captured()) lane_.hover(e.pos);
        return false;
      }
      if (drag::beyondSlop(e.pos, press_, tree() ? tree()->scale() : 1.0f)) again_ = false;
      (void)lane_.pointer(e);
      dragStepped();
      return true;
    }
    if (e.type == PointerType::Up) {
      if (std::exchange(ruler_, false)) return true;
      const bool ours = lane_.dragging() && lane_.pointer(e);
      dragStepped();
      if (ours) v_.followSelection();
      if (std::exchange(again_, false)) v_.activate(std::nullopt);
      return ours;
    }
    return false;
  }
  void onCaptureLost() override {
    ruler_ = again_ = false;
    if (lane_.abort()) dragStepped();
  }
  void onHoverChanged(bool hovered) override {
    if (!hovered) lane_.clearHover();
  }
  Cursor cursorAt(Vec2 p) const override {
    if (ruler_ || (!lane_.dragging() && p.y < static_cast<float>(laneRect().y))) return Cursor::Inherit;
    return lane_.cursor(p);
  }
  // The lane's keys, whichever clip or gap was clicked (the tiles leave them to it).
  bool onKey(const KeyEvent& e) override {
    if (isModifierKey(e.key)) {
      lane_.modsChanged(drag::modsAfterKey(e));
      dragStepped();
      return false;
    }
    if (!e.down || dragged() != nullptr) return false;
    if (e.key == key::kEscape && lane_.dragging()) {
      if (tree() && tree()->captured()) tree()->releaseCapture();
      (void)lane_.abort();
      again_ = false;
      dragStepped();
      v_.followSelection();
      return true;
    }
    const std::string_view id = lane_.action(e);
    if (id.empty()) return false;
    if (id == "arrangement.selectAll") {
      v_.activate(std::nullopt);
      return true;
    }
    if (id == "arrangement.split") {
      if (e.repeat) return true;
      return lane_.run([this](ActionIndex split) { (void)v_.cutAtInsert(split); }, id);
    }
    if (!lane_.invoke(id, e.repeat)) return false;
    v_.followSelection();
    return true;
  }

private:
  // A clip shown: where the song plays it (its track's groove), and whether the controls edit it (or the hand holds it).
  struct Shown {
    doc::ClipRef ref;
    doc::AudioClipPtr audio;
    Ticks p0 = 0, p1 = 0;
    bool lit = true;
  };
  struct Piece {
    size_t clip = 0;  // in shown_
    Ticks s0 = 0, s1 = 0;
    double p0 = 0.0, p1 = 0.0;
    Ticks at = 0;     // s0 as written (ZW.8)
  };
  // Under the ruler: the names and the clips.
  IRect laneRect() const noexcept {
    const IRect r = rect();
    const int32_t h = std::min(r.h, tree() ? tree()->uiScale().px(kTimeH) : static_cast<int32_t>(kTimeH));
    return {r.x, r.y + h, r.w, r.h - h};
  }
  GroupLane::Place place() const {
    if (!v_.group_ || rect().w <= 0) return {};
    return {v_.groupTrack_, laneRect(), tree() ? tree()->uiScale().px(kTitles) : static_cast<int32_t>(kTitles), t0_, pxPerTick()};
  }
  void reveal(Ticks t) {
    const auto at = static_cast<double>(t);
    if (at < t0_ || at >= t1_) setView(at - 0.25 * (t1_ - t0_), t1_ - t0_);
  }
  // The stretch shown changed: all of it, but one zoomed in stays where it is when it is the same clips, moved.
  void settle() {
    const TickRange span = *v_.group_;
    if (span == span_) return;
    const bool whole = !v_.staying_ || (t0_ <= static_cast<double>(span_.start) && t1_ >= static_cast<double>(span_.end));
    span_ = span;
    const double lo = static_cast<double>(span.start), hi = static_cast<double>(span.end), w = whole ? hi - lo : std::min(hi - lo, t1_ - t0_);
    t0_ = std::clamp(t0_, lo, hi - w);
    t1_ = t0_ + w;
  }
  // After an event of a drag: the clips as it has them now, the time it selects.
  void dragStepped() {
    if (lane_.step() != step_) rebuild();
    if (const std::optional<TickRange> h = highlight(); h != dimmed_) {
      dimmed_ = h;
      markDirty();
    }
  }
  std::optional<TickRange> highlight() const { return lane_.dragging() ? lane_.range() : v_.highlight_; }
  // The view `span` ticks wide with `tick` under px.
  void zoomAt(float px, double tick, double span) {
    const double most = static_cast<double>(span_.end - span_.start);
    span = std::clamp(span, std::min(most, static_cast<double>(kPpq) / 64.0), most);
    setView(tick - (static_cast<double>(px) - rect().x) / std::max(1, rect().w) * span, span);
  }
  bool lit(const doc::ClipRef& r) const noexcept {
    if (v_.active_) return v_.active_->clip == r.clip;
    return v_.chosen_.empty() || std::any_of(v_.chosen_.begin(), v_.chosen_.end(), [&](const doc::ClipRef& c) { return c.clip == r.clip; });
  }
  IRect titleRect(const Shown& c) const noexcept {
    const IRect r = laneRect();
    const double lo = r.x, hi = r.right();
    const auto x0 = static_cast<int32_t>(std::lround(std::clamp(x(static_cast<double>(c.p0)), lo, hi)));
    const auto x1 = static_cast<int32_t>(std::lround(std::clamp(x(static_cast<double>(c.p1)), lo, hi)));
    return {x0, r.y, std::max(0, x1 - x0), tree() ? tree()->uiScale().px(kTitles) : static_cast<int32_t>(kTitles)};
  }
  // The clips that reach into the columns of `over`: found by search (they lie one after the other).
  template <class F>
  void forShown(const IRect& over, F&& f) const {
    const double a = tickAt(static_cast<float>(over.x - 4)), b = tickAt(static_cast<float>(over.right() + 4));
    auto it = std::partition_point(shown_.begin(), shown_.end(), [a](const Shown& c) { return static_cast<double>(c.p1) < a; });
    for (; it != shown_.end() && static_cast<double>(it->p0) <= b; ++it) f(*it);
  }
  std::optional<int32_t> lineX(std::optional<Ticks> t) const noexcept {
    if (!t || rect().w <= 0) return std::nullopt;
    const double at = std::round(x(static_cast<double>(*t)));
    return at >= rect().x && at < rect().right() ? std::optional<int32_t>(static_cast<int32_t>(at)) : std::nullopt;
  }
  void damageLine(std::optional<int32_t> at) {
    if (!at || tree() == nullptr) return;
    const IRect l = laneRect();
    tree()->damage().add(intersect(l, {*at - 1, l.y, tree()->uiScale().px(1.0f) + 3, l.h}).toRect());
  }
  // Song bars, and beats where they are wide enough: those whose text reaches into the painted columns.
  void paintRuler(PaintContext& ctx, const Theme& th, FontId font) const {
    DrawList& dl = ctx.dl;
    const IRect r = rect();
    const float y1 = static_cast<float>(laneRect().y);
    dl.addRectFilled({static_cast<float>(r.x), static_cast<float>(r.y), static_cast<float>(r.right()), y1}, lerp(th.face.body, th.face.track, 0.75f));
    if (font == kNoFont) return;
    const TimeSigMap& sigs = v_.snap_->timeline->sigMap;
    const double ppt = pxPerTick();
    const int32_t labelsEnd = r.right() - ctx.scale.px(kAllW + 4.0f), from = std::max(r.x, ctx.clip.x - ctx.scale.px(96.0f)), to = std::min(labelsEnd, ctx.clip.right());
    char buf[kRulerLabelMaxChars];
    int64_t every = 1;
    while (static_cast<double>(every * kTicksPerWhole) * ppt < ctx.scale.px(44.0f) && every < (int64_t{1} << 30)) every *= 2;
    const bool beats = every == 1 && static_cast<double>(kPpq) * ppt >= ctx.scale.px(44.0f);
    const double last = tickAt(static_cast<float>(to));
    int64_t bar = sigs.ticksToBarBeat(static_cast<Ticks>(std::max(0.0, tickAt(static_cast<float>(from))))).bar;
    bar -= ((bar % every) + every) % every;
    auto label = [&](Ticks t, bool strong) {
      const auto px = static_cast<int32_t>(std::lround(x(static_cast<double>(t))));
      if (px < from || px >= to) return;
      dl.addRectFilled({static_cast<float>(px), y1 - ctx.scale.px(strong ? 6.0f : 4.0f), static_cast<float>(px + 1), y1}, th.face.tick);
      const std::string_view s{buf, formatRulerPosition(rulerPosition(sigs, t), buf)};
      paint::text(ctx, font, {px, r.y, labelsEnd - px, ctx.scale.px(kTimeH - 2.0f)}, s, strong ? th.text.secondary : th.face.ink, TextAlign::Left,
                  ctx.scale.px(3.0f), 0);
    };
    for (int n = 0; n < 2000; ++n, bar += every) {
      const Ticks at = sigs.barToTicks(bar), next = sigs.barToTicks(bar + 1);
      if (static_cast<double>(at) > last) break;
      label(at, true);
      if (beats)
        for (Ticks t = at + kPpq; t < next; t += kPpq) label(t, false);
    }
  }
  // The stretches of shown_[i] inside the span, each where the song plays its ends.
  void cut(const doc::Project& project, const TimeWarp& groove, size_t i) {
    const doc::AudioClip& c = *shown_[i].audio;
    const Ticks end = c.start + c.length, s0 = std::max(c.start, groove.inv(span_.start)), s1 = std::min(end, groove.inv(span_.end));
    if (s1 <= s0 || pieces_.size() >= kMaxTiles) return;
    const auto add = [&](Ticks a, Ticks b, double pa, double pb) {
      const Ticks p0 = groove.fwd(a);
      pieces_.push_back({i, p0, std::max(p0 + 1, groove.fwd(b)), pa, pb, a});
    };
    if (!doc::isWarped(c.warp)) {
      const std::optional<doc::TrackPath> path = doc::findTrack(project, v_.groupTrack_);
      const doc::SampleRef* s = doc::findSample(project, c.sample);
      const double k = (s ? s->rate : 48000.0) * (path ? doc::audioRateRatio(project, *path, c) : 1.0);
      const TempoMap& tm = project.timeline->tempoMap;
      const auto pos = [&](Ticks t) {
        const double sec = std::min(tm.ticksToSeconds(t) - tm.ticksToSeconds(c.start), c.seconds);
        return c.contentStartFrame + (c.reverse ? c.seconds - sec : sec) * k;
      };
      add(s0, s1, pos(s0), pos(s1));
      return;
    }
    // A reversed clip plays its window backwards: the stretches of the mirrored part, mirrored.
    const Ticks from = c.reverse ? c.start + end - s1 : s0, to = c.reverse ? c.start + end - s0 : s1;
    forEachClipSegment(c.start, c.length, c.contentStart, doc::contentLoop(c), from, to, [&](const ClipSegment& g) {
      if (pieces_.size() >= kMaxTiles) return;
      const Ticks len = g.contentTo - g.contentFrom;
      const auto lo = static_cast<double>(g.contentFrom), hi = static_cast<double>(g.contentTo);
      if (c.reverse) add(c.start + end - g.at - len, c.start + end - g.at, hi, lo);
      else add(g.at, g.at + len, lo, hi);
    });
  }

  AudioClipView& v_;
  Chip* all_ = nullptr;
  std::vector<SampleDisplay*> made_;   // in the order made
  std::vector<SampleDisplay*> tiles_;  // one per piece (more: hidden): made_, but for a tile held in a drag
  std::vector<Shown> shown_;           // in song order
  std::vector<Piece> pieces_;
  TickRange span_{};
  double t0_ = 0.0, t1_ = 1.0;
  bool ruler_ = false, again_ = false;
  Vec2 press_{0.0f, 0.0f};
  double pressTick_ = 0.0, pressSpan_ = 1.0;
  std::optional<Ticks> playhead_, insert_;
  GroupLane::Step step_;             // the drag shown
  std::optional<TickRange> dimmed_;  // ... and the time
  GroupLane lane_;
};

bool AudioClipView::dragging() const noexcept {
  return (display_ != nullptr && display_->dragging()) || (groupView_ != nullptr && groupView_->dragged() != nullptr);
}

void AudioClipView::panGroup(float dx) { groupView_->pan(dx); }
bool AudioClipView::wheelGroup(const PointerEvent& e) { return groupView_->wheel(e); }
void AudioClipView::paintGroupGrid(PaintContext& ctx, const IRect& over, const HitLines& hits) const { groupView_->paintClipGrid(ctx, over, hits); }

// ZW.7: what is selected in the lane is what the controls edit: one clip, some, or (all of them, or none) every one.
void AudioClipView::followSelection() {
  if (!group_) return;
  std::vector<doc::ClipRef> some;
  for (const doc::ClipRef& r : groupClips_)
    if (groupView_->selected(r)) some.push_back(r);
  std::optional<doc::ClipRef> one;
  if (some.size() == groupClips_.size()) some.clear();
  else if (some.size() == 1) one = some.front(), some.clear();
  const auto same = [](const doc::ClipRef& a, const doc::ClipRef& b) { return a.clip == b.clip; };
  if (one.has_value() == active_.has_value() && (!one || same(*one, *active_)) && std::equal(some.begin(), some.end(), chosen_.begin(), chosen_.end(), same)) return;
  active_ = one;
  chosen_ = std::move(some);
  snap_.reset();
  refresh();
  invalidateArrange();  // (the window's title says which)
}

void AudioClipView::activate(std::optional<doc::ClipRef> clip) {
  if (!group_ || (clip ? active_ && active_->clip == clip->clip : !active_ && chosen_.empty() && groupView_->allSelected())) return;
  active_ = clip;
  chosen_.clear();
  snap_.reset();  // (the cards again, though the document is the same)
  refresh();
  invalidateArrange();  // (the window's title says which)
  const bool was = std::exchange(picking_, true);  // the arrangement selects what is edited: copy, duplicate … act on it
  (void)ctx_.pickClipTime(clip ? *clip : doc::ClipRef{groupTrack_, {}}, std::nullopt, group_);
  picking_ = was;
}

void AudioClipView::openAlone(const doc::ClipRef& clip) {
  if (clip_edits::findAudioClip(*ctx_.doc(), clip) != nullptr) (void)ctx_.pickClipTime(clip, std::nullopt);
}

// Ctrl+E in the window: the pieces stay side by side in it (the clip's span becomes a group; a group keeps its span).
bool AudioClipView::cutAtInsert(ActionIndex split) {
  const TickRange span = group_ ? *group_ : TickRange{clip_->start, clip_->start + clip_->length};
  const doc::TrackId track = ref_.track;
  const doc::Snapshot before = ctx_.doc();
  (void)ctx_.actions().invoke(split);
  if (ctx_.doc() == before) return true;
  const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), track);
  if (t == nullptr) return true;
  const Ticks at = ctx_.startMarker();
  for (const doc::ClipSlot& c : t->clips)
    if (c.isAudio() && c.start() <= at && c.end() > at) {
      picking_ = group_.has_value();
      (void)ctx_.pickClipTime({track, c.id}, TickRange{at, at}, span);
      picking_ = false;
      if (group_) activate(doc::ClipRef{track, c.id});
      break;
    }
  return true;
}



bool AudioClipView::onKey(const KeyEvent& e) {
  audio_clip::SampleDisplay* d = groupView_ != nullptr && groupView_->dragged() != nullptr ? groupView_->dragged() : display_;
  if (e.down && e.key == key::kEscape && d != nullptr && d->cancel()) {
    if (tree() && tree()->captured()) tree()->releaseCapture();
    return true;
  }
  if (e.down && e.key == 'u' && !e.repeat && !dragging() && (e.mods & mod::kChordMask & ~mod::kShift) == mod::kCtrl) {  // QZ.1
    quantize((e.mods & mod::kShift) != 0);
    return true;
  }
  return false;
}

// QZ.1: the clips the panel edits, onto the grid as the display's zoom has it: the highlighted part, or all of them.
void AudioClipView::quantize(bool settings) {
  if (!clip_ || !snap_ || !tree()) return;
  if (!group_ && !display_->visible()) return ctx_.setStatus("Quantize: one clip, or clips of one track, with their waveform shown");
  ClipQuantize q;
  q.clips.assign(edited().begin(), edited().end());
  if (highlight_ && highlight_->end > highlight_->start && std::any_of(q.clips.begin(), q.clips.end(), [&](const doc::ClipRef& r) {
        const doc::AudioClip* c = clip_edits::findAudioClip(*ctx_.doc(), r);
        return c != nullptr && highlight_->start < c->start + c->length && highlight_->end > c->start;
      }))
    q.part = *highlight_;
  q.pxPerTick = (group_ ? groupView_->pxPerTick() : display_->pxPerSongTick()) / static_cast<double>(tree()->scale());
  if (!settings) return void(quantizeClips(ctx_, q));
  const IRect r = group_ ? groupView_->rect() : display_->rect();
  (void)openQuantizeSettings(ctx_, *this, r, static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), std::move(q));
}

namespace {
constexpr float kKnobH = 84.0f;      // logical px: label, dial, readout
constexpr float kClipKnobH = 96.0f;  // the Clip card's (the transpose dial the largest)

// Only knobs, faders without their switches, cables' amounts and modules' data (OPT B3). Not a mute or a solo, a tuning's or a
// groove's param: those a clip may show.
bool besideClips(const doc::ChangeSet& c) noexcept {
  if (c.has(doc::kChangeMeta)) return false;
  if (c.metaDataOnly()) return true;
  return c.paramOnly() && !c.params.empty() && c.tunings.empty() && std::all_of(c.params.begin(), c.params.end(), [](const doc::ParamRef& r) {
           return r.kind == doc::ParamKind::DeviceParam || r.kind == doc::ParamKind::WireAmount || r.kind == doc::ParamKind::MetaParam ||
                  r.kind == doc::ParamKind::TrackVolume || r.kind == doc::ParamKind::TrackPan || r.kind == doc::ParamKind::TrackSend;
         });
}
}  // namespace

AudioClipView::AudioClipView(ViewContext& ctx) : Widget("audio-clip-view"), ctx_(ctx) {
  using audio_clip::Chip;
  using audio_clip::ClipKnob;
  using audio_clip::FillBox;
  using audio_clip::Section;
  setLayout(LayoutKind::Custom);
  setClipChildren(true);
  box_ = &add<Widget>("audio-box");
  box_->setLayout(LayoutKind::Column);
  box_->setAlign(Align::Start, Align::Start);
  box_->setPadding({static_cast<int16_t>(kBoxPadX), 0, static_cast<int16_t>(kBoxPadX), static_cast<int16_t>(kBoxPadBottom)});
  name_ = &box_->add<Label>("name", "", FontRoleId::BodyStrong, TextTone::Primary);
  name_->setHeight(Length::fixed(20));
  // An empty label: the space of the title strip, which the view paints in the clip colour with the name.
  file_ = &box_->add<Label>("file", "", FontRoleId::Small, TextTone::Secondary);
  file_->setHeight(Length::fixed(17));
  format_ = &box_->add<Label>("format", "", FontRoleId::Small, TextTone::Secondary);
  format_->setHeight(Length::fixed(17));
  // AC.look: three cards in the device panels' look (M5 review UI 2's Clip / Sample groups): Clip (pitch, level,
  // fades), Warp (the mode, the source tempo, the loop) and the mode's settings.
  // AC.fix: they flow into columns side by side when the panel is too short for the stack (arrange widens the box).
  flow_ = &box_->add<audio_clip::CardFlow>("props");
  flow_->setHeight(Length::flex(1));
  audio_clip::CardFlow& props = *flow_;
  auto knob = [](Widget& parent, const char* name, const char* label, ValueSpec spec, float width, float height = kKnobH) -> ClipKnob& {
    ClipKnob& k = parent.add<ClipKnob>(name, label, std::move(spec));
    k.setWidth(Length::fixed(width));
    k.setHeight(Length::fixed(height));
    return k;
  };
  auto chip = [](Widget& parent, const char* name, const char* text) -> Chip& {
    Chip& c = parent.add<Chip>(name, text);
    c.setHeight(Length::fixed(20));
    return c;
  };
  auto row = [](Widget& parent, const char* name) -> Widget& {
    Widget& w = parent.add<Widget>(name);
    w.setLayout(LayoutKind::Row);
    w.setGap(3);
    w.setHeight(Length::fixed(20));
    return w;
  };

  // ---- Clip: Transpose (the big knob), Detune, Gain; Reverse and the fades beside them.
  Section& clipCard = props.add<Section>("clip", "Clip");
  clipCard_ = &clipCard;
  props.setCardWidth(clipCard, kBoxWidth - 2 * kBoxPadX);
  clipCard.setLayout(LayoutKind::Row);
  clipCard.setGap(4);
  clipCard.setHeight(Length::fixed(audio_clip::Section::kTitleH + kClipKnobH + 7));
  const ValueSpec ts = clip_edits::transposeSpec();
  transpose_ = &clipCard.add<audio_clip::TransposeKnob>(*this, ts);
  transpose_->setWidth(Length::fixed(100));
  transpose_->setHeight(Length::fixed(kClipKnobH));
  transpose_->setInfo("Transpose", "Drag in steps of the clip's tuning (Shift: free cents). Up / Down: one step (1 \xC2\xA2 in cents); Shift+Up / "
                                   "Down: an octave (12 semitones, whatever the tuning). Type 7 for 7 steps, 386.3c for "
                                   "cents, +7st for semitones, 5/4 for an exact ratio (double-click or start typing). Every "
                                   "warp mode but Re-Pitch (which follows the tempo).");
  bindGesture(*transpose_, "Transpose", [this](double) { turnTranspose(); });
  const ValueSpec ds = clip_edits::detuneSpec();
  detune_ = &knob(clipCard, "detune", "Detune", ds, 54, kClipKnobH);
  detune_->formatter = clip_edits::formatDetune;
  detune_->setSpec(ds);
  detune_->setInfo("Detune", "Fine pitch in cents (±50). Every warp mode but Re-Pitch.");
  bindGesture(*detune_, "Clip Detune", [this](double v) {
    turn(*detune_, v, "Detune", [](const doc::AudioClip& c) { return static_cast<double>(c.detuneCents); },
         [this](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, double x) -> doc::ops::EditResult {
           if (several() && !clip_edits::transposeApplies(c.warp)) return clip_edits::noEdit();
           return clip_edits::detuneEdit(p, r, c, static_cast<float>(x));
         });
  });
  const ValueSpec gs = clip_edits::gainSpec();
  gain_ = &knob(clipCard, "gain", "Gain", gs, 54, kClipKnobH);
  gain_->formatter = clip_edits::formatGain;
  gain_->setSpec(gs);
  gain_->setInfo("Clip Gain", "The clip's gain (−inf … +24 dB).");
  bindGesture(*gain_, "Clip Gain", [this](double v) {
    turn(*gain_, v, "Clip Gain", [](const doc::AudioClip& c) { return static_cast<double>(c.gainDb); },
         [](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, double x) { return clip_edits::gainEdit(p, r, c, static_cast<float>(x)); });
  });
  {
    Widget& side = clipCard.add<Widget>("side");
    side.setLayout(LayoutKind::Column);
    side.setGap(4);
    side.setWidth(Length::flex(1));
    side.setPadding({4, static_cast<int16_t>((kClipKnobH - 3 * 20 - 2 * 4) / 2), 0, 0});
    reverse_ = &chip(side, "reverse", "Reverse");
    reverse_->setInfo("Reverse", "Plays the clip backwards (the file is not changed).");
    reverse_->onPress = [this] {
      (void)setReverse(!reverse_->on());  // (several clips: on until all of them have it)
    };
    const ValueSpec fs = clip_edits::fadeSpec(60000.0);  // refresh: the clip's length
    fadeIn_ = &side.add<FillBox>("fade-in", "Fade In", fs, true);
    fadeIn_->setHeight(Length::fixed(20));
    fadeIn_->setInfo("Fade In", "The fade at the clip start in milliseconds (or drag its handle in the arrangement); the fill "
                                "is its share of the clip.");
    bindGesture(*fadeIn_, "Clip Fade", [this](double v) {
      turn(*fadeIn_, v, "Clip Fade", [this](const doc::AudioClip& c) { return clip_edits::fadesMs(*ctx_.doc(), c).in; },
           [](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, double x) { return clip_edits::fadesEdit(p, r, c, x, std::nullopt); });
    });
    fadeOut_ = &side.add<FillBox>("fade-out", "Fade Out", fs, true);
    fadeOut_->setHeight(Length::fixed(20));
    fadeOut_->setInfo("Fade Out", "The fade at the clip end in milliseconds; the fill is its share of the clip.");
    bindGesture(*fadeOut_, "Clip Fade", [this](double v) {
      turn(*fadeOut_, v, "Clip Fade", [this](const doc::AudioClip& c) { return clip_edits::fadesMs(*ctx_.doc(), c).out; },
           [](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, double x) { return clip_edits::fadesEdit(p, r, c, std::nullopt, x); });
    });
  }

  // ---- Warp: the seven modes (a 4 + 3 grid, Complex Pro two cells wide), the source tempo, the loop.
  Section& warpCard = props.add<Section>("warp", "Warp");
  props.setCardWidth(warpCard, kWarpCardW);
  warpCard.setLayout(LayoutKind::Column);
  warpCard.setGap(4);
  warpCard.setHeight(Length::fixed(audio_clip::Section::kTitleH + 3 * 20 + 2 * 4 + 7));
  {
    static constexpr const char* kChipNames[] = {"warp", "repitch", "beats", "tones", "texture", "complex", "pro"};
    Widget& m1 = row(warpCard, "modes-1");
    Widget& m2 = row(warpCard, "modes-2");
    for (size_t i = 0; i < std::size(kChipNames); ++i) {
      Chip& c = chip(i < 4 ? m1 : m2, kChipNames[i], i == 0 ? "Warp" : kWarpModeNames[i]);
      c.setWidth(Length::flex(i == 6 ? 2.0f : 1.0f));
      c.setInfo("Warp", "Warp (lit while warped): on, the clip is warped in the default mode (Preferences) from the shape it "
                        "has, so it sounds the same until it is edited or the tempo changes; off, it plays at the file's own "
                        "speed, its duration in seconds. A mode chosen on an unwarped clip warps it the same way. Re-Pitch: follows the song tempo like a tape "
                        "(speed and pitch together). Beats: slices at transients or the grid, for drums. Tones: grains "
                        "that keep a single pitched voice (monophonic) exactly in tune; chords drift, use Complex. Texture: "
                        "grains with randomness, for pads and noise. Complex: a phase vocoder for whole mixes. Complex "
                        "Pro: Complex keeping the formants (voices).");
      c.onPress = [this, i] {
        if (i == 0) (void)(clip_ && clip_edits::setWarped(ctx_, edited(), !warp_[0]->on()));
        else (void)setWarp(static_cast<doc::AudioWarp>(i));
      };
      warp_[i] = &c;
    }
    // Row 2 has 4 cells' worth (1 + 1 + 2): the grid's columns line up with row 1.
    Widget& tempo = row(warpCard, "tempo");
    const ValueSpec bs = clip_edits::bpmSpec();
    bpm_ = &tempo.add<FillBox>("bpm", "BPM", bs, false);
    bpm_->setWidth(Length::flex(2));
    bpm_->setDoubleClickTypes(true);  // ticket 2026-12-23_18-22-16
    bpm_->setInfo("Source Tempo", "The tempo the source plays at its own speed. Warping an unwarped clip sets it so the clip "
                                  "sounds as it did; set it to the file's real tempo to make the clip follow the song (double-click to type it). "
                                  "Warp markers override it between them.");
    bindGesture(*bpm_, "Clip Tempo", [this](double v) {
      turn(*bpm_, v, "Clip Tempo", [](const doc::AudioClip& c) { return c.sourceBpm; }, clip_edits::sourceBpmEdit);
    });
    halve_ = &chip(tempo, "halve", ":2");
    halve_->setWidth(Length::flex(0.5f));
    halve_->setInfo("Halve Tempo", "The source tempo ÷ 2 (the clip plays twice as many of its beats per song beat).");
    halve_->onPress = [this] { (void)scaleSourceBpm(0.5); };
    double_ = &chip(tempo, "double", "\xC3\x97" "2");
    double_->setWidth(Length::flex(0.5f));
    double_->setInfo("Double Tempo", "The source tempo × 2.");
    double_->onPress = [this] { (void)scaleSourceBpm(2.0); };
    loop_ = &chip(tempo, "loop", "Loop");
    loop_->setWidth(Length::flex(1));
    loop_->setInfo("Loop", "Warped clips: repeats the part under the loop brace.");
    loop_->onPress = [this] {
      (void)setLoopEnabled(!loop_->on());
    };
  }

  // ---- The mode's settings (T6.8), titled with the mode.
  mode_ = &props.add<Section>("mode", "");
  mode_->setLayout(LayoutKind::Row);
  mode_->setGap(6);
  mode_->setHeight(Length::fixed(audio_clip::Section::kTitleH + kKnobH + 7));
  auto paramGesture = [this](ValueControl& b, std::string label, float doc::WarpParams::* field) {
    bindGesture(b, std::move(label), [this, field, &b](double v) {
      turn(b, v, "Warp Settings", [field](const doc::AudioClip& c) { return static_cast<double>(c.warpParams.*field); },
           [field](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, double x) {
             doc::WarpParams w = c.warpParams;
             w.*field = static_cast<float>(x);
             return clip_edits::warpParamsEdit(p, r, c, w);
           });
    });
  };
  // A choice of the mode's settings, in every clip (the clips' other settings stay their own).
  auto choose = [this](auto set) {
    if (!clip_) return;
    (void)clip_edits::editClips(ctx_, edited(), "Warp Settings",
                                [&set](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) {
                                  doc::WarpParams w = c.warpParams;
                                  set(w);
                                  return clip_edits::warpParamsEdit(p, r, c, w);
                                });
  };
  {
    beatsCol_ = &mode_->add<Widget>("beats");
    beatsCol_->setLayout(LayoutKind::Column);
    beatsCol_->setWidth(Length::flex(1));
    beatsCol_->setGap(2);
    auto caption = [](Widget& parent, const char* name, const char* text) {
      parent.add<audio_clip::Caption>(name, text).setHeight(Length::fixed(15));
    };
    caption(*beatsCol_, "preserve-label", "Preserve");
    Widget& pr = row(*beatsCol_, "preserve");
    static constexpr const char* kPreserve[] = {"transients", "1-4", "1-8", "1-16", "1-32"};
    for (size_t i = 0; i < 5; ++i) {
      Chip& c = chip(pr, kPreserve[i], clip_edits::kGranulationLabels[i]);
      c.setWidth(Length::flex(i == 0 ? 1.3f : 1.0f));
      c.setInfo("Preserve", "Beats: where the sample is cut into slices — at its transients (Trans), or on a grid of its "
                            "beats.");
      c.onPress = [choose, i] { choose([i](doc::WarpParams& w) { w.beatsGranulation = clip_edits::kGranulations[i]; }); };
      preserve_[i] = &c;
    }
    caption(*beatsCol_, "loop-label", "Transient Loop");
    Widget& lr = row(*beatsCol_, "beats-loop");
    static constexpr const char* kLoops[] = {"off", "forward", "back-fwd"};
    for (size_t i = 0; i < 3; ++i) {
      Chip& c = chip(lr, kLoops[i], clip_edits::kBeatsLoopLabels[i]);
      c.setWidth(Length::flex(1));
      c.setInfo("Transient Loop Mode", "Beats, slowed down: what a slice does when it ends before the next one — play once and stop (→), "
                                       "repeat forward (→→), or loop back and forth (↔).");
      c.onPress = [choose, i] { choose([i](doc::WarpParams& w) { w.beatsLoop = static_cast<doc::BeatsLoop>(i); }); };
      beatsLoop_[i] = &c;
    }
  }
  beatsEnv_ = &knob(*mode_, "beats-env", "Envelope", clip_edits::beatsEnvelopeSpec(), 64);
  beatsEnv_->setInfo("Transient Envelope", "Beats: gates each slice after its transient (100: the whole gap; 0: only the attack, about 10 ms).");
  paramGesture(*beatsEnv_, "Warp Settings", &doc::WarpParams::beatsEnvelope);
  grain_ = &knob(*mode_, "grain", "Grain Size", clip_edits::grainSpec(), 72);
  grain_->setInfo("Grain Size", "Tones / Texture: the length of the grains (short: tighter timing; long: smoother pitch).");
  paramGesture(*grain_, "Warp Settings", &doc::WarpParams::grainSizeMs);
  flux_ = &knob(*mode_, "flux", "Flux", clip_edits::fluxSpec(), 72);
  flux_->setInfo("Flux", "Texture: randomness of the grains' positions.");
  paramGesture(*flux_, "Warp Settings", &doc::WarpParams::flux);
  formants_ = &knob(*mode_, "formants", "Formants", clip_edits::formantsSpec(), 72);
  formants_->setInfo("Formants", "Complex Pro: how much the formants (a voice's character) stay put when transposed.");
  paramGesture(*formants_, "Warp Settings", &doc::WarpParams::formants);
  envOrder_ = &knob(*mode_, "env-order", "Envelope", clip_edits::envelopeOrderSpec(), 72);
  envOrder_->setInfo("Envelope", "Complex Pro: the detail of the spectral envelope the formants follow, in frequency bins "
                                 "(low: smooth).");
  paramGesture(*envOrder_, "Warp Settings", &doc::WarpParams::envelope);

  display_ = &add<audio_clip::SampleDisplay>(*this);
  groupView_ = &add<GroupDisplay>(*this);

  docSub_ = ctx_.subscribe([this](const doc::StoreEvent& e) {
    // OPT B3: a step of a knob, a fader or a cable, or an edit of a module's data changes nothing a clip shows: the song it reads
    // is the new one, and that is all (each step set every control and painted the sample again). Only from the song shown last:
    // no snap_ asks for a refresh.
    if (snap_ != nullptr && snap_ == e.before && e.kind != doc::StoreEventKind::Reset && besideClips(e.changes)) {
      snap_ = ctx_.doc();
      return;
    }
    refresh();
  });
  viewSub_ = ctx_.observe([this](uint32_t bits) {
    if (bits & (view_change::kDetailClip | view_change::kSamples)) refresh();
    if (bits & (view_change::kWaveforms | view_change::kSamples | view_change::kSampleAnalysis | view_change::kGrid)) (group_ ? static_cast<Widget*>(groupView_) : display_)->markDirty();
    if (bits & (view_change::kTransport | view_change::kLayout)) refreshPlayhead();
  });
  refresh();
}

AudioClipView::~AudioClipView() {
  if (playheadTimer_) cancelTimer(playheadTimer_);
}

std::optional<Ticks> AudioClipView::songAtX(float x) const noexcept {
  const std::optional<double> t = clip_ ? display_->songAt(display_->posAtX(x), false) : std::nullopt;
  return t ? std::optional<Ticks>(static_cast<Ticks>(std::llround(*t))) : std::nullopt;
}
float AudioClipView::xOfSong(Ticks t) const noexcept { return clip_ ? display_->xOfSong(t) : 0.0f; }

std::optional<Ticks> AudioClipView::playheadTick() const noexcept { return display_->playhead(); }

// ZW.4: the playhead as the clip view's (roll_playhead.cpp): read on transport changes; while playing and shown, again in the frame that
// shows it on its next pixel (VS.26). Nothing runs while stopped or hidden.
void AudioClipView::refreshPlayhead() {
  bool shown = tree() != nullptr && clip_ != nullptr;
  for (const Widget* w = this; shown && w != nullptr; w = w->parent()) shown = w->visible();
  if (playheadTimer_) cancelTimer(playheadTimer_);
  playheadTimer_ = 0;
  shown = shown && (group_ || !several());
  if (!shown) return display_->setLines(std::nullopt, std::nullopt);
  const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
  if (group_) {
    groupView_->setLines(ph.tick, ctx_.startMarker());
  } else {
    display_->setLines(ph.tick, ctx_.startMarker());
  }
  if (!ph.playing) return;
  const double perSecond = std::max(1e-9, ctx_.doc()->timeline->tempoMap.bpmAt(ph.tick) / 60.0 * static_cast<double>(kPpq));
  const TickRange span = group_ ? *group_ : TickRange{clip_->start, clip_->start + clip_->length};
  double x = 0.0, pxPerSecond = 0.0, jumpsIn = ph.jumpsIn;  // (outside of it there is no line)
  if (ph.tick < span.start) {
    jumpsIn = std::min(jumpsIn, static_cast<double>(span.start - ph.tick) / perSecond);
  } else if (ph.tick < span.end) {
    x = (group_ ? groupView_->x(static_cast<double>(ph.tick)) : static_cast<double>(display_->xOfSong(ph.tick))) + 0.5;  // (the line is drawn at the nearest pixel)
    pxPerSecond = (group_ ? groupView_->pxPerTick() : display_->pxPerSongTick()) * perSecond;
  }
  playheadTimer_ = requestFrameTimer(playheadWait(x, pxPerSecond, jumpsIn));
}

void AudioClipView::onTimer(uint32_t id) {
  if (id != playheadTimer_) return;
  playheadTimer_ = 0;
  refreshPlayhead();
}

void AudioClipView::bindGesture(ValueControl& c, std::string label, std::function<void(double)> apply) {
  c.onGestureBegin = [this, label] {
    if (const Status st = ctx_.store().beginGesture(label); !st) ctx_.setStatus(label + ": " + st.error().message);  // SW-A-03
    captureBase();
  };
  c.onChange = std::move(apply);
  c.onGestureEnd = [this] {
    if (ctx_.store().inGesture()) (void)ctx_.store().commitGesture();
    dropBase();
    refresh();  // (several clips: the control on the first one's value again)
  };
  c.onGestureCancel = [this] {
    if (ctx_.store().inGesture()) (void)ctx_.store().cancelGesture();
    dropBase();
    refresh();
  };
}

void AudioClipView::refresh() {
  const doc::Snapshot cur = ctx_.doc();
  if (group_) {  // ZW.5: what the track has there now (a cut made more of them); the active one, else all
    const bool many = several();
    groupClips_.clear();
    if (const doc::Track* t = doc::findTrackPtr(*cur, groupTrack_))
      for (const doc::ClipSlot& c : t->clips)
        if (c.isAudio() && c.start() < group_->end && c.end() > group_->start) groupClips_.push_back({groupTrack_, c.id});
    if (active_ && std::none_of(groupClips_.begin(), groupClips_.end(), [&](const doc::ClipRef& r) { return r.clip == active_->clip; })) active_.reset();
    std::erase_if(chosen_, [&](const doc::ClipRef& c) { return std::none_of(groupClips_.begin(), groupClips_.end(), [&](const doc::ClipRef& r) { return r.clip == c.clip; }); });
    if (chosen_.size() < 2 || chosen_.size() == groupClips_.size()) chosen_.clear();
    if (active_) targets_.assign(1, *active_);
    else targets_ = chosen_.empty() ? groupClips_ : chosen_;
    if (several() != many) setStacked(true);
  } else if (!targets_.empty())  // ZW.1: the clips given, less those that went
    std::erase_if(targets_, [&](const doc::ClipRef& r) { return clip_edits::findAudioClip(*cur, r) == nullptr; });
  const doc::ClipRef want = targets_.empty() ? (stacked_ ? doc::ClipRef{} : ctx_.detailClip()) : targets_.front();
  doc::AudioClipPtr c;
  if (want.clip.valid())
    if (const doc::Track* t = doc::findTrackPtr(*cur, want.track)) {
      const int32_t i = doc::findClipIndex(*t, want.clip);
      if (i >= 0) c = t->clips[static_cast<size_t>(i)].audio;
    }
  const bool changed = several() || c != clip_ || cur != snap_ || !(want.clip == ref_.clip && want.track == ref_.track);
  if (!(want.clip == ref_.clip && want.track == ref_.track) && display_ != nullptr) display_->resetView();  // WF.1: another clip: whole
  ref_ = want;
  clip_ = c;
  snap_ = cur;
  display_->setClip(ref_, clip_);
  setVisible(clip_ != nullptr);
  if (!clip_) return;
  if (!changed) return;
  if (group_) groupView_->rebuild();
  const doc::AudioClip& a = *clip_;
  const doc::SampleRef* s = doc::findSample(*cur, a.sample);
  const std::string path = ctx_.samplePath(a.sample);
  // Headers only (≤ a few reads), once per file and content: bits, container.
  if (std::string of = path + '|' + std::to_string(s != nullptr ? s->contentHash : 0); of != probedPath_) {
    probedPath_ = std::move(of);
    bits_ = 0;
    container_.clear();
    if (!path.empty())
      if (Result<media::SampleInfo> info = media::probe(pathFromUtf8(path))) {
        bits_ = info->bitsPerSample;
        container_ = std::string(media::containerName(info->container));
      }
  }
  if (s) {
    const std::u8string f = pathFromUtf8(s->path).filename().u8string();
    const std::string fileName(reinterpret_cast<const char*>(f.data()), f.size());
    file_->setText(path.empty() ? fileName + " (missing)" : fileName);
    char fmt[128];
    const double secs = static_cast<double>(s->frames) / std::max(1.0, s->rate);
    if (bits_ > 0)
      std::snprintf(fmt, sizeof fmt, "%.1f kHz \xC2\xB7 %u-bit \xC2\xB7 %s \xC2\xB7 %.2f s", s->rate / 1000.0, bits_,
                    s->channels == 1 ? "mono" : s->channels == 2 ? "stereo" : "multi", secs);
    else
      std::snprintf(fmt, sizeof fmt, "%.1f kHz \xC2\xB7 %s \xC2\xB7 %.2f s", s->rate / 1000.0,
                    s->channels == 1 ? "mono" : s->channels == 2 ? "stereo" : "multi", secs);
    format_->setText(fmt);
  }
  // AC.look: the clip's tuning (the transpose knob's steps; a Steps transpose resolves in it).
  tuning_ = clip_edits::clipTuning(*cur, ref_);
  const double cents = transposeCents(a.transpose);
  if (!transpose_->inGesture()) transpose_->setValue(cents);
  transpose_->setReadout(transposeReadout(a.transpose, cents));
  if (!gain_->inGesture()) gain_->setValue(a.gainDb);
  if (!detune_->inGesture()) detune_->setValue(a.detuneCents);
  reverse_->setOn(a.reverse);
  warp_[0]->setOn(doc::isWarped(a.warp));
  for (size_t i = 1; i < std::size(warp_); ++i) warp_[i]->setOn(static_cast<size_t>(a.warp) == i);
  if (!bpm_->inGesture()) bpm_->setValue(a.sourceBpm);
  loop_->setOn(a.loop.enabled);
  const bool warped = doc::isWarped(a.warp);
  const bool transposes = doc::warpTransposes(a.warp);
  transpose_->setEnabled(transposes);  // Re-Pitch ignores transpose and detune (Q145 item 2): greyed, as in Live
  detune_->setEnabled(transposes);
  bpm_->setEnabled(warped);
  halve_->setEnabled(warped);
  double_->setEnabled(warped);
  loop_->setEnabled(warped);
  // T6.8: the mode's card, with its controls; hidden for the modes without settings (Off, Re-Pitch, Complex).
  const doc::WarpParams& wp = a.warpParams;
  const bool beats = a.warp == doc::AudioWarp::Beats, tones = a.warp == doc::AudioWarp::Tones,
             texture = a.warp == doc::AudioWarp::Texture, pro = a.warp == doc::AudioWarp::ComplexPro;
  mode_->setVisible(beats || tones || texture || pro);
  mode_->setTitle(beats || tones || texture || pro ? kWarpModeNames[static_cast<size_t>(a.warp)] : "");
  beatsCol_->setVisible(beats);
  beatsEnv_->setVisible(beats);
  grain_->setVisible(tones || texture);
  flux_->setVisible(texture);
  formants_->setVisible(pro);
  envOrder_->setVisible(pro);
  // AC.fix: the card's width in a column of its own (its controls' widths + the card's padding); the box's width
  // depends on it when the cards flow into columns.
  if (const float w = beats ? 330.0f : tones ? 112.0f : texture || pro ? 176.0f : 0.0f; w != modeW_) {
    modeW_ = w;
    flow_->setCardWidth(*mode_, w);
    invalidateArrange();
  }
  {
    const int32_t gi = clip_edits::granulationIndex(wp.beatsGranulation);
    for (int32_t i = 0; i < 5; ++i) preserve_[i]->setOn(i == gi);
  }
  for (size_t i = 0; i < 3; ++i) beatsLoop_[i]->setOn(static_cast<size_t>(wp.beatsLoop) == i);
  if (!beatsEnv_->inGesture()) beatsEnv_->setValue(wp.beatsEnvelope);
  if (!grain_->inGesture()) grain_->setValue(wp.grainSizeMs);
  if (!flux_->inGesture()) flux_->setValue(wp.flux);
  if (!formants_->inGesture()) formants_->setValue(wp.formants);
  if (!envOrder_->inGesture()) envOrder_->setValue(wp.envelope);
  // The fades' boxes range over the clip's length (what a fade can be), so their fill is the fade's share of the clip.
  const clip_edits::FadesMs fm = clip_edits::fadesMs(*cur, a);
  for (audio_clip::FillBox* b : {fadeIn_, fadeOut_})
    if (!b->inGesture() && b->spec().max != fm.clipMs) b->setSpec(clip_edits::fadeSpec(fm.clipMs));
  if (!fadeIn_->inGesture()) fadeIn_->setValue(fm.in);
  if (!fadeOut_->inGesture()) fadeOut_->setValue(fm.out);
  refreshSeveral();
  box_->markDirty();
  display_->markDirty();
  refreshPlayhead();
}

namespace {

// ZW.2: the values several clips have of one property.
struct Span {
  double lo = std::numeric_limits<double>::max(), hi = std::numeric_limits<double>::lowest();
  void add(double v) noexcept { lo = std::min(lo, v), hi = std::max(hi, v); }
  bool mixed() const noexcept { return hi - lo > 1e-6; }
};
// "-12.0 … 3.5 dB": two readouts as a range, a unit they share said once.
std::string rangeText(std::string lo, const std::string& hi) {
  const size_t a = lo.rfind(' '), b = hi.rfind(' ');
  if (a != std::string::npos && b != std::string::npos && lo.compare(a, std::string::npos, hi, b, std::string::npos) == 0) lo.resize(a);
  return lo + " \xE2\x80\xA6 " + hi;
}
// How many of the clips an option holds for: all (on), some (mixed), none.
void showCount(audio_clip::Chip& c, size_t have, size_t of) {
  c.setOn(have == of && of > 0);
  c.setMixed(have > 0 && have < of);
}

}  // namespace

// ZW.2: the controls of several clips: which ones apply, the ranges where the clips differ, the options some of them
// have. One clip: none of that. O(clips) per change.
void AudioClipView::refreshSeveral() {
  auto knob = [](audio_clip::ClipKnob& k, const Span& s, auto text) {
    k.setMixed(s.mixed());
    k.setReadout(s.mixed() ? rangeText(text(s.lo), text(s.hi)) : std::string());
  };
  auto box = [](audio_clip::FillBox& b, const Span& s, auto text) {
    b.setMixed(s.mixed());
    b.setReadout(s.mixed() ? rangeText(text(s.lo), text(s.hi)) : std::string());
  };
  auto number = [](int decimals, const char* unit) {
    return [decimals, unit](double v) {
      char t[48];
      std::snprintf(t, sizeof t, "%.*f%s%s", decimals, v, *unit ? " " : "", unit);
      return std::string(t);
    };
  };
  if (!several()) {
    const Span same;  // (lo > hi: not mixed)
    for (audio_clip::ClipKnob* k : {detune_, gain_, beatsEnv_, grain_, flux_, formants_, envOrder_}) knob(*k, same, number(0, ""));
    transpose_->setMixed(false);
    for (audio_clip::FillBox* b : {fadeIn_, fadeOut_, bpm_}) box(*b, same, number(0, ""));
    for (audio_clip::Chip* c : warp_) c->setMixed(false);
    for (audio_clip::Chip* c : preserve_) c->setMixed(false);
    for (audio_clip::Chip* c : beatsLoop_) c->setMixed(false);
    reverse_->setMixed(false);
    loop_->setMixed(false);
    return;
  }
  const doc::Project& p = *snap_;
  Span gain, detune, cents, steps, bpm, in, out, beatsEnv, grain, flux, formants, order;
  size_t reversed = 0, looped = 0, modes[7] = {}, preserve[5] = {}, loops[3] = {};
  double longest = 1.0;
  bool allSteps = true;
  // The tunings the Steps transposes resolve in, each built once however many clips share it.
  std::vector<std::pair<const doc::TuningDef*, std::optional<tuning::Tuning>>> tunings;
  for (const doc::ClipRef& r : targets_) {
    const doc::AudioClip& c = *clip_edits::findAudioClip(p, r);  // (refresh dropped those that went)
    gain.add(c.gainDb);
    ++modes[static_cast<size_t>(c.warp)];
    reversed += c.reverse ? 1 : 0;
    if (clip_edits::transposeApplies(c.warp)) {
      detune.add(c.detuneCents);
      const std::optional<tuning::Tuning>* tun = nullptr;
      if (c.transpose.unit == doc::TransposeUnit::Steps) {
        steps.add(c.transpose.steps);
        const std::optional<doc::TrackPath> path = doc::findTrack(p, r.track);
        const doc::TuningDef* def = path ? doc::audioClipTuning(p, *path, c) : nullptr;
        auto it = std::find_if(tunings.begin(), tunings.end(), [def](const auto& t) { return t.first == def; });
        if (it == tunings.end()) it = tunings.insert(tunings.end(), {def, clip_edits::clipTuning(p, r)});
        tun = &it->second;
      } else {
        allSteps = false;
      }
      cents.add(clip_edits::transposeCents(tun != nullptr ? *tun : std::nullopt, c.transpose));
    }
    if (clip_edits::tempoApplies(c.warp)) {
      bpm.add(c.sourceBpm);
      looped += c.loop.enabled ? 1 : 0;
    }
    const clip_edits::FadesMs f = clip_edits::fadesMs(p, c);
    in.add(f.in), out.add(f.out);
    longest = std::max(longest, f.clipMs);
    const doc::WarpParams& w = c.warpParams;
    ++preserve[static_cast<size_t>(clip_edits::granulationIndex(w.beatsGranulation))];
    ++loops[static_cast<size_t>(w.beatsLoop)];
    beatsEnv.add(w.beatsEnvelope), grain.add(w.grainSizeMs), flux.add(w.flux), formants.add(w.formants), order.add(w.envelope);
  }
  const size_t n = targets_.size(), warped = n - modes[0];
  const bool transposes = cents.hi >= cents.lo;
  transpose_->setEnabled(transposes);
  detune_->setEnabled(transposes);
  transpose_->setMixed(cents.mixed());
  if (cents.mixed()) {
    auto asSteps = [](double v) {
      doc::AudioTranspose t;
      t.unit = doc::TransposeUnit::Steps;
      t.steps = static_cast<int32_t>(v);
      return transposeReadout(t, 0.0);
    };
    auto asCents = [](double v) { return clip_edits::formatDetune(v); };
    transpose_->setReadout(allSteps ? rangeText(asSteps(steps.lo), asSteps(steps.hi)) : rangeText(asCents(cents.lo), asCents(cents.hi)));
  }
  knob(*detune_, detune, clip_edits::formatDetune);
  knob(*gain_, gain, clip_edits::formatGain);
  showCount(*reverse_, reversed, n);
  showCount(*warp_[0], warped, n);
  for (size_t i = 1; i < std::size(modes); ++i) showCount(*warp_[i], modes[i], n);
  for (Widget* w : {static_cast<Widget*>(bpm_), static_cast<Widget*>(halve_), static_cast<Widget*>(double_), static_cast<Widget*>(loop_)})
    w->setEnabled(warped > 0);
  box(*bpm_, bpm, number(2, ""));
  showCount(*loop_, looped, warped);
  for (audio_clip::FillBox* b : {fadeIn_, fadeOut_})
    if (!b->inGesture() && b->spec().max != longest) {
      const double v = b->value();
      b->setSpec(clip_edits::fadeSpec(longest));
      b->setValue(v);
    }
  box(*fadeIn_, in, number(0, "ms"));
  box(*fadeOut_, out, number(0, "ms"));
  if (modes[static_cast<size_t>(clip_->warp)] != n) mode_->setVisible(false);  // no mode in common: no settings either
  for (size_t i = 0; i < std::size(preserve); ++i) showCount(*preserve_[i], preserve[i], n);
  for (size_t i = 0; i < std::size(loops); ++i) showCount(*beatsLoop_[i], loops[i], n);
  knob(*beatsEnv_, beatsEnv, number(0, "%"));
  knob(*grain_, grain, number(0, "ms"));
  knob(*flux_, flux, number(0, "%"));
  knob(*formants_, formants, number(0, "%"));
  knob(*envOrder_, order, number(0, "bins"));
}

// --- ZW.1: the panel in the sample window ---

void AudioClipView::showClips(std::span<const doc::ClipRef> clips, std::optional<TickRange> highlight, std::optional<TickRange> group, bool stays) {
  // ZW.4: a place or time picked in the display itself: what it shows stays where it is under the pointer.
  const bool stay = picking_ && clips.size() == 1 && targets_.size() == 1 && clips[0].clip == ref_.clip && clips[0].track == ref_.track;
  if (!group || !group_ || (*group != *group_ && !stays) || clips.empty() || clips[0].track != groupTrack_) {
    active_.reset();
    chosen_.clear();
    stays = false;
  }
  group_ = clips.empty() ? std::nullopt : group;
  groupTrack_ = clips.empty() ? doc::TrackId{} : clips[0].track;
  snap_.reset();
  targets_.assign(clips.begin(), clips.end());
  highlight_ = highlight;
  setStacked(true);
  staying_ = stays;
  refresh();
  staying_ = false;
  if (clip_ && !several() && !stay) display_->fit();
  display_->markDirty();
  refreshPlayhead();
}

void AudioClipView::setHighlight(std::optional<TickRange> h) {
  if (h == highlight_) return;
  highlight_ = h;
  (group_ ? static_cast<Widget*>(groupView_) : display_)->markDirty();
}

void AudioClipView::clearClips() {
  group_.reset();
  active_.reset();
  chosen_.clear();
  groupClips_.clear();
  targets_.clear();
  highlight_.reset();
  setStacked(false);
  display_->resetView();
  refresh();
}

void AudioClipView::setStacked(bool on) {
  stacked_ = on;
  const bool many = several();
  for (Widget* w : {static_cast<Widget*>(name_), static_cast<Widget*>(file_), static_cast<Widget*>(format_)}) w->setVisible(!on);
  display_->setVisible(!many && !group_);
  groupView_->setVisible(group_.has_value());
  flow_->setEven(on);
  transpose_->setWidth(Length::fixed(many ? 124.0f : 100.0f));
  detune_->setWidth(Length::fixed(many ? 82.0f : 54.0f));
  gain_->setWidth(Length::fixed(many ? 92.0f : 54.0f));
  flow_->setCardWidth(*clipCard_, kBoxWidth - 2 * kBoxPadX + (many ? 124.0f : 0.0f));
  invalidateArrange();
}

float AudioClipView::cardsWidth() const {
  return flow_->plan(kCardsH - kBoxPadBottom, 0.0f) + 2 * kBoxPadX;
}

std::string AudioClipView::fileLine() const {
  if (!clip_ || several()) return {};
  return file_->text() + " \xC2\xB7 " + format_->text();
}

// --- ZW.2: a control's edit of every clip ---

void AudioClipView::captureBase() {
  baseDoc_ = ctx_.doc();
  base_.clear();
  baseTunings_.clear();
  for (const doc::ClipRef& r : edited()) base_.push_back(clip_edits::findAudioClip(*baseDoc_, r));
}

void AudioClipView::dropBase() noexcept {
  base_.clear();
  baseTunings_.clear();
  baseDoc_.reset();
}

void AudioClipView::turn(const ValueControl& c, double v, std::string_view what, const Read& read, const EditOne& edit) {
  if (!clip_) return;
  const std::span<const doc::ClipRef> refs = edited();
  if (base_.size() != refs.size()) captureBase();
  if (base_.front() == nullptr) return;
  const double lo = c.spec().min, hi = c.spec().max;
  const bool all = refs.size() == 1 || c.exactEdit() || v <= lo || v >= hi;
  const double by = all ? 0.0 : v - read(*base_.front());
  (void)clip_edits::editClips(ctx_, refs, what, [&](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& a, size_t i) {
    return edit(p, r, a, all || base_[i] == nullptr ? v : std::clamp(read(*base_[i]) + by, lo, hi));
  });
}

void AudioClipView::turnTranspose() {
  const doc::AudioTranspose to = transpose_->pending;
  const std::span<const doc::ClipRef> refs = edited();
  if (refs.size() == 1 || transpose_->exactEdit() || std::abs(transposeCents(to)) >= doc::kMaxTransposeCents - 1e-6) {
    (void)setTranspose(to);
    return;
  }
  if (base_.size() != refs.size()) captureBase();
  if (base_.front() == nullptr) return;
  if (baseTunings_.size() != refs.size()) {
    baseTunings_.clear();
    for (const doc::ClipRef& r : refs) baseTunings_.push_back(clip_edits::clipTuning(*baseDoc_, r));
  }
  const doc::AudioTranspose from = base_.front()->transpose;
  (void)clip_edits::editClips(
      ctx_, refs, "Transpose", [&](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& a, size_t i) -> doc::ops::EditResult {
        if (!clip_edits::transposeApplies(a.warp) || base_[i] == nullptr) return clip_edits::noEdit();
        return clip_edits::transposeEdit(p, r, a, i == 0 ? to : clip_edits::movedTranspose(baseTunings_[0], from, to, baseTunings_[i], base_[i]->transpose));
      });
}

double AudioClipView::transposeCents(const doc::AudioTranspose& t) const { return clip_edits::transposeCents(tuning_, t); }

doc::AudioTranspose AudioClipView::nearestStep(double cents) const { return clip_edits::nearestStep(tuning_, cents); }

std::optional<doc::AudioTranspose> AudioClipView::steppedTranspose(int dir, bool octave, int count) const {
  if (!clip_) return std::nullopt;
  return clip_edits::steppedTranspose(tuning_, clip_->transpose, dir, octave, count);
}

bool AudioClipView::dispatch(const doc::ops::EditResult& e, std::string_view what) {
  if (!e) {
    ctx_.setStatus(std::string(what) + ": " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  if (Status s = ctx_.store().dispatch(e->command); !s) {
    ctx_.setStatus(std::string(what) + ": " + s.error().message);
    return false;
  }
  return true;
}

// The edits: the clip menu's too (clip_edits.h), on the clip shown (ZW.2: on every clip given).
bool AudioClipView::setGain(float db) { return clip_ && clip_edits::setGain(ctx_, edited(), db); }
bool AudioClipView::setTranspose(std::string_view text) { return clip_ && clip_edits::setTransposeText(ctx_, edited(), text); }
bool AudioClipView::setTranspose(const doc::AudioTranspose& t) { return clip_ && clip_edits::setTranspose(ctx_, edited(), t); }
bool AudioClipView::setDetune(float cents) { return clip_ && clip_edits::setDetune(ctx_, edited(), cents); }
bool AudioClipView::setReverse(bool on) { return clip_ && clip_edits::setReverse(ctx_, edited(), on); }
double AudioClipView::detectedBpm() { return clip_ ? clip_edits::detectedTempo(ctx_, *clip_) : 0.0; }
bool AudioClipView::setWarp(doc::AudioWarp warp) { return clip_ && clip_edits::setWarp(ctx_, edited(), warp); }
bool AudioClipView::setSourceBpm(double bpm) { return clip_ && clip_edits::setSourceBpm(ctx_, edited(), bpm); }
bool AudioClipView::scaleSourceBpm(double factor) { return clip_ && clip_edits::scaleSourceBpm(ctx_, edited(), factor); }
bool AudioClipView::setLoopEnabled(bool on) { return clip_ && clip_edits::setLoopEnabled(ctx_, edited(), on); }
bool AudioClipView::setFadesMs(double inMs, double outMs) { return clip_ && clip_edits::setFadesMs(ctx_, edited(), inMs, outMs); }
bool AudioClipView::setWarpParams(const doc::WarpParams& p) { return clip_ && clip_edits::setWarpParams(ctx_, edited(), p); }

bool AudioClipView::warpFromHere(Ticks content) {
  if (!clip_ || !doc::isWarped(clip_->warp)) return false;
  const double bpm = detectedBpm();
  return dispatch(doc::ops::warpFromHere(*ctx_.doc(), ref_, content, bpm > 0.0 ? bpm : clip_->sourceBpm), "Warp From Here");
}

double AudioClipView::beatsPerBarAtClip() const {  // M11: quarter notes per bar of the signature at the clip's start
  if (!clip_ || !ctx_.doc()) return 4.0;
  return static_cast<double>(ticksPerBar(ctx_.doc()->timeline->sigMap.signatureAt(clip_->start))) /
         static_cast<double>(kPpq);
}

bool AudioClipView::warpAsLoop() {
  if (!clip_) return false;
  const doc::SampleRef* s = doc::findSample(*ctx_.doc(), clip_->sample);
  if (!s || !(s->rate > 0.0)) return false;
  const doc::AudioClip& c = *clip_;
  double a = 0.0, b = 0.0;
  if (doc::isWarped(c.warp)) {
    const bool looped = c.loop.enabled && c.loop.end > c.loop.start;
    a = doc::warpFrameAt(c, s->rate, static_cast<double>(looped ? c.loop.start : c.contentStart));
    b = doc::warpFrameAt(c, s->rate, static_cast<double>(looped ? c.loop.end : c.contentStart + c.length));
  } else {
    a = c.contentStartFrame;
    b = a + c.seconds * s->rate * display_->speedRatio();
  }
  const int32_t bars = loopBarsFor((b - a) / s->rate, detectedBpm(), beatsPerBarAtClip());
  return dispatch(doc::ops::warpAsLoop(*ctx_.doc(), ref_, bars, ctx_.viewPrefs().defaultWarpMode), "Warp as Loop");
}

bool AudioClipView::removeWarpMarker(size_t index) {
  if (!clip_ || index >= clip_->markers.size()) return false;
  return dispatch(doc::ops::removeWarpMarker(*ctx_.doc(), ref_, index), "Delete Warp Marker");
}

IRect AudioClipView::sampleRect() const noexcept { return display_->wave(); }
IRect AudioClipView::rulerRect() const noexcept { return display_->ruler(); }
IRect AudioClipView::warpStripRect() const noexcept { return display_->strip(); }
float AudioClipView::xOfFrame(double frame) const noexcept { return display_->xOf(frame); }
ui::IRect AudioClipView::timeRulerRect() const noexcept { return display_->timeline(); }
AudioClipView::SampleView AudioClipView::sampleView() const noexcept {
  SampleView v;
  display_->viewRange(v.z0, v.z1);
  v.signal = display_->signalStats();
  v.onsets = display_->onsetsSeen();
  if (group_) groupView_->addSources(v);
  else display_->addSources(v);
  return v;
}
float AudioClipView::xOfContent(double content) const noexcept { return display_->xOfContent(content); }
float AudioClipView::warpMarkerX(size_t i) const noexcept { return display_->warpMarkerX(i); }
int32_t AudioClipView::selectedWarpMarker() const noexcept { return display_->selected(); }
double AudioClipView::startMarkerFrame() const noexcept { return display_->markerFrame(); }
std::optional<std::pair<float, float>> AudioClipView::highlightX() const noexcept { return display_->highlightX(); }
Menu* AudioClipView::openSampleMenu(Vec2 at) { return display_->openMenu(at); }

void AudioClipView::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  ctx.dl.addRectFilled(rect().toRect(), th->surface.background);
  const IRect b = box_->rect();
  ctx.dl.addRectFilled(b.toRect(), th->surface.panel);
  if (!clip_ || stacked_) return;  // (ZW.1: the window's title bar has the names)
  // The title strip in the clip colour with its name (as the piano roll's clip box).
  const Rgba colour = hex(clip_->colour.rgb);
  const IRect strip{b.x, b.y, b.w, ctx.scale.px(20.0f)};
  ctx.dl.addRectFilled(strip.toRect(), colour);
  if (const ThemeFonts* f = ctx.res.uiFonts)
    paint::text(ctx, f->bodyStrong, strip, clip_->name, textOn(*th, colour), TextAlign::Left, ctx.scale.px(6.0f), ctx.scale.px(6.0f));
}

void AudioClipView::arrange(LayoutPass& pass) {
  const IRect r = rect();
  if (stacked_) {  // ZW.1: the waveform over one row of cards
    const int32_t h = std::min(r.h, pass.px(kCardsH));
    pass.place(*box_, {r.x, r.bottom() - h, r.w, h});
    for (Widget* w : {static_cast<Widget*>(display_), static_cast<Widget*>(groupView_)})
      if (w->visible()) pass.place(*w, {r.x, r.y, r.w, r.h - h});
    return;
  }
  // One column of cards: kBoxWidth (at most half the view). AC.fix: when the view is too short for the stack, the
  // cards flow into columns and the box widens to hold them, leaving the waveform at least kMinDisplayW.
  const int32_t single = std::min(pass.px(kBoxWidth), r.w / 2);
  int cols = 1;
  const float want = flow_->plan(static_cast<float>(r.h) / pass.scale() - kHeaderH - kBoxPadBottom,
                                 kBoxWidth - 2 * kBoxPadX, &cols) + 2 * kBoxPadX;
  const int32_t gap = 1;
  const int32_t boxW = cols <= 1 ? single : std::min(pass.px(want), std::max(single, r.w - gap - pass.px(kMinDisplayW)));
  pass.place(*box_, {r.x, r.y, boxW, r.h});
  pass.place(*display_, {r.x + boxW + gap, r.y, std::max(0, r.w - boxW - gap), r.h});
}

AudioClipView* findAudioClipView(Shell& shell) {
  return dynamic_cast<AudioClipView*>(shell.slot(ShellSlot::ClipDetail).find("audio-clip-view"));
}

}  // namespace pq::views
