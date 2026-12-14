// GL.2: the groove circle (groove_circle.h) — a groove section as a rhythm circle in the MOS circle's look.

#include "groove_circle.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>

#include "../mos_wheel/circle_paint.h"
#include "pq/core/meter_grouping.h"
#include "pq/core/time_warp.h"
#include "../mos_wheel/mos_palette.h"
#include "pq/ui/lines.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/views/mos_wheel/mos_circle.h"

namespace pq::views::groove {

using namespace pq::ui;
namespace mcc = mos_circle_metrics;
namespace cp = circle_paint;

namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kTwoPi = 2.0 * std::numbers::pi;
// Layout (logical px): the MOS circle's title and mode rows, then the circle (no hardness slider: the groove block's
// controls under the circle have it).
constexpr float kCircleTop = 60.0f;     // circle top (cy − r) at the smallest layout (room for the rim ticks)
constexpr float kBottom = 12.0f;
constexpr float kSide = 22.0f;
constexpr float kInnerFrac = 0.56f;     // the beat ring's radius in the bar ring's
constexpr float kRingHitPx = 12.0f;     // a press this close to the edited ring drags through the modes
constexpr float kModeLabelW = 40.0f;    // between the mode buttons ("mode": wider than the MOS circle's "gen")
constexpr double kStoppedPoll = 0.2;    // s: while stopped, how often the transport is looked at
// Glow: an onset lights when the hand reaches it and fades over this share of its step.
constexpr double kGlowSteps = 0.9;
constexpr size_t kMaxRingSteps = 256;   // GL.6: a nested beat ring with more steps than this is drawn as one beat

double wrap01(double x) noexcept { return x - std::floor(x); }

}  // namespace

GrooveCircle::GrooveCircle(std::string name) : Widget(std::move(name)) {}

void GrooveCircle::rebuild(Ring& r, const doc::Groove& in, doc::GrooveLayer l) {
  r = Ring{};
  r.layer = l;
  const doc::Groove g = doc::normalizeGroove(in);
  if (g.period < 2) return;
  r.on = true;
  r.period = g.period;
  const doc::GrooveFigure f = doc::grooveFigure(g, g.period);
  const double P = static_cast<double>(g.period), a = std::isnan(g.amount) ? 1.0 : static_cast<double>(g.amount);
  for (int32_t k = 0; k < f.n; ++k) {
    const auto i = static_cast<size_t>(k);
    const double s = static_cast<double>(f.src[i]), d = static_cast<double>(f.dst[i]);
    r.written.push_back(s / P);
    r.onset.push_back((s + a * (d - s)) / P);  // where it plays (the amount applied, as the compile does)
    r.cls.push_back(f.cls[i]);
  }
}

void GrooveCircle::rebuildNested(Ring& r) {
  const doc::GrooveLayers& l = layers_;
  const doc::GrooveMeter m = doc::grooveMeter(l);
  const size_t steps = static_cast<size_t>(std::max(m.beats, 1)) * static_cast<size_t>(std::max(m.sub, 1));
  if (l.bar.period < 2 || l.beat.period < 2 || steps > kMaxRingSteps) {
    rebuild(r, l.beat, doc::GrooveLayer::Beat);
    return;
  }
  r = Ring{};
  r.layer = doc::GrooveLayer::Beat;
  r.on = true;
  r.period = m.period;
  // Played: both layers (the sub-beats inside the beats as the outer ring plays them; the compile's map, amounts
  // applied).
  Ticks per = 0;
  std::vector<WarpNode> nodes;
  doc::grooveComposed(l, doc::GrooveFollow::Both, per, nodes);
  WarpPool pool;
  const WarpCycleId cyc = per >= 2 ? pool.addCycle(per, nodes, 1.0) : kIdentityCycle;
  const WarpPiece piece{cyc, 0, m.period, 0};
  const TimeWarp w = cyc == kIdentityCycle ? TimeWarp{} : pool.view(pool.addWarp(std::span(&piece, 1)));
  const doc::GrooveFigure bf = doc::grooveFigure(l.beat, l.beat.period);
  const double P = static_cast<double>(m.period);
  for (int32_t k = 0; k < m.beats; ++k) {
    const Ticks c0 = tupletPosition(0, m.period, m.beats, k), c1 = tupletPosition(0, m.period, m.beats, k + 1);
    for (int32_t j = 0; j < m.sub; ++j) {
      const Ticks src = tupletPosition(c0, c1 - c0, m.sub, j);
      r.written.push_back(static_cast<double>(src) / P);
      r.onset.push_back(static_cast<double>(w.identity() ? src : w.fwd(src)) / P);
      r.cls.push_back(j < bf.n ? bf.cls[static_cast<size_t>(j)] : uint8_t{0});
      r.mark.push_back(j == 0 ? 1 : 0);
    }
  }
}

