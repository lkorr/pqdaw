// GU2.1: the groove window (groove_window.h).

#include "groove_window.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

#include "internal.h"
#include "pq/core/automation_curve.h"
#include "pq/core/grid.h"
#include "pq/ui/lines.h"
#include "pq/ui/theme.h"

namespace pq::views::arrangement {

using namespace pq::ui;

namespace {

std::optional<Vec2> gGroovePos;  // where it was last put (logical px), for the session // lint-static-ok: UI thread

// The shared controls edit through the strip's gestures.
struct StripHost final : groove::ControlsHost {
  explicit StripHost(GrooveStrip& strip) : s(strip) {}
  bool grooveEditable() const override { return s.region() != nullptr; }
  doc::Groove grooveShown() const override { return s.shown(); }
  void grooveBegin(std::string label) override { s.beginGesture(std::move(label)); }
  bool grooveGestureOpen() const override { return s.gestureOpen(); }
  doc::Groove grooveBase() const override { return s.gestureBase(); }
  void groovePreview(const doc::Groove& g) override { s.preview(g); }
  void grooveEnd(bool commit) override { s.endGesture(commit); }
  void grooveApply(const doc::Groove& g, std::string_view label) override { (void)s.setGroove(g, label); }
  void grooveStatus(std::string text) override { s.status(std::move(text)); }
  bool grooveCanAutomate() const override { return s.region() != nullptr; }
  void grooveShowAutomation(doc::ParamKind k) override { (void)s.showAutomation(k); }
  ViewContext* grooveContext() const override { return &s.viewContext(); }
  std::optional<doc::ParamRef> grooveParam(doc::ParamKind k) const override { return s.paramRef(k); }
  GrooveStrip& s;
};

TimeSignature signatureAt(const GrooveStrip& s) {
  const doc::Snapshot& p = s.viewContext().doc();
  return p ? p->timeline->sigMap.signatureAt(s.start()) : TimeSignature{};
}

// The time the curve shows: a bar of the pattern, or one whole cycle when that is longer; never past the section.
Ticks curveSpan(const GrooveStrip& s) {
  const doc::GrooveSection* r = s.region();
  if (r == nullptr) return 0;
  const Ticks cycle = std::max<Ticks>(2, doc::grooveLayersPeriod(s.shownLayers()));
  const Ticks bar = ticksPerBar(signatureAt(s));
  return std::max(cycle, std::min(bar, r->range.end - r->range.start) / cycle * cycle);
}

// A two-step pattern's one node, equal steps underneath, IS its swing: moved by hand it moves the swing fader (and the label says so) rather
// than hiding behind one. Past the fader's range, or off by a rounding, it stays a hand-moved node.
doc::Groove asSwing(const doc::Groove& g) {
  if (g.divisions != 2 || (g.mos.on() && g.hardness != 0.0f) || g.period < 4) return g;
  const std::vector<doc::GrooveNode> nodes = doc::grooveNodes(g);
  if (nodes.size() != 1) return g;
  const double half = 0.5 * static_cast<double>(g.period);
  const double percent = 200.0 * (static_cast<double>(nodes[0].dst) - half) / half;
  if (std::abs(percent) > groove::kSwingPercentMax) return g;
  doc::Groove out = doc::grooveSwing(doc::grooveReset(g), doc::grooveSwingOfPercent(percent));
  const std::vector<doc::GrooveNode> got = doc::grooveNodes(out);
  return got.size() == 1 && std::abs(got[0].dst - nodes[0].dst) <= 1 ? out : g;
}

}  // namespace

// --- the curve -------------------------------------------------------------------------------------------------------

GrooveCurve::GrooveCurve(GrooveStrip& strip) : Control("curve"), s_(strip) {
  setInfo("Groove Curve", "One bar of the pattern. Drag a point sideways to play that step earlier (left) or later (right); "
                          "it snaps to simple fractions, Shift drags free. The faint diagonal is straight time. Every "
                          "repeat of the pattern changes alike. One undo step per drag, Esc cancels it.");
}

void GrooveCurve::sync() const {
  const float scale = tree() ? tree()->scale() : 1.0f;
  const doc::GrooveSection* r = s_.region();
  const IRect b = rect();
  ed_.setScale(scale);
  ed_.setPad(10.0f);
  if (r == nullptr || b.w <= 0) {
    ed_.setRanges({});
    return;
  }
  if (!ed_.dragging()) ed_.setGroove(s_.shown());
  const Ticks span = curveSpan(s_), t0 = r->range.start;
  const double pad = std::round(8.0 * static_cast<double>(scale));
  ed_.setAxis({static_cast<double>(b.x) + pad, static_cast<double>(t0), std::max(1.0, static_cast<double>(b.w) - 2.0 * pad) / static_cast<double>(span)});
  const groove::CycleRange range{t0, t0 + span, t0};
  ed_.setRanges(std::span<const groove::CycleRange>(&range, 1));
  if (s_.showsComposed()) {
    const GrooveStrip::Composed& c = s_.composed(s_.shownLayers());
    composed_.setScale(scale);
    composed_.setPad(10.0f);
    composed_.setComposed(c.period, c.nodes);
    composed_.setAxis(ed_.axis());
    composed_.setRanges(std::span<const groove::CycleRange>(&range, 1));
  }
}

void GrooveCurve::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const IRect r = rect();
  const IRect vis = intersect(r, ctx.clip);
  if (vis.empty()) return;
  DrawList& dl = ctx.dl;
  dl.pushClip(r.toRect());
  dl.addRectFilled(r.toRect(), th->arrangement.lane);
  if (const doc::GrooveSection* sec = s_.region()) {
    sync();
    // The beats, numbered.
    const TimeSignature sig = signatureAt(s_);
    const Ticks beat = ticksPerBeat(sig), span = curveSpan(s_);
    const int32_t perBar = std::max<int32_t>(1, sig.numerator);
    TextSystem* ts = ctx.res.uiFonts ? ctx.res.text : nullptr;
    for (Ticks t = 0, k = 0; beat > 0 && t < span; t += beat, ++k) {
      const float x = std::floor(ed_.axis().xOf(static_cast<double>(sec->range.start + t)));
      const bool strong = k % perBar == 0;
      dl.addRectFilled({x, static_cast<float>(r.y), x + 1.0f, static_cast<float>(r.bottom())}, strong ? th->grid.bar : th->grid.beat);
      if (ts != nullptr) {
        const FontId font = ctx.res.uiFonts->small;
        ts->draw(dl, font, {x + ctx.scale.px(4.0f), static_cast<float>(r.y) + std::round(static_cast<float>(ts->metrics(font).pixelSize))},
                 std::to_string(k % perBar + 1), th->text.secondary);
      }
    }
    if (s_.showsComposed())
      composed_.paint(dl, *th, withAlpha(th->accent.primary, 110), r, vis, groove::GrooveEditor::Look::Curve);
    ed_.paint(dl, *th, th->accent.primary, r, vis);
  }
  dl.addRectStroke(r.toRect(), th->arrangement.separator, 1.0f);
  dl.popClip();
}

