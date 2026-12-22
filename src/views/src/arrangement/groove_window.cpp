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

// A plain two-step pattern's one node IS its swing: moved by hand it moves the swing fader (and the label says so) rather
// than hiding behind one. Past the fader's range, or off by a rounding, it stays a hand-moved node.
doc::Groove asSwing(const doc::Groove& g) {
  if (g.divisions != 2 || g.mos.on() || g.period < 4) return g;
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

// --- the window ------------------------------------------------------------------------------------------------------

GrooveWindow::GrooveWindow(GrooveStrip& strip, std::shared_ptr<GrooveStrip*> owner)
    : FloatingWindow("groove-window", "Groove", kMinW, kMinH), s_(strip), owner_(std::move(owner)), host_(std::make_unique<StripHost>(strip)) {
  closeButton().setTooltip("Close (G or Esc; the groove stays)");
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
  circle_->playhead = [&ctx]() -> std::optional<Ticks> {
    const PlayheadSnapshot p = ctx.transport().playhead();
    return p.playing ? std::optional<Ticks>(p.tick) : std::nullopt;
  };
  circle_->stoppedAt = [&ctx] { return ctx.transport().playhead().tick; };
  circle_->onMode = [this](int32_t mode, groove::GrooveCircle::Gesture g) { onMode(mode, g); };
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
  automation_ = &footer_->add<Toggle>("automation", "Move Automation", ToggleStyle::Accent, true);
  automation_->setSize(Length::fixed(108), Length::fixed(20));
  automation_->setFocusable(false);
  automation_->setInfo("Move Automation", "On: the tracks' automation moves with their notes and audio. Off: only the notes "
                                                "and audio move.");
  automation_->onToggle = [this](bool on) {
    (void)s_.setAutomation(on);
    refresh();
  };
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
    if (bits & view_change::kTransport) circle_->transportChanged();
  });
}

GrooveWindow::~GrooveWindow() = default;

void GrooveWindow::refresh() {
  const doc::GrooveSection* r = s_.region();
  if (r == nullptr) return;
  const std::string t = "Groove   " + s_.trackLabel() + " \xC2\xB7 " + s_.rangeLabel();
  if (t != title()) setTitle(t);
  const TimeSignature sig = signatureAt(s_);
  circle_->setGroove(s_.shownLayers(), s_.layer(), r->range.start, ticksPerBeat(sig), ticksPerBar(sig), true);
  const std::optional<GrooveStrip::Period> p = s_.periodChoice();
  for (int32_t i = 0; i < groove::kPeriodCount; ++i) span_[i]->setOn(p && static_cast<int32_t>(*p) == i);
  automation_->setOn(r->warpsAutomation);
  controls_->refresh();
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

void GrooveWindow::setVarying(bool on) {
  if (on == varying_) return;
  varying_ = on;
  vary_->setOn(on);
  envelope_->setVisible(on);
  kinds_->setVisible(on);
  Geometry g = geometry();
  g.h += on ? kEnvelopeH : -kEnvelopeH;
  if (const OverlayLayer* l = OverlayLayer::of(*this); on && l != nullptr) {  // kept on screen
    const float sc = tree() ? tree()->scale() : 1.0f;
    g.y = std::max(0.0f, std::min(g.y, static_cast<float>(l->rect().h) / sc - g.h));
  }
  setGeometry(g);
  invalidateArrange();
}

void GrooveWindow::onMode(int32_t mode, groove::GrooveCircle::Gesture g) {
  using G = groove::GrooveCircle::Gesture;
  if (!s_.gestureOpen()) s_.beginGesture("Groove Mode");
  if (g == G::Cancel) {
    s_.endGesture(false);
  } else {
    s_.preview(doc::grooveSetRotation(s_.shown(), mode));
    if (g == G::Commit) s_.endGesture(true);
  }
  refresh();
}

bool GrooveWindow::onKey(const KeyEvent& e) {
  if (e.down && e.key == key::kEscape && (curve_->cancelDrag() || envelope_->cancelDrag())) return true;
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
  const int32_t rest = std::max(0, in.h - 2 * row - 3 * gap - (varying_ ? envH + gap : 0));
  const int32_t lowH = std::max(controlsH, static_cast<int32_t>(std::lround(static_cast<double>(rest) * 0.68)));
  const int32_t curveH = std::max(0, rest - lowH);
  int32_t y = in.y;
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
  raw->onGeometry = [](FloatingWindow& f) { gGroovePos = Vec2{f.geometry().x, f.geometry().y}; };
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