void GrooveCircle::setGroove(const doc::GrooveLayers& layersIn, doc::GrooveLayer edited, Ticks start, Ticks beat, Ticks bar, bool present) {
  const doc::GrooveLayers layers = doc::normalizeGrooveLayers(layersIn);  // (GL.6: the beat layer's span in the bar's)
  layers_ = layers;
  edited_ = edited;
  start_ = start;
  beat_t_ = beat;
  bar_t_ = bar;
  present_ = present;
  rebuild(bar_, layers.bar, doc::GrooveLayer::Bar);
  rebuildNested(beat_);
  // GL.6: the bar ring's group starts (the conventional grouping of its N beats)
  if (bar_.on && bar_.onset.size() >= 2) {
    const MeterGrouping g = grouping(static_cast<int32_t>(bar_.onset.size()), groupingDefault(static_cast<int32_t>(bar_.onset.size()), false));
    if (g.count >= 2) {
      bar_.mark.assign(bar_.onset.size(), 0);
      for (int32_t i = 0, b = 0; i < g.count && static_cast<size_t>(b) < bar_.mark.size(); b += g.size[static_cast<size_t>(i)], ++i)
        bar_.mark[static_cast<size_t>(b)] = 1;
    }
  }
  glowBar_.assign(bar_.onset.size(), 0.0f);
  glowBeat_.assign(beat_.onset.size(), 0.0f);
  geoRect_ = {};  // radii again
  markDirty();
  kick();
}

const doc::Groove& GrooveCircle::edited() const noexcept { return doc::grooveLayer(layers_, edited_); }

std::string GrooveCircle::word() const {
  const doc::Groove& g = edited();
  if (g.period < 2) return {};
  if (std::string w = doc::grooveWord(g); !w.empty()) return w;
  // (the layer's own steps, not its ring: a nested beat ring repeats them in every beat)
  const doc::GrooveFigure f = doc::grooveFigure(g, g.period);
  if (std::any_of(f.cls.begin(), f.cls.begin() + f.n, [](uint8_t c) { return c != 0; })) {  // swing: long / short pairs
    std::string w;
    for (int32_t k = 0; k < f.n; ++k) w += f.cls[static_cast<size_t>(k)] == 0 ? 'L' : 's';
    return w;
  }
  return std::to_string(f.n) + (f.n == 1 ? " step" : " steps");
}

std::string GrooveCircle::titleText() const {
  const doc::Groove& g = edited();
  if (!present_ || g.period < 2) return "Groove";
  // GL.6: the section's meter first ("7 × 3 · 2+2+3"), then what the edited layer does to it, then the span.
  const doc::GrooveMeter m = doc::grooveMeter(layers_);
  std::string t = doc::grooveMeterLabel(m);
  if (g.mos.on()) {
    t += "  " + doc::grooveMosLabel(doc::grooveSoundingMos(g)) + "  " + doc::grooveHardnessLabel(std::fabs(g.hardness));
  } else if (g.swing != 0.0f) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "  swing %.0f%%", doc::grooveSwingPercent(static_cast<double>(g.swing)));
    t += buf;
  }
  auto plural = [](Ticks n, const char* one) { return std::to_string(n) + " " + one + (n == 1 ? "" : "s"); };
  std::string span;
  if (bar_t_ > 0 && m.period % bar_t_ == 0) span = plural(m.period / bar_t_, "bar");
  else if (beat_t_ > 0 && m.period % beat_t_ == 0) span = plural(m.period / beat_t_, "beat");
  if (!span.empty() && m.beats > 1) t += "  over " + span;
  return t;
}