bool GrooveCurve::onPointer(const PointerEvent& e) {
  if (!s_.region()) return false;
  switch (e.type) {
    case PointerType::Down:
      if (e.button != PointerButton::Left) return false;
      sync();
      if (ed_.beginDrag(e, rect())) {
        s_.beginGesture("Groove");
        markDirty();
      }
      return true;
    case PointerType::Move:
      if (!captured() || !ed_.dragging()) {
        sync();
        if (ed_.setHover(ed_.hitTest(e.pos, rect()))) markDirty();
        return false;
      }
      if (const std::optional<doc::Groove> g = ed_.updateDrag(e.pos, e.mods)) {
        s_.preview(asSwing(*g));
        requestFrame();
        char buf[96];
        std::snprintf(buf, sizeof buf, "Groove point at %.3f of the pattern%s", ed_.draggedFraction(), ed_.draggedSnapped() ? " (snapped; Shift: free)" : "");
        s_.status(buf);
        markDirty();
      }
      return true;
    case PointerType::Up:
      if (e.button != PointerButton::Left) return false;
      if (ed_.dragging()) {
        (void)ed_.endDrag();
        s_.endGesture(true);
        markDirty();
      }
      return true;
    default: return false;
  }
}

bool GrooveCurve::cancelDrag() {
  if (!ed_.dragging()) return false;
  ed_.cancelDrag();
  s_.endGesture(false);
  if (UiTree* t = tree(); t && t->captured() == this) t->releaseCapture();
  markDirty();
  return true;
}

void GrooveCurve::onCaptureLost() { (void)cancelDrag(); }

void GrooveCurve::onHoverChanged(bool hovered) {
  if (!hovered && ed_.setHover({})) markDirty();
  Control::onHoverChanged(hovered);
}

void GrooveCurve::onFrame(double) { s_.flush(); }

Cursor GrooveCurve::cursorAt(Vec2 p) const {
  if (!s_.region()) return Cursor::Inherit;
  if (ed_.dragging()) return Cursor::ResizeEW;
  sync();
  return ed_.hitTest(p, rect()).valid() ? Cursor::ResizeEW : Cursor::Arrow;
}

Vec2 GrooveCurve::nodePos(Ticks cycle, int node) const {
  const doc::GrooveSection* r = s_.region();
  if (r == nullptr) return {};
  sync();
  if (node < 0 || static_cast<size_t>(node) >= ed_.nodes().size()) return {};
  return {ed_.nodeX(r->range.start + cycle, node), ed_.phaseY(ed_.nodePhase(node), rect())};
}

// --- the envelope ----------------------------------------------------------------------------------------------------

namespace {
constexpr doc::ParamKind kKinds[3] = {doc::ParamKind::GrooveSwing, doc::ParamKind::GrooveHardness, doc::ParamKind::GrooveMode};
constexpr const char* kKindNames[3] = {"Swing", "Hardness", "Mode"};
}  // namespace

GrooveEnvelope::GrooveEnvelope(GrooveStrip& strip) : Control("envelope"), s_(strip) {
  setInfo("Vary Over Time", "The value across the highlighted bars. Click to add a point, drag to move it, double-click or "
                            "right-click to remove it. Points land on beats, Shift places them freely. The groove takes a new value each time "
                            "its pattern repeats.");
}

void GrooveEnvelope::setKind(doc::ParamKind k) {
  if (k == kind_) return;
  (void)cancelDrag();
  kind_ = k;
  refresh();
}

void GrooveEnvelope::refresh() {
  if (drag_ >= 0) return;
  pts_.clear();
  hover_ = -1;
  const doc::GrooveSection* r = s_.region();
  base_ = doc::ops::grooveParamValue(s_.shown(), kind_);
  if (r != nullptr)
    if (const doc::AutomationLane* l = s_.automation(kind_); l != nullptr && s_.automated(kind_))
      for (const doc::Breakpoint& b : l->points)
        if (b.tick >= r->range.start && b.tick < r->range.end) pts_.push_back(b);
  markDirty();
}

double GrooveEnvelope::lo() const { return kind_ == doc::ParamKind::GrooveMode ? 0.0 : kind_ == doc::ParamKind::GrooveSwing ? doc::grooveSwingOfPercent(-groove::kSwingPercentMax) : -1.0; }
double GrooveEnvelope::hi() const {
  if (kind_ == doc::ParamKind::GrooveMode) return std::max(1.0, static_cast<double>(doc::grooveModeCount(s_.shown().mos) - 1));
  return kind_ == doc::ParamKind::GrooveSwing ? doc::grooveSwingOfPercent(groove::kSwingPercentMax) : 1.0;
}

Vec2 GrooveEnvelope::posOf(double tick, double value) const {
  const doc::GrooveSection* r = s_.region();
  if (r == nullptr) return {};
  const float sc = tree() ? tree()->scale() : 1.0f, pad = std::round(7.0f * sc);
  const IRect b = rect();
  const double fx = (tick - static_cast<double>(r->range.start)) / static_cast<double>(std::max<Ticks>(1, r->range.end - r->range.start));
  const double fy = (value - lo()) / (hi() - lo());
  return {static_cast<float>(b.x) + pad + static_cast<float>(fx) * (static_cast<float>(b.w) - 2.0f * pad),
          static_cast<float>(b.bottom()) - pad - static_cast<float>(fy) * (static_cast<float>(b.h) - 2.0f * pad)};
}

double GrooveEnvelope::valueAt(float y, bool free) const {
  const float a = posOf(0.0, lo()).y, b = posOf(0.0, hi()).y;
  double v = lo() + std::clamp(static_cast<double>((y - a) / (b - a)), 0.0, 1.0) * (hi() - lo());
  if (kind_ == doc::ParamKind::GrooveMode) return std::round(v);
  if (free) return v;
  const double step = kind_ == doc::ParamKind::GrooveSwing ? doc::grooveSwingOfPercent(5.0) : 0.05;  // 5 % steps (Shift: free)
  return std::clamp(std::round(v / step) * step, lo(), hi());
}

Ticks GrooveEnvelope::tickAt(float x, bool free) const {
  const doc::GrooveSection* r = s_.region();
  if (r == nullptr) return 0;
  const float a = posOf(static_cast<double>(r->range.start), lo()).x, b = posOf(static_cast<double>(r->range.end), lo()).x;
  const Ticks len = r->range.end - r->range.start;
  Ticks t = static_cast<Ticks>(std::llround(std::clamp(static_cast<double>((x - a) / std::max(1.0f, b - a)), 0.0, 1.0) * static_cast<double>(len)));
  const Ticks beat = ticksPerBeat(signatureAt(s_));
  if (!free && beat > 0) t = (t + beat / 2) / beat * beat;
  return r->range.start + std::clamp<Ticks>(t, 0, len - 1);
}