int32_t GrooveCircle::mode() const noexcept {
  const doc::Groove& g = edited();
  return g.mos.on() ? g.mos.rotation : 0;
}

int32_t GrooveCircle::modeCount() const noexcept {
  const doc::Groove& g = edited();
  return g.mos.on() ? doc::grooveModeCount(g.mos) : 0;
}

std::optional<double> GrooveCircle::handAngle(doc::GrooveLayer l) const noexcept {
  const Ring& r = ring(l);
  const std::optional<Ticks> t = tick_ ? tick_ : (stoppedAt ? std::optional<Ticks>(stoppedAt()) : std::nullopt);
  if (!present_ || !r.on || !t) return std::nullopt;
  return wrap01(static_cast<double>(*t - start_) / static_cast<double>(r.period)) * kTwoPi;
}

float GrooveCircle::glowOf(doc::GrooveLayer l, size_t step) const noexcept {
  const std::vector<float>& g = l == doc::GrooveLayer::Bar ? glowBar_ : glowBeat_;
  return step < g.size() ? g[step] : 0.0f;
}

// ---- geometry -------------------------------------------------------------------------------------------------------

void GrooveCircle::layout() const {
  const float sc = tree() ? tree()->scale() : 1.0f;
  if (geoRect_ == rect() && geoScale_ == sc) return;
  geoRect_ = rect();
  geoScale_ = sc;
  const UiScale s(sc);
  const IRect R = rect();
  const float W = s.toLogical(static_cast<float>(R.w)), H = s.toLogical(static_cast<float>(R.h));
  float r = std::min((H - kCircleTop - kBottom) / 2.0f, (W - 2.0f * kSide) / 2.0f);
  r = std::max(mcc::kMinRadius, r);
  const float extra = std::max(0.0f, H - kCircleTop - kBottom - 2.0f * r);
  const float cx = W / 2.0f, cy = kCircleTop + r + extra / 2.0f;
  auto box = [&](float lx, float ly, float lw, float lh) {
    return IRect{R.x + s.px(lx), R.y + s.px(ly), s.px(lx + lw) - s.px(lx), s.px(ly + lh) - s.px(ly)};
  };
  Geometry& g = geo_;
  g.centre = {static_cast<float>(R.x) + s.exact(cx), static_cast<float>(R.y) + s.exact(cy)};
  g.outer = s.exact(r);
  g.inner = s.exact(r * kInnerFrac);
  // The mode buttons where the MOS circle has its "gen" pair (left of the step pattern).
  const float sx = cx - r - 8.0f;
  const float by = mcc::kModeRowY - mcc::kModeBtnH / 2.0f;
  g.down = box(std::max(4.0f, sx), by, mcc::kModeBtnW, mcc::kModeBtnH);
  g.up = box(std::max(4.0f, sx) + mcc::kModeBtnW + kModeLabelW, by, mcc::kModeBtnW, mcc::kModeBtnH);
}

Vec2 GrooveCircle::centre() const {
  layout();
  return geo_.centre;
}
IRect GrooveCircle::modeDown() const {
  layout();
  return geo_.down;
}
IRect GrooveCircle::modeUp() const {
  layout();
  return geo_.up;
}

Vec2 GrooveCircle::ringPoint(doc::GrooveLayer l, double angle) const {
  layout();
  const float rad = l == doc::GrooveLayer::Bar || !bar_.on ? geo_.outer : geo_.inner;
  const double a = angle - kPi / 2.0;
  return {geo_.centre.x + static_cast<float>(std::cos(a)) * rad, geo_.centre.y + static_cast<float>(std::sin(a)) * rad};
}

// ---- paint ----------------------------------------------------------------------------------------------------------

void GrooveCircle::paint(PaintContext& ctx) {
  const Theme* thp = ctx.res.theme;
  if (!thp) return;
  const Theme::MosCircle& T = thp->mosCircle;
  layout();
  const IRect R = rect();
  const IRect clip = intersect(R, ctx.clip);
  if (clip.empty()) return;
  DrawList& dl = ctx.dl;
  const UiScale s = ctx.scale;
  TextSystem* ts = ctx.res.text;
  const ThemeFonts* fonts = ctx.res.uiFonts;
  const cp::Text tx{dl, ts != nullptr && fonts != nullptr ? ts : nullptr};
  const FontId fSmall = fonts ? fonts->small : kNoFont, fStrong = fonts ? fonts->bodyStrong : kNoFont;
  auto Y = [&](float ly) { return static_cast<float>(R.y) + s.exact(ly); };
  const Vec2 C = geo_.centre;
  dl.pushClip(clip.toRect());
  dl.addRectFilled(clip.toRect(), T.background);

  // --- title, mode row ---
  const doc::Groove& eg = edited();
  const bool mos = present_ && eg.mos.on();
  tx.centredFit(fStrong, titleText(), C.x, Y(mcc::kTitleY), R.w - s.px(16.0f), T.info);
  if (mos) {
    cp::modeButton(dl, geo_.down, false, T, s);
    cp::modeButton(dl, geo_.up, true, T, s);
    tx.centred(fSmall, "mode", (static_cast<float>(geo_.down.right()) + static_cast<float>(geo_.up.x)) / 2.0f, Y(mcc::kModeRowY), T.dimText);
    char buf[24];
    std::snprintf(buf, sizeof buf, "%d / %d", mode() + 1, modeCount());
    const float rx = std::min(static_cast<float>(R.right()) - s.exact(8.0f), C.x + geo_.outer + s.exact(8.0f));
    const float w = ts != nullptr && fonts != nullptr ? static_cast<float>(ts->measure(fSmall, buf)) : 0.0f;
    tx.left(fSmall, buf, rx - w, Y(mcc::kModeRowY), T.dimText);
  }
  if (present_) {
    const int32_t avail = static_cast<int32_t>(geo_.outer * 1.4f);
    tx.centredFit(fSmall, word(), C.x, Y(mcc::kModeRowY), avail, mos ? T.degreeText : T.dimText);
  }

  // --- the rings ---
  dl.addCircleStroke(C, geo_.outer, T.ring, s.exact(2.5f));
  if (!present_ || (!bar_.on && !beat_.on)) {
    tx.centred(fSmall, "No groove on this track", C.x, C.y - s.exact(8.0f), T.dimText);
    tx.centred(fSmall, "create one below", C.x, C.y + s.exact(10.0f), T.dimText);
    dl.popClip();
    return;
  }
  // Step colours: a palette pair per MOS family (one for a plain division), L : s from the played steps.
  auto colours = [&](const Ring& r, const doc::Groove& g) {
    const uint32_t family = g.mos.on() ? static_cast<uint32_t>(g.mos.nL * 7 + g.mos.nS * 3) : static_cast<uint32_t>(r.onset.size());
    double lo = 1.0, hi = 0.0;
    for (size_t k = 0; k < r.onset.size(); ++k) {
      const double d = (k + 1 < r.onset.size() ? r.onset[k + 1] : 1.0) - r.onset[k];
      lo = std::min(lo, d);
      hi = std::max(hi, d);
    }
    const double ratio = lo > 1e-9 ? std::min(20.0, hi / lo) : 20.0;
    return cp::stepColours(mos_palette::region(family), mos_palette::region(family + 1), ratio);
  };
  const bool both = bar_.on && beat_.on;
  for (Ring* r : {&bar_, &beat_}) r->radius = 0.0f;
  auto drawRing = [&](Ring& r, float rad) {
    r.radius = rad;
    const doc::Groove& g = doc::grooveLayer(layers_, r.layer);
    const bool active = r.layer == edited_;
    const float dim = active ? 1.0f : 0.5f;
    const auto [Lc, sc] = colours(r, g);
    auto fade = [&](Rgba c) { return cp::lerpHex(T.background, c, dim); };
    auto ang = [&](double phase) { return phase * kTwoPi - kPi / 2.0; };
    auto at = [&](double a, float rr) { return Vec2{C.x + static_cast<float>(std::cos(a)) * rr, C.y + static_cast<float>(std::sin(a)) * rr}; };
    const size_t n = r.onset.size();
    // slices between onsets, L / s coloured
    for (size_t k = 0; k < n; ++k) {
      const double a1 = ang(r.onset[k]), a2 = ang(k + 1 < n ? r.onset[k + 1] : 1.0);
      const Rgba col = fade(r.cls[k] == 0 ? Lc : sc);
      cp::stepSlice(dl, C, rad, a1, a2, col, s, scratch_);
      const double mid = (a1 + a2) / 2.0;
      if ((a2 - a1) * rad > s.exact(14.0f) && fStrong != kNoFont) {
        const Vec2 lp = at(mid, rad * 0.72f);
        tx.centred(fStrong, r.cls[k] == 0 ? "L" : "s", lp.x, lp.y, col);
      }
    }
    if (r.layer == doc::GrooveLayer::Beat && both) dl.addCircleStroke(C, rad, fade(T.ring), s.exact(1.5f));
    // straight divisions: faint ticks outside the rim (where the steps are written); GL.6: a group start (bar ring) or
    // a beat's first sub-beat (nested beat ring) a long, strong tick
    for (size_t k = 0; k < r.written.size(); ++k) {
      const double w = r.written[k];
      if (k < r.mark.size() && r.mark[k] != 0)
        cp::segment(dl, at(ang(w), rad + s.exact(3.0f)), at(ang(w), rad + s.exact(12.0f)), setAlpha(T.degreeText, 0.9f * dim), s.exact(2.0f));
      else
        cp::segment(dl, at(ang(w), rad + s.exact(3.0f)), at(ang(w), rad + s.exact(8.0f)), setAlpha(T.dimText, 0.55f * dim), s.exact(1.0f));
    }
    // a faint polygon through the onsets
    if (n >= 3) {
      scratch_.clear();
      for (size_t k = 0; k < n; ++k) scratch_.push_back(at(ang(r.onset[k]), rad));
      scratch_.push_back(scratch_.front());
      smoothPolyline(dl, scratch_.data(), static_cast<uint32_t>(scratch_.size()), setAlpha(T.degreeText, 0.28f * dim), s.exact(1.0f));
    }
    // spokes and dots at the played onsets (the downbeat in the tonic's red); a passed one glows
    const std::vector<float>& glow = r.layer == doc::GrooveLayer::Bar ? glowBar_ : glowBeat_;
    for (size_t k = 0; k < n; ++k) {
      const Vec2 p = at(ang(r.onset[k]), rad);
      const float gl = k < glow.size() ? glow[k] : 0.0f;
      const Rgba base = k == 0 ? T.tonic : T.dot;
      Rgba dotCol = fade(base);
      if (gl > 0.003f) {
        const Rgba gc = r.cls[k] == 0 ? Lc : sc;
        cp::glowSpoke(dl, C, p, gc, gl * dim, s);
        dotCol = cp::lerpHex(dotCol, gc, gl);
      }
      cp::spoke(dl, C, p, setAlpha(fade(k == 0 ? T.tonic : T.spoke), 0.53f), s);
      cp::dot(dl, p, s.exact((both && r.layer == doc::GrooveLayer::Beat ? mcc::kDotR - 1.0f : mcc::kDotR) + 3.0f * gl), dotCol, T, s);
    }
  };
  if (bar_.on) drawRing(bar_, geo_.outer);
  if (beat_.on) {
    if (bar_.on) dl.addCircleFilled(C, geo_.inner + s.exact(5.0f), T.background);  // the beat ring on its own ground
    drawRing(beat_, bar_.on ? geo_.inner : geo_.outer);
  }

  // --- the hands: clockwise from 12 o'clock, one per ring (dim while stopped) ---
  for (const Ring* r : {&bar_, &beat_}) {
    const std::optional<double> a = handAngle(r->layer);
    if (!a || r->radius <= 0.0f) continue;
    const float alpha = playing_ ? (r->layer == edited_ ? 1.0f : 0.7f) : 0.35f;
    const double sa = *a - kPi / 2.0;
    const Vec2 tip{C.x + static_cast<float>(std::cos(sa)) * r->radius * 0.94f, C.y + static_cast<float>(std::sin(sa)) * r->radius * 0.94f};
    cp::segment(dl, C, tip, setAlpha(T.guide, alpha), s.exact(r->layer == doc::GrooveLayer::Bar || !both ? 2.0f : 1.5f));
    dl.addCircleFilled(tip, s.exact(2.5f), setAlpha(T.guide, alpha));
  }
  dl.addCircleFilled(C, s.exact(3.0f), T.ring);
  dl.popClip();
}