int GrooveEnvelope::hit(Vec2 p) const {
  const float reach = 9.0f * (tree() ? tree()->scale() : 1.0f);
  int best = -1;
  float d2 = reach * reach;
  for (size_t i = 0; i < pts_.size(); ++i) {
    const Vec2 q = posOf(static_cast<double>(pts_[i].tick), static_cast<double>(pts_[i].value));
    const float dx = q.x - p.x, dy = q.y - p.y;
    if (dx * dx + dy * dy <= d2) {
      d2 = dx * dx + dy * dy;
      best = static_cast<int>(i);
    }
  }
  return best;
}

std::string GrooveEnvelope::valueText(double v) const {
  char buf[32];
  if (kind_ == doc::ParamKind::GrooveSwing) std::snprintf(buf, sizeof buf, "%.0f%%", doc::grooveSwingPercent(v));
  else if (kind_ == doc::ParamKind::GrooveMode) std::snprintf(buf, sizeof buf, "Mode %ld", std::lround(v) + 1);
  else std::snprintf(buf, sizeof buf, "%.2f", v);
  return buf;
}

void GrooveEnvelope::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  const doc::GrooveSection* sec = s_.region();
  if (!th) return;
  const IRect r = rect();
  DrawList& dl = ctx.dl;
  dl.pushClip(r.toRect());
  dl.addRectFilled(r.toRect(), th->arrangement.lane);
  if (sec != nullptr) {
    const TimeSignature sig = signatureAt(s_);
    const Ticks bar = std::max<Ticks>(1, ticksPerBar(sig)), beat = std::max<Ticks>(1, ticksPerBeat(sig));
    const Ticks len = sec->range.end - sec->range.start;
    const Ticks step = len / beat <= 64 ? beat : bar * std::max<Ticks>(1, len / bar / 64);
    TextSystem* ts = ctx.res.uiFonts ? ctx.res.text : nullptr;
    const doc::Snapshot& p = s_.viewContext().doc();
    float lastText = -1e9f;
    for (Ticks t = 0; t < len; t += step) {
      const float x = std::floor(posOf(static_cast<double>(sec->range.start + t), lo()).x);
      const bool strong = t % bar == 0;
      dl.addRectFilled({x, static_cast<float>(r.y), x + 1.0f, static_cast<float>(r.bottom())}, strong ? th->grid.bar : th->grid.beat);
      if (strong && ts != nullptr && p && x - lastText > ctx.scale.px(28.0f)) {
        lastText = x;
        const FontId font = ctx.res.uiFonts->small;
        ts->draw(dl, font, {x + ctx.scale.px(3.0f), static_cast<float>(r.y) + std::round(static_cast<float>(ts->metrics(font).pixelSize))},
                 std::to_string(p->timeline->sigMap.ticksToBarBeat(sec->range.start + t).bar + 1), th->text.secondary);
      }
    }
    if (kind_ != doc::ParamKind::GrooveMode) {  // no swing / even steps
      const float y = std::floor(posOf(0.0, 0.0).y);
      dl.addRectFilled({static_cast<float>(r.x), y, static_cast<float>(r.right()), y + 1.0f}, th->grid.bar);
    }
    const Rgba col = pts_.empty() ? mulAlpha(th->accent.primary, 0.55f) : th->accent.primary;
    std::vector<Vec2> line;
    if (pts_.empty()) {
      line = {posOf(static_cast<double>(sec->range.start), base_), posOf(static_cast<double>(sec->range.end), base_)};
    } else {
      line.push_back({posOf(static_cast<double>(sec->range.start), lo()).x, posOf(0.0, static_cast<double>(pts_.front().value)).y});
      for (size_t i = 0; i < pts_.size(); ++i) {
        line.push_back(posOf(static_cast<double>(pts_[i].tick), static_cast<double>(pts_[i].value)));
        if (i + 1 < pts_.size() && pts_[i].curve != 0.0f)  // (a curve drawn on the track's own lane)
          for (int k = 1; k < 12; ++k) {
            const double t = static_cast<double>(pts_[i].tick) + static_cast<double>(pts_[i + 1].tick - pts_[i].tick) * k / 12.0;
            line.push_back(posOf(t, pq::evalAutomation(std::span<const doc::Breakpoint>(pts_), t, 0.0)));
          }
      }
      line.push_back({posOf(static_cast<double>(sec->range.end), lo()).x, posOf(0.0, static_cast<double>(pts_.back().value)).y});
    }
    strokePolyline(dl, line, col, std::max(1.0f, 1.5f * ctx.scale.factor));
    const float dot = std::max(3.0f, 3.5f * ctx.scale.factor);
    const int hot = drag_ >= 0 ? drag_ : hover_;
    for (size_t i = 0; i < pts_.size(); ++i) {
      const Vec2 c = posOf(static_cast<double>(pts_[i].tick), static_cast<double>(pts_[i].value));
      if (static_cast<int>(i) == hot) dl.addCircleStroke(c, dot + 2.5f * ctx.scale.factor, th->text.primary, 1.0f);
      dl.addCircleFilled(c, dot, col);
    }
    if (ts != nullptr) {
      const FontId font = ctx.res.uiFonts->small;
      const float lh = std::round(static_cast<float>(ts->metrics(font).pixelSize));
      if (hot >= 0 && static_cast<size_t>(hot) < pts_.size()) {
        const doc::Breakpoint& b = pts_[static_cast<size_t>(hot)];
        const Vec2 c = posOf(static_cast<double>(b.tick), static_cast<double>(b.value));
        const std::string t = valueText(static_cast<double>(b.value));
        const float w = static_cast<float>(ts->measure(font, t));
        const float x = std::min(c.x + 2.5f * dot, static_cast<float>(r.right()) - w - 4.0f);
        ts->draw(dl, font, {std::round(x), std::round(std::max(c.y - dot, static_cast<float>(r.y) + lh))}, t, th->text.primary);
      } else if (pts_.empty()) {
        const std::string t = kind_ == doc::ParamKind::GrooveMode && !s_.shown().mos.on() ? "Pick an uneven pattern first: a plain one has a single mode"
                              : kind_ == doc::ParamKind::GrooveHardness && !s_.shown().mos.on() ? "Pick an uneven pattern first: a plain one has no hardness"
                                                                                                : "Click to add a point";
        const float w = static_cast<float>(ts->measure(font, t));
        ts->draw(dl, font, {std::round(static_cast<float>(r.x) + 0.5f * (static_cast<float>(r.w) - w)), static_cast<float>(r.bottom()) - std::round(6.0f * ctx.scale.factor)}, t, th->text.secondary);
      }
    }
  }
  dl.addRectStroke(r.toRect(), th->arrangement.separator, 1.0f);
  dl.popClip();
}

void GrooveEnvelope::commit() {
  std::vector<doc::Breakpoint> pts = pts_;  // (refresh() re-reads pts_ while the edit is made)
  if (pts.size() == 2 && pts[0].value == pts[1].value && static_cast<double>(pts[0].value) == static_cast<double>(static_cast<float>(base_))) pts.clear();  // back to one value
  (void)s_.setAutomationCurve(kind_, pts);
  refresh();
}

bool GrooveEnvelope::onPointer(const PointerEvent& e) {
  if (!s_.region()) return false;
  const bool free = (e.mods & mod::kShift) != mod::kNone;
  switch (e.type) {
    case PointerType::Down: {
      const int h = hit(e.pos);
      if (h >= 0 && (e.button == PointerButton::Right || (e.button == PointerButton::Left && e.clickCount == 2))) {
        pts_.erase(pts_.begin() + h);
        commit();
        return true;
      }
      if (e.button != PointerButton::Left) return e.button == PointerButton::Right;
      if (kind_ != doc::ParamKind::GrooveSwing && !s_.shown().mos.on()) return true;  // (the lane says why)
      drag_ = h;
      if (h < 0) {
        doc::Breakpoint b;
        b.tick = tickAt(e.pos.x, free);
        b.value = static_cast<float>(valueAt(e.pos.y, free));
        // The first point leaves the value as it is at the range's ends, so the click makes a visible shape.
        if (pts_.empty()) {
          const doc::GrooveSection* r = s_.region();
          doc::Breakpoint a = b;
          a.value = static_cast<float>(base_);
          a.tick = r->range.start;
          if (b.tick != a.tick) pts_.push_back(a);
          a.tick = r->range.end - 1;
          if (b.tick != a.tick) pts_.push_back(a);
        }
        const auto at = std::upper_bound(pts_.begin(), pts_.end(), b.tick, [](Ticks t, const doc::Breakpoint& x) { return t < x.tick; });
        drag_ = static_cast<int>(pts_.insert(at, b) - pts_.begin());
      }
      markDirty();
      return true;
    }
    case PointerType::Move:
      if (drag_ < 0) {
        if (const int h = hit(e.pos); h != hover_) {
          hover_ = h;
          markDirty();
        }
        return false;
      }
      {
        doc::Breakpoint& b = pts_[static_cast<size_t>(drag_)];
        // Between its neighbours, so the order never changes.
        const doc::GrooveSection* r = s_.region();
        const Ticks a = drag_ > 0 ? pts_[static_cast<size_t>(drag_) - 1].tick : r->range.start;
        const Ticks z = static_cast<size_t>(drag_) + 1 < pts_.size() ? pts_[static_cast<size_t>(drag_) + 1].tick : r->range.end - 1;
        b.tick = std::clamp(tickAt(e.pos.x, free), a, std::max(a, z));
        b.value = static_cast<float>(valueAt(e.pos.y, free));
        s_.status(std::string("Groove ") + (kind_ == doc::ParamKind::GrooveSwing ? "Swing " : kind_ == doc::ParamKind::GrooveHardness ? "Hardness " : "") +
                  valueText(static_cast<double>(b.value)));
        markDirty();
      }
      return true;
    case PointerType::Up:
      if (e.button != PointerButton::Left) return false;
      if (drag_ >= 0) {
        hover_ = drag_ = -1;
        commit();
      }
      return true;
    default: return false;
  }
}

bool GrooveEnvelope::cancelDrag() {
  if (drag_ < 0) return false;
  drag_ = -1;
  if (UiTree* t = tree(); t && t->captured() == this) t->releaseCapture();
  refresh();
  return true;
}

void GrooveEnvelope::onCaptureLost() { (void)cancelDrag(); }

void GrooveEnvelope::onHoverChanged(bool hovered) {
  if (!hovered && hover_ >= 0) {
    hover_ = -1;
    markDirty();
  }
  Control::onHoverChanged(hovered);
}

Cursor GrooveEnvelope::cursorAt(Vec2 p) const { return drag_ >= 0 || hit(p) >= 0 ? Cursor::Move : Cursor::Crosshair; }

// --- a row ----------------------------------------------------------------------------------------------------------

namespace {

ValueSpec swingSpec(double max) {
  ValueSpec s;
  s.min = -max;
  s.max = max;
  s.def = 0.0;
  s.step = 1.0;
  s.keyStep = 1.0;
  s.dragPixels = 200.0;
  s.decimals = 0;
  s.unit = "%";
  return s;
}

void runMode(GrooveStrip& s, int32_t mode, groove::GrooveCircle::Gesture g) {
  using G = groove::GrooveCircle::Gesture;
  if (!s.gestureOpen()) s.beginGesture("Groove Mode");
  if (g == G::Cancel) {
    s.endGesture(false);
  } else {
    s.preview(doc::grooveSetRotation(s.shown(), mode));
    if (g == G::Commit) s.endGesture(true);
  }
}

void bindPlayhead(groove::GrooveCircle& c, ViewContext& ctx) {
  c.playhead = [&ctx]() -> std::optional<Ticks> {
    const PlayheadSnapshot p = ctx.transport().shownPlayhead();
    return p.playing ? std::optional<Ticks>(p.tick) : std::nullopt;
  };
  c.stoppedAt = [&ctx] { return ctx.transport().shownPlayhead().tick; };
}

constexpr float kRowTextW = 176.0f, kRowNameW = 124.0f, kRowValueW = 38.0f;  // logical px

}  // namespace

GrooveRow::GrooveRow(GrooveStrip& strip, size_t index) : Control("groove-row-" + std::to_string(index)), s_(strip), i_(index) {
  setLayout(LayoutKind::Custom);
  setInfo("Groove in the Selection", "One of the different grooves the highlighted bars play, and the tracks that play it. Its swing and its circle "
                                     "work right here; click it for the rest of its controls. Only its own tracks and bars change.");
  setFocusable(false);
  circle_ = &add<groove::GrooveCircle>("circle");
  circle_->setCompact(true);
  bindPlayhead(*circle_, s_.viewContext());
  circle_->onMode = [this](int32_t mode, groove::GrooveCircle::Gesture g) {
    s_.focus(i_);
    runMode(s_, mode, g);
    s_.refresh();
  };
  swing_ = &add<Fader>("swing", swingSpec(groove::kSwingPercentMax), Fader::Orientation::Horizontal);
  swing_->setInfo("Swing", "How late (or, to the left, early) every second step plays in this groove. Its other settings are below once the "
                           "row is picked.");
  swing_->setWheelAdjusts(false);  // the wheel scrolls the list
  swing_->onGestureBegin = [this] {
    s_.focus(i_);
    s_.beginGesture("Groove Swing");
  };
  swing_->onChange = [this](double v) {
    if (!s_.gestureOpen()) return;
    s_.preview(groove::withSwingPercent(s_.gestureBase(), v));
    char buf[32];
    std::snprintf(buf, sizeof buf, "Swing %+.0f %%", v);
    s_.status(buf);
  };
  swing_->onGestureEnd = [this] { s_.endGesture(true); };
  swing_->onGestureCancel = [this] { s_.endGesture(false); };
}