// ---- the playhead ---------------------------------------------------------------------------------------------------

void GrooveCircle::kick() {
  if (tree() == nullptr) return;
  if (playhead && playhead()) {
    if (!animating_) {
      animating_ = true;
      requestFrame();
    }
  } else {
    (void)requestTimer(kStoppedPoll);
  }
}

void GrooveCircle::sample(double /*now*/) {
  tick_ = playhead ? playhead() : std::nullopt;
  playing_ = tick_.has_value();
  for (Ring* r : {&bar_, &beat_}) {
    std::vector<float>& glow = r == &bar_ ? glowBar_ : glowBeat_;
    glow.assign(r->onset.size(), 0.0f);
    if (!playing_ || !r->on || r->onset.empty()) continue;
    const double phase = wrap01(static_cast<double>(*tick_ - start_) / static_cast<double>(r->period));
    const double step = 1.0 / static_cast<double>(r->onset.size());
    for (size_t k = 0; k < r->onset.size(); ++k) {
      const double since = wrap01(phase - r->onset[k]);  // how far past it the hand is (in cycles)
      glow[k] = static_cast<float>(std::exp(-since / (kGlowSteps * step)) * (since < 0.5 ? 1.0 : 0.0));
    }
  }
}

void GrooveCircle::onFrame(double now) {
  sample(now);
  markDirty();
  if (playing_) {
    requestFrame();
  } else {  // the frame after the stop: the hands dim where it stopped
    animating_ = false;
    shownStop_ = stoppedAt ? std::optional<Ticks>(stoppedAt()) : std::nullopt;
    (void)requestTimer(kStoppedPoll);
  }
}