void GrooveRow::refresh(bool open) {
  if (i_ >= s_.groups().size()) return;
  const GrooveGroup& g = s_.groups()[i_];
  const doc::GrooveLayers l = s_.layersOf(i_);
  const doc::GrooveLayer which = s_.groupLayer(i_);
  const Ticks start = g.pieces.front().range.start;
  const doc::Snapshot& p = s_.viewContext().doc();
  const TimeSignature sig = p ? p->timeline->sigMap.signatureAt(start) : TimeSignature{};
  circle_->setGroove(l, which, start, ticksPerBeat(sig), ticksPerBar(sig), true);
  const double v = std::round(groove::swingPercentOf(doc::grooveLayer(l, which)));
  if (!swing_->inGesture()) swing_->setValue(v);
  tracks_ = s_.tracksOf(i_);
  bars_ = s_.barsOf(i_);
  name_ = l == g.layers ? g.label : grooveMarkLabel(l) + (g.varies ? " \xC2\xB7 varies" : "");
  value_ = std::to_string(std::lround(v)) + "%";
  on_ = s_.focused() == i_;
  open_ = on_ && open;
  colour_ = g.colour;
  markDirty();
}

void GrooveRow::arrange(LayoutPass& pass) {
  const IRect r = rect();
  const int32_t pad = pass.px(4.0f), x = r.x + pass.px(8.0f + kRowTextW), d = std::max(0, r.h - 2 * pad);
  pass.place(*circle_, {x, r.y + pad, d, d});
  const int32_t fx = x + d + pass.px(8.0f + kRowNameW), fh = pass.px(16.0f);
  pass.place(*swing_, {fx, r.y + (r.h - fh) / 2, std::max(0, r.right() - pass.px(kRowValueW + 6.0f) - fx), fh});
}

void GrooveRow::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const Rect r = rect().toRect();
  const float s = ctx.scale.factor;
  ctx.dl.addRectFilled(r, on_ ? withAlpha(colour_, 46) : withAlpha(th->text.primary, hovered() ? 20 : 9));
  ctx.dl.addRectFilled({r.x0, r.y0, r.x0 + std::round(4.0f * s), r.y1}, colour_);
  if (ctx.res.text == nullptr || ctx.res.uiFonts == nullptr) return;
  TextSystem& ts = *ctx.res.text;
  const FontId strong = ctx.res.uiFonts->bodyStrong, small = ctx.res.uiFonts->small;
  auto cap = [&](FontId f) { return std::round(0.727f * static_cast<float>(ts.metrics(f).pixelSize)); };
  auto line = [&](FontId f, const std::string& t, float x0, float x1, float mid, Rgba c) {
    const Vec2 at{std::round(x0), std::round(mid + 0.5f * cap(f))};
    const int32_t w = static_cast<int32_t>(x1 - x0);
    if (ts.measure(f, t) <= w) {
      ts.draw(ctx.dl, f, at, t, c);
      return;
    }
    std::string cut = t;  // (rare: a long list of tracks)
    while (!cut.empty() && ts.measure(f, cut + "\xE2\x80\xA6") > w) {
      while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80) cut.pop_back();
      if (!cut.empty()) cut.pop_back();
    }
    ts.draw(ctx.dl, f, at, cut + "\xE2\x80\xA6", c);
  };
  {  // the fold triangle: right (closed), down (its controls are open)
    const float cx = r.x0 + std::round(13.0f * s), cy = 0.5f * (r.y0 + r.y1), h = 3.5f * s;
    const Rgba c = on_ || hovered() ? th->text.primary : th->text.secondary;
    if (open_) ctx.dl.addTriangleFilled({cx - h, cy - 0.6f * h}, {cx + h, cy - 0.6f * h}, {cx, cy + 0.8f * h}, c);
    else ctx.dl.addTriangleFilled({cx - 0.6f * h, cy - h}, {cx + 0.8f * h, cy}, {cx - 0.6f * h, cy + h}, c);
  }
  const float x = r.x0 + std::round(22.0f * s), xe = r.x0 + std::round((kRowTextW + 4.0f) * s), mid = 0.5f * (r.y0 + r.y1), d = std::round(8.0f * s);
  line(strong, tracks_, x, xe, mid - d, th->text.primary);
  line(small, bars_, x, xe, mid + d, th->text.secondary);
  const float nx = static_cast<float>(circle_->rect().right()) + std::round(10.0f * s);
  line(small, name_, nx, static_cast<float>(swing_->rect().x) - std::round(6.0f * s), mid, on_ ? th->text.primary : th->text.secondary);
  const float vw = static_cast<float>(ts.measure(small, value_));
  line(small, value_, r.x1 - std::round(6.0f * s) - vw, r.x1, mid, th->text.primary);
}

bool GrooveRow::onPointer(const PointerEvent& e) {
  if (e.type != PointerType::Down || e.button != PointerButton::Left) return false;
  if (onPick) onPick(i_);
  return true;
}

// --- the window ------------------------------------------------------------------------------------------------------

GrooveWindow::GrooveWindow(GrooveStrip& strip, std::shared_ptr<GrooveStrip*> owner)
    : FloatingWindow("groove-window", "Groove", kMinW, kMinH), s_(strip), owner_(std::move(owner)), host_(std::make_unique<StripHost>(strip)) {
  closeButton().setTooltip("Close (G or Esc; the groove stays)");
  reach_ = &add<Widget>("reach");
  reach_->setLayout(LayoutKind::Row);
  reach_->setGap(6);
  reach_->setAlign(Align::Start, Align::Center);
  reachText_ = &reach_->add<Label>("text", "", FontRoleId::Small, TextTone::Primary);
  reachText_->setWidth(Length::flex(1));
  reachAct_ = &reach_->add<Button>("act", "");
  reachAct_->setSize(Length::fixed(112), Length::fixed(20));
  reachAct_->setFocusable(false);
  reachAct_->onClick = [this] { (void)s_.reachAct(); };
  scroll_ = &add<ScrollView>("grooves", false, true);
  list_ = &scroll_->add<Widget>("list");
  list_->setLayout(LayoutKind::Column);
  list_->setGap(static_cast<int32_t>(kRowGap));
  bar_ = &add<Scrollbar>("grooves-bar", *scroll_, Scrollbar::Axis::Vertical);
  all_ = &add<Widget>("all");
  all_->setLayout(LayoutKind::Row);
  all_->setGap(6);
  all_->setAlign(Align::Start, Align::Center);
  all_->add<Label>("caption", "All grooves", FontRoleId::Small, TextTone::Secondary).setWidth(Length::fixed(66));
  allSwing_ = &all_->add<Fader>("all-swing", swingSpec(groove::kSwingPercentMax), Fader::Orientation::Horizontal);
  allSwing_->setSize(Length::flex(1), Length::fixed(16));
  allSwing_->setInfo("Swing All", "Moves the swing of every groove in the list by the same amount, so each keeps its own shape. Straight "
                                  "stretches stay straight. It returns to the middle when let go. One undo step.");
  allValue_ = &all_->add<Label>("all-value", "+0", FontRoleId::Small, TextTone::Primary, TextAlign::Right);
  allValue_->setWidth(Length::fixed(34));
  auto showAll = [this](double v) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%+.0f", v);
    allValue_->setText(buf);
  };
  allSwing_->onGestureBegin = [this] { s_.beginAllSwing(); };
  allSwing_->onChange = [this, showAll](double v) {
    s_.previewAllSwing(v);
    showAll(v);
    char buf[40];
    std::snprintf(buf, sizeof buf, "Every groove's swing %+.0f %%", v);
    s_.status(buf);
  };
  auto endAll = [this, showAll](bool keep) {
    s_.endGesture(keep);
    allSwing_->setValue(0.0);
    showAll(0.0);
  };
  allSwing_->onGestureEnd = [endAll] { endAll(true); };
  allSwing_->onGestureCancel = [endAll] { endAll(false); };
  auto& same = all_->add<Button>("same", "Make All the Same");
  same.setSize(Length::fixed(124), Length::fixed(20));
  same.setFocusable(false);
  same.setInfo("Make All the Same", "Plays the picked groove on every highlighted track and bar, in place of the others. One undo step.");
  same.onClick = [this] { (void)s_.makeSame(); };

  curve_ = &add<GrooveCurve>(s_);

  spans_ = &add<Widget>("spans");
  spans_->setLayout(LayoutKind::Row);
  spans_->setGap(2);
  spans_->setAlign(Align::Start, Align::Center);
  auto& caption = spans_->add<Label>("caption", "Pattern", FontRoleId::Small, TextTone::Secondary);
  caption.setWidth(Length::fixed(46));
  for (int32_t i = 0; i < groove::kPeriodCount; ++i) {
    span_[i] = &spans_->add<Toggle>("span-" + std::to_string(i), groove::kPeriodNames[i], ToggleStyle::Accent, false);
    span_[i]->setSize(Length::fixed(48), Length::fixed(18));
    span_[i]->setFocusable(false);
    span_[i]->setInfo("Pattern Length", "How long the pattern is before it repeats. Beat shapes the inside of every beat (swing); "
                                        "Bar, 2 Bars and 4 Bars shape where the beats themselves fall. Both can be on: the "
                                        "beat pattern then plays inside the bar pattern (the inner ring).");
    span_[i]->onToggle = [this, i](bool) {
      (void)s_.setPeriod(static_cast<GrooveStrip::Period>(i));
      refresh();
    };
  }

  circle_ = &add<groove::GrooveCircle>("circle");
  ViewContext& ctx = s_.viewContext();
  bindPlayhead(*circle_, ctx);
  circle_->onMode = [this](int32_t mode, groove::GrooveCircle::Gesture g) { onMode(mode, g); };
  // BR22.L: a marker's drag is the curve's node drag (GrooveEditor: its snapping and limits), the circle saying where the
  // pointer is in the cycle.
  circle_->onMarker = [this, ed = std::make_shared<groove::GrooveEditor>()](groove::GrooveCircle::MarkerPhase phase, const groove::GrooveCircle::MarkerAt& at,
                                                                             const PointerEvent& e) {
    using P = groove::GrooveCircle::MarkerPhase;
    if (phase == P::Begin) {
      if (s_.region() == nullptr || s_.gestureOpen()) return false;
      ed->setScale(tree() != nullptr ? tree()->scale() : 1.0f);
      ed->setGroove(s_.shown());
      if (!ed->beginDragAt(e, {at.node, s_.region()->range.start}, at.tick)) return false;
      s_.beginGesture("Groove");
      return true;
    }
    if (!ed->dragging()) return false;
    if (phase == P::Move) {
      const std::optional<doc::Groove> g = ed->updateDragAt(e.pos, at.tick, at.pxPerTick, e.mods);
      if (!g) return true;
      s_.preview(asSwing(*g));
      curve_->requestFrame();  // (its frame flushes the preview)
      char buf[96];
      std::snprintf(buf, sizeof buf, "Groove point at %.3f of the pattern%s", ed->draggedFraction(), ed->draggedSnapped() ? " (snapped; Shift: free)" : "");
      s_.status(buf);
      return true;
    }
    if (phase == P::End) (void)ed->endDrag();
    else ed->cancelDrag();
    s_.endGesture(phase == P::End);
    return true;
  };
  controls_ = &add<groove::Controls>(*host_, groove::Controls::Style::Panel);

  envelope_ = &add<GrooveEnvelope>(s_);
  envelope_->setVisible(false);
  kinds_ = &add<Widget>("kinds");
  kinds_->setLayout(LayoutKind::Column);
  kinds_->setGap(2);
  kinds_->setVisible(false);
  for (int i = 0; i < 3; ++i) {
    kind_[i] = &kinds_->add<Toggle>("kind-" + std::to_string(i), kKindNames[i], ToggleStyle::Accent, i == 0);
    kind_[i]->setSize(Length::fixed(64), Length::fixed(18));
    kind_[i]->setFocusable(false);
    kind_[i]->setInfo(kKindNames[i], "Which value the curve beside it changes over the highlighted bars. Hardness and Mode need an "
                                     "uneven pattern (one of the L / s tiles).");
    kind_[i]->onToggle = [this, i](bool) {
      envelope_->setKind(kKinds[i]);
      refresh();
    };
  }

  footer_ = &add<Widget>("footer");
  footer_->setLayout(LayoutKind::Row);
  footer_->setGap(6);
  footer_->setAlign(Align::Start, Align::Center);
  vary_ = &footer_->add<Toggle>("vary", "Vary Over Time", ToggleStyle::Accent, false);
  vary_->setSize(Length::fixed(100), Length::fixed(20));
  vary_->setFocusable(false);
  vary_->setInfo("Vary Over Time", "Shows a curve that changes swing, hardness or mode across the highlighted bars.");
  vary_->onToggle = [this](bool on) { setVarying(on); };
  automation_ = &footer_->add<Toggle>("automation", "Move Automation", ToggleStyle::Accent, false);
  automation_->setSize(Length::fixed(108), Length::fixed(20));
  automation_->setFocusable(false);
  automation_->setInfo("Move Automation", "On: the tracks' automation plays with the groove, like their notes and audio. Off: it "
                                                "plays where it is written.");
  automation_->setTooltip("Automation follows the groove too");
  automation_->onToggle = [this](bool on) {
    (void)s_.setAutomation(on);
    refresh();
  };
  hint_ = &footer_->add<Label>("hint", "Click a groove for its curve and all its controls", FontRoleId::Small, TextTone::Secondary);
  hint_->setWidth(Length::flex(1));
  hint_->setVisible(false);
  footer_->add<Widget>("space").setWidth(Length::flex(1));
  remove_ = &footer_->add<Button>("remove", "Remove Groove");
  remove_->setSize(Length::fixed(100), Length::fixed(20));
  remove_->setFocusable(false);
  remove_->setInfo("Remove Groove", "Plays the selected range straight again on these tracks. One undo step.");
  remove_->onClick = [this] { (void)s_.removeGroove(); };
  auto& done = footer_->add<Button>("done", "Done");
  done.setSize(Length::fixed(64), Length::fixed(20));
  done.setFocusable(false);
  done.setInfo("Done", "Closes the window. Every change is already applied (Ctrl+Z undoes one at a time).");
  done.onClick = [this] { s_.close(); };
  viewSub_ = ctx.observe([this](uint32_t bits) {
    if (!(bits & view_change::kTransport)) return;
    circle_->transportChanged();
    for (size_t i = 0; i < shownRows_; ++i) rows_[i]->circle().transportChanged();
  });
}