void GrooveCircle::onTimer(uint32_t /*id*/) {
  // Stopped: look at the transport now and then (it may start, or the stopped position move: the dim hand follows).
  if (playhead && playhead()) {
    animating_ = true;
    requestFrame();
    return;
  }
  // DQ.1b: repaints only when the stopped position moved (a locate): an idle circle (and the open block around it, which
  // re-records with it) costs a compare per poll.
  if (const std::optional<Ticks> at = stoppedAt ? std::optional<Ticks>(stoppedAt()) : std::nullopt; at != shownStop_) {
    shownStop_ = at;
    markDirty();
  }
  (void)requestTimer(kStoppedPoll);
}

// ---- input ----------------------------------------------------------------------------------------------------------

bool GrooveCircle::onRing(Vec2 p) const {
  layout();
  const Ring& r = editedRing();
  if (!present_ || !r.on) return false;
  const float rad = edited_ == doc::GrooveLayer::Bar || !bar_.on ? geo_.outer : geo_.inner;
  const float dx = p.x - geo_.centre.x, dy = p.y - geo_.centre.y;
  const float d = std::sqrt(dx * dx + dy * dy);
  const float reach = UiScale(geoScale_ > 0.0f ? geoScale_ : 1.0f).exact(kRingHitPx);
  return std::fabs(d - rad) <= reach;
}