GrooveWindow::~GrooveWindow() = default;

void GrooveWindow::refresh() {
  const doc::GrooveSection* r = s_.region();
  if (r == nullptr) return;
  refreshRows();
  refreshReach();
  const std::string t = "Groove   " + (shownRows_ != 0 ? std::to_string(shownRows_) + " in the selection" : s_.trackLabel() + " \xC2\xB7 " + s_.rangeLabel());
  if (t != title()) setTitle(t);
  const TimeSignature sig = signatureAt(s_);
  circle_->setGroove(s_.shownLayers(), s_.layer(), r->range.start, ticksPerBeat(sig), ticksPerBar(sig), true);
  const std::optional<GrooveStrip::Period> p = s_.periodChoice();
  for (int32_t i = 0; i < groove::kPeriodCount; ++i) span_[i]->setOn(p && static_cast<int32_t>(*p) == i);
  automation_->setOn(r->warpsAutomation);
  controls_->refresh();
  remove_->setEnabled(!s_.groups()[s_.focused()].straight);
  bool any = false;
  for (int i = 0; i < 3; ++i) {
    const bool moves = s_.automated(kKinds[i]);
    any = any || moves;
    kind_[i]->setOn(envelope_->kind() == kKinds[i]);
  }
  if (any && !varying_ && r->range.start != shownFor_) setVarying(true);  // a groove that already varies says so
  shownFor_ = r->range.start;
  envelope_->refresh();
  curve_->markDirty();
}

void GrooveWindow::refreshReach() {
  const GrooveStrip::Reach& r = s_.reach();
  reachText_->setText(r.text);
  reachAct_->setVisible(!r.button.empty());
  if (r.button.empty() || r.button == reachAct_->text()) return;
  reachAct_->setText(r.button);
  reachAct_->setInfo(r.button, r.help);
}

size_t GrooveWindow::visibleRows() const noexcept {
  // Four at most, and with the details open no more than leave the window on screen.
  size_t n = std::min(shownRows_, kShownRows);
  if (const OverlayLayer* l = OverlayLayer::of(*this); l != nullptr && detail()) {
    const float room = static_cast<float>(l->rect().h) / (tree() ? tree()->scale() : 1.0f) - detailH_ - (varying_ ? kEnvelopeH : 0.0f) - kAllH - 16.0f;
    while (n > 2 && static_cast<float>(n) * (rowHeight() + kRowGap) > room) --n;
  }
  return n;
}

float GrooveWindow::rowHeight() const noexcept { return shownRows_ <= 2 ? 60.0f : shownRows_ == 3 ? 50.0f : 42.0f; }

float GrooveWindow::listHeight() const noexcept {
  return shownRows_ == 0 ? 0.0f : static_cast<float>(visibleRows()) * (rowHeight() + kRowGap) - kRowGap + kAllH + 2.0f * 8.0f;
}

void GrooveWindow::refreshRows() {
  const size_t n = s_.groups().size() > 1 ? s_.groups().size() : 0;
  while (rows_.size() < n) {
    rows_.push_back(&list_->add<GrooveRow>(s_, rows_.size()));
    rows_.back()->onPick = [this](size_t i) {
      const bool again = detail_ && s_.focused() == i;
      s_.focus(i);
      setDetail(!again);
    };
    if (tree() != nullptr) rows_.back()->circle().start();
  }
  if (n != shownRows_) {
    if (shownRows_ == 0 || n == 0) detail_ = false;  // several: the list alone first
    shownRows_ = n;
    for (size_t i = 0; i < rows_.size(); ++i) {
      rows_[i]->setVisible(i < n);
      rows_[i]->setSize(Length::flex(1), Length::fixed(rowHeight()));
    }
    list_->setHeight(Length::fixed(std::max(0.0f, static_cast<float>(n) * (rowHeight() + kRowGap) - kRowGap)));
    shownFocus_ = n;
    place();
  }
  if (n != 0 && std::exchange(shownFocus_, s_.focused()) != s_.focused()) {  // the picked one in view
    const float sc = tree() ? tree()->scale() : 1.0f, top = static_cast<float>(s_.focused()) * (rowHeight() + kRowGap);
    const int32_t a = static_cast<int32_t>(std::floor(top * sc)), b = static_cast<int32_t>(std::ceil((top + rowHeight()) * sc));
    const int32_t view = static_cast<int32_t>(std::lround((static_cast<float>(visibleRows()) * (rowHeight() + kRowGap) - kRowGap) * sc));
    scroll_->scrollTo(0, std::clamp(scroll_->scrollY(), b - view, std::max(a, b - view)));
  }
  for (size_t i = 0; i < n; ++i) rows_[i]->refresh(detail());
}

void GrooveWindow::setDetail(bool on) {
  if (detail_ == on) return;
  detail_ = on;
  place();
  s_.refresh();
}

void GrooveWindow::setVarying(bool on) {
  if (on == varying_) return;
  varying_ = on;
  vary_->setOn(on);
  place();
}

void GrooveWindow::place() {
  const bool all = detail();
  scroll_->setVisible(shownRows_ != 0);
  bar_->setVisible(shownRows_ > visibleRows());
  all_->setVisible(shownRows_ != 0);
  for (Widget* w : std::initializer_list<Widget*>{curve_, spans_, circle_, controls_, vary_, automation_, remove_}) w->setVisible(all);
  hint_->setVisible(!all);
  envelope_->setVisible(all && varying_);
  kinds_->setVisible(all && varying_);
  const float extra = listHeight() + (all && varying_ ? kEnvelopeH : 0.0f), list = kTitleH + 4.0f + kReachH + listHeight() + 20.0f + 10.0f;
  Geometry g = geometry();
  setMinHeight(all ? kMinH + extra : list);
  g.h = all ? detailH_ + extra : list;
  if (const OverlayLayer* l = OverlayLayer::of(*this); l != nullptr && l->rect().h > 0) {
    const float h = static_cast<float>(l->rect().h) / (tree() ? tree()->scale() : 1.0f);
    g.y = gGroovePos ? std::min(gGroovePos->y, h - g.h) : h - g.h - 30.0f;  // (above the status bar)
    g.y = std::max(0.0f, g.y);
  }
  setGeometry(g);
  invalidateArrange();
}

void GrooveWindow::userPlaced() {
  gGroovePos = Vec2{geometry().x, geometry().y};
  if (detail()) detailH_ = std::max(kMinH, geometry().h - listHeight() - (varying_ ? kEnvelopeH : 0.0f));
}

void GrooveWindow::onMode(int32_t mode, groove::GrooveCircle::Gesture g) {
  runMode(s_, mode, g);
  refresh();
}

bool GrooveWindow::onKey(const KeyEvent& e) {
  if (e.down && e.key == key::kEscape && (curve_->cancelDrag() || envelope_->cancelDrag())) return true;
  // The arrangement's groove keys, with the focus here (Ctrl+C, X, V; Delete), and Ctrl+E (BR23.A: the click that
  // opened the window placed the marker it cuts at).
  if (e.down) {
    const uint32_t chord = e.mods & mod::kChordMask;
    const char* id = chord == mod::kCtrl && e.key == 'c'   ? "arrangement.copy"
                     : chord == mod::kCtrl && e.key == 'x' ? "arrangement.cut"
                     : chord == mod::kCtrl && e.key == 'v' ? "arrangement.paste"
                     : chord == mod::kCtrl && e.key == 'e' ? "arrangement.split"
                     : chord == mod::kNone && e.key == key::kDelete ? "arrangement.delete"
                                                                    : nullptr;
    if (id != nullptr) {
      const ActionRegistry& a = s_.viewContext().actions();
      if (const ActionIndex i = a.find(id); i != kNoAction && a.enabled(i)) (void)a.invoke(i);
      return true;
    }
  }
  if (e.down && e.key == 'g' && (e.mods & mod::kChordMask) == mod::kNone) {  // (the arrangement's G, with the focus here)
    s_.close();
    return true;
  }
  return FloatingWindow::onKey(e);
}

InfoText GrooveWindow::info() const {
  return {"Groove", "Shapes when the selected clips play: swing, or uneven patterns. It applies to the highlighted tracks and bars only "
                    "and shows as a coloured line on them; select something else and the window follows. The notes themselves stay as "
                    "written, so the groove can be changed or removed at any time."};
}

void GrooveWindow::arrangeBody(LayoutPass& pass, const IRect& b) {
  const int32_t m = pass.px(12.0f), gap = pass.px(8.0f), row = pass.px(20.0f);
  const IRect in{b.x + m, b.y + pass.px(4.0f), std::max(0, b.w - 2 * m), std::max(0, b.h - pass.px(4.0f) - pass.px(10.0f))};
  const int32_t controlsH = pass.px(groove::Controls::kPanelHeight);
  const int32_t envH = varying_ ? pass.px(kEnvelopeH) - gap : 0;
  const int32_t rest = std::max(0, in.h - (shownRows_ != 0 ? pass.px(listHeight()) : 0) - 3 * row - 4 * gap - (varying_ ? envH + gap : 0));
  const int32_t lowH = std::max(controlsH, static_cast<int32_t>(std::lround(static_cast<double>(rest) * 0.68)));
  const int32_t curveH = std::max(0, rest - lowH);
  int32_t y = in.y;
  pass.place(*reach_, {in.x, y, in.w, row});
  y += row + gap;
  if (shownRows_ != 0) {
    const int32_t allH = pass.px(kAllH), listH = pass.px(listHeight()) - allH - 2 * gap;
    const int32_t sb = shownRows_ > visibleRows() ? pass.px(10.0f) : 0;
    pass.place(*scroll_, {in.x, y, in.w - sb, listH});
    pass.place(*bar_, {in.right() - sb, y, sb, listH});
    y += listH + gap;
    pass.place(*all_, {in.x, y, in.w, allH});
    y += allH + gap;
  }
  if (!detail()) {
    pass.place(*footer_, {in.x, in.bottom() - row, in.w, row});
    return;
  }
  pass.place(*curve_, {in.x, y, in.w, curveH});
  y += curveH + gap;
  pass.place(*spans_, {in.x, y, in.w, row});
  y += row + gap;
  const int32_t left = std::clamp(lowH, 0, in.w / 2);
  pass.place(*circle_, {in.x, y, left, lowH});
  pass.place(*controls_, {in.x + left + 2 * gap, y + std::max(0, (lowH - controlsH) / 2), std::max(0, in.w - left - 2 * gap), controlsH});
  if (varying_) {
    const int32_t ky = y + lowH + gap, kw = pass.px(64.0f);
    pass.place(*kinds_, {in.x, ky + pass.px(4.0f), kw, envH - pass.px(4.0f)});
    pass.place(*envelope_, {in.x + kw + gap, ky, std::max(0, in.w - kw - gap), envH});
  }
  pass.place(*footer_, {in.x, in.bottom() - row, in.w, row});
}

GrooveWindow* openGrooveWindow(ArrangementView& view, GrooveStrip& strip, const std::shared_ptr<GrooveStrip*>& owner) {
  OverlayLayer* layer = OverlayLayer::of(view);
  UiTree* tree = view.tree();
  if (layer == nullptr || tree == nullptr) return nullptr;
  auto w = std::make_unique<GrooveWindow>(strip, owner);
  GrooveWindow* raw = w.get();
  const float sc = tree->scale();
  FloatingWindow::Geometry g{0.0f, 0.0f, GrooveWindow::kW, GrooveWindow::kH};
  if (gGroovePos) {
    g.x = gGroovePos->x;
    g.y = gGroovePos->y;
  } else {  // low and centred over the lanes: the tracks at the top stay in view
    const IRect a = view.lanesViewport();
    const IRect l = layer->rect();
    g.x = std::max(0.0f, (static_cast<float>(a.x) + 0.5f * static_cast<float>(a.w)) / sc - 0.5f * g.w);
    g.y = std::max(0.0f, static_cast<float>(l.bottom()) / sc - g.h - 30.0f);
  }
  raw->setGeometry(g);
  raw->onGeometry = [raw](FloatingWindow&) { raw->userPlaced(); };
  OverlayOptions o = FloatingWindow::floatingOptions(g, sc);
  o.onClosed = [owner] {
    if (*owner != nullptr) (*owner)->windowClosed();
  };
  layer->open(std::move(w), std::move(o));
  raw->circle().start();
  tree->setFocus(raw);  // Esc and G close it wherever the focus was (a press on the rows takes the focus back)
  return raw;
}

void closeGrooveWindow(GrooveWindow& w) {
  if (OverlayLayer* layer = OverlayLayer::of(w)) layer->close(w);
}

}  // namespace pq::views::arrangement