void GrooveCircle::stepMode(int32_t delta, Gesture g) {
  const int32_t n = modeCount();
  if (n < 2 || !onMode) return;
  onMode(((mode() + delta) % n + n) % n, g);
}

bool GrooveCircle::onPointer(const PointerEvent& e) {
  auto angleAt = [&](Vec2 p) { return std::atan2(static_cast<double>(p.y - geo_.centre.y), static_cast<double>(p.x - geo_.centre.x)); };
  switch (e.type) {
    case PointerType::Down: {
      if (e.button != PointerButton::Left) return false;
      layout();
      if (modeCount() >= 2 && geo_.down.contains(e.pos)) {
        stepMode(-1, Gesture::Commit);
        return true;
      }
      if (modeCount() >= 2 && geo_.up.contains(e.pos)) {
        stepMode(+1, Gesture::Commit);
        return true;
      }
      if (modeCount() >= 2 && onRing(e.pos)) {
        dragging_ = true;
        dragAngle_ = 0.0;
        lastAngle_ = angleAt(e.pos);
        dragBase_ = dragMode_ = mode();
        return true;
      }
      return false;
    }
    case PointerType::Move: {
      if (!dragging_ || !captured()) return false;
      const double a = angleAt(e.pos);
      double d = a - lastAngle_;
      if (d > kPi) d -= kTwoPi;
      if (d < -kPi) d += kTwoPi;
      lastAngle_ = a;
      dragAngle_ += d;  // screen angles grow clockwise
      const int32_t n = modeCount();
      if (n < 2) return true;
      const auto steps = static_cast<int32_t>(std::lround(dragAngle_ / (kTwoPi / static_cast<double>(n))));
      const int32_t m = ((dragBase_ + steps) % n + n) % n;
      if (m != dragMode_) {
        dragMode_ = m;
        if (onMode) onMode(m, Gesture::Live);
      }
      return true;
    }
    case PointerType::Up: {
      if (e.button != PointerButton::Left || !dragging_) return false;
      dragging_ = false;
      if (onMode && dragMode_ != dragBase_) onMode(dragMode_, Gesture::Commit);
      return true;
    }
    default: return false;
  }
}

bool GrooveCircle::onKey(const KeyEvent& e) {
  if (e.down && e.key == key::kEscape && dragging_) {
    onInteractionCancelled();
    return true;
  }
  return false;
}

void GrooveCircle::onInteractionCancelled() {
  if (!dragging_) return;
  dragging_ = false;
  if (onMode && dragMode_ != dragBase_) onMode(dragBase_, Gesture::Cancel);
}

void GrooveCircle::onCaptureLost() { onInteractionCancelled(); }

InfoText GrooveCircle::info() const {
  return {"Groove Circle",
          "The track's groove as a rhythm circle: one turn is one cycle, the downbeat at 12 o'clock; each dot is where a step "
          "PLAYS (the faint ticks outside the rim: where it is written), the ring between them coloured long (L) or short (s). "
          "The bar layer is the outer ring, the beat layer the inner one. The hand sweeps clockwise as the song plays. "
          "\xE2\x97\x80 \xE2\x96\xB6 or a drag round the ring step through the MOS's modes, brightest to darkest."};
}

Cursor GrooveCircle::cursorAt(Vec2 pos) const {
  if (dragging_) return Cursor::Move;
  layout();
  if (modeCount() >= 2 && (geo_.down.contains(pos) || geo_.up.contains(pos))) return Cursor::Pointer;
  if (modeCount() >= 2 && onRing(pos)) return Cursor::Move;
  return Cursor::Arrow;
}

}  // namespace pq::views::groove
