// The arrangement's ruler (T3.8): loop brace, bar numbers and ticks, locators, tempo / time-signature markers, the
// start marker and the playhead. bug-roll-playhead: a click plays from there (Live's scrub area; playing: jumps there),
// a drag that starts sideways scrubs; one that starts up or down zooms (vertical) and scrolls (horizontal) around the
// pressed tick, like Live's beat-time ruler. Snapped to the grid, Shift unsnapped (SW.7). T4.16b: the loop brace's ends, the brace itself and the locators drag
// (relative to the grid; previewed in the ruler, one SetLoop / UpdateLocator on release; a click on a locator jumps
// there); the cursor shows which.

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>

#include "groove_strip.h"
#include "internal.h"
#include "pq/document/commands.h"

namespace pq::views::arrangement {

using namespace pq::ui;
namespace am = arrangement_metrics;

namespace {

constexpr float kClickSlop = 3.0f;  // logical px a press may move and still count as a click
constexpr double kDragZoomPerPx = 0.01;  // zoom ×e per 100 logical px of vertical drag (down = in, as in Live)
bool inside(const Rect& r, Vec2 p) noexcept { return r.x1 > r.x0 && p.x >= r.x0 && p.x < r.x1 && p.y >= r.y0 && p.y < r.y1; }

// "133.25" (tempo marker text): up to 2 decimals, trailing zeros dropped.
std::string_view formatBpm(double bpm, std::span<char> buf) {
  const int n = std::snprintf(buf.data(), buf.size(), "%.2f", bpm);
  std::string_view s(buf.data(), n > 0 ? static_cast<size_t>(n) : 0);
  while (!s.empty() && s.back() == '0') s.remove_suffix(1);
  if (!s.empty() && s.back() == '.') s.remove_suffix(1);
  return s;
}

}  // namespace

namespace {

// The arrangement's lanes as the ruler's axis.
class ArrangementAxis final : public RulerAxis {
public:
  explicit ArrangementAxis(ArrangementView& v) : v_(v) {}
  ViewContext& context() const override { return v_.context(); }
  const doc::Project& project() const override { return *v_.shown(); }
  float x0() const override { return static_cast<float>(v_.lanesViewport().x); }
  double origin() const override { return v_.originTick(); }
  double devicePxPerTick() const override { return v_.devicePxPerTick(); }
  double pxPerTick() const override { return v_.pxPerTick(); }
  ui::IRect range() const override { return v_.lanesViewport(); }
  void setTimeView(double origin, double pxPerTick) override { v_.setTimeView(origin, pxPerTick); }
  void zoomAt(float x, double factor) override { v_.zoomAt(x, factor); }
  void scrollByPx(double px) override { v_.scrollByPx(px); }
  void locateAt(Ticks t, bool snap) override { v_.locateAt(t, snap); }
  void selectTime(Ticks start, Ticks end) override { v_.editor().selectTime(start, end); }
  std::optional<Ticks> playhead() const override { return v_.playhead(); }
  ui::Widget* focusTarget() override { return &v_; }

private:
  ArrangementView& v_;
};

}  // namespace

Ruler::Ruler(ArrangementView& view) : Ruler(std::make_unique<ArrangementAxis>(view)) { view_ = &view; }

Ruler::Ruler(std::unique_ptr<RulerAxis> axis, std::string name) : Control(std::move(name)), ax_(std::move(axis)) {
  setInfo("Beat Time Ruler",
          "Click to play from there (while playing: jump there), snapped to the grid; Shift: exactly where you click. "
          "Drag sideways to scrub. Drag up or down to zoom around the pressed position, then sideways to scroll. Drag "
          "the loop brace or its ends to move or resize the loop, a locator to move it (hold Shift: off the grid). The "
          "wheel zooms about the pointer, Shift+wheel scrolls. Z zooms to the selection, X zooms back.");
}

Ruler::Hit Ruler::hitAt(Vec2 p) const {
  Hit h;
  const doc::Project* proj = &ax_->project();
  if (!proj) return h;
  const doc::Project& pr = *proj;
  const UiScale s = tree() ? tree()->uiScale() : UiScale{};
  if (compact_) return h;  // TL.4: numbers only: a press scrubs or zooms / scrolls, a click plays from there
  if (inside(grooveChipRect(), p)) {  // GR.8: on top of everything under it
    h.grab = Grab::GrooveChip;
    return h;
  }
  const float loopY = static_cast<float>(area().y + s.px(am::kRulerNumberRow));
  const float markY = loopY + static_cast<float>(s.px(am::kRulerLoopRow));
  const float grab = static_cast<float>(s.px(4.0f));
  if (p.y >= loopY && p.y < markY) {
    h.grab = Grab::LoopNew;  // T4.17: off the brace, a drag draws a new loop
    if (pr.loop.end <= pr.loop.start) return h;
    const float lx0 = std::round(xOf(static_cast<double>(pr.loop.start)));
    const float lx1 = std::round(xOf(static_cast<double>(pr.loop.end)));
    // The nearer end wins when the brace is narrow; a brace too narrow for a body is all ends.
    if (std::fabs(p.x - lx0) <= grab && std::fabs(p.x - lx0) <= std::fabs(p.x - lx1)) h.grab = Grab::LoopStart;
    else if (std::fabs(p.x - lx1) <= grab) h.grab = Grab::LoopEnd;
    else if (p.x > lx0 && p.x < lx1) h.grab = Grab::Loop;
    return h;
  }
  if (p.y >= markY && pr.locators) {
    // The flag drawn last (the latest at or before the pointer) wins: its triangle spans [x, x + 0.6 · row height].
    const float w = std::max(grab, std::round((static_cast<float>(area().bottom() - 1) - markY - 4.0f) * 0.6f));
    for (size_t i = 0; i < pr.locators->size(); ++i) {
      const float x = std::floor(xOf(static_cast<double>((*pr.locators)[i].tick)));
      if (p.x >= x - 2.0f && p.x <= x + w) {
        h.grab = Grab::Locator;
        h.locator = static_cast<uint32_t>(i);
        h.locatorId = (*pr.locators)[i].id;
      }
    }
  }
  // GR.8: off the locators, a region's bracket (the later one wins where two targets' brackets meet).
  if (p.y >= markY && h.grab == Grab::Zoom && view_)
    for (const GrooveStrip::Mark& m : view_->grooveStrip().rulerMarks())  // GU2.1: what every track plays alike
      if (inside(grooveBracketRect(m), p)) {
        h.grab = Grab::GrooveBracket;
        h.grooveTarget = m.groove;
        h.grooveStart = m.range.start;
      }
  return h;
}

ui::Rect Ruler::grooveChipRect() const {
  if (!view_ || compact_ || !(ax_->devicePxPerTick() > 0.0)) return {};
  const auto& t = view_->selection().time;
  if (!t || t->end <= t->start) return {};
  const UiScale s = tree() ? tree()->uiScale() : UiScale{};
  const IRect r = area();
  const IRect cols = columns(r);
  if (cols.w <= 0) return {};
  const float markY = static_cast<float>(r.y + s.px(am::kRulerNumberRow) + s.px(am::kRulerLoopRow));
  const float bottom = static_cast<float>(r.bottom() - 1);
  const float w = static_cast<float>(s.px(kGrooveChipWidth));
  const float gap = static_cast<float>(s.px(2.0f));
  const float xs = std::round(xOf(static_cast<double>(t->start))), xe = std::round(xOf(static_cast<double>(t->end)));
  const float c0 = static_cast<float>(cols.x), c1 = static_cast<float>(cols.right());
  if (xe <= c0 || xs >= c1) return {};  // the selection out of view
  // Right-aligned inside the selection's end (kept in view); a selection too narrow for it: just after its end (or
  // just before its start at the right edge).
  float x1 = std::min(xe, c1) - gap;
  float x0 = x1 - w;
  if (x0 < std::max(xs, c0) + gap) {
    x0 = xe + gap;
    x1 = x0 + w;
    if (x1 > c1) {
      x1 = std::max(xs, c0) - gap;
      x0 = x1 - w;
    }
  }
  if (x0 < c0 || x1 > c1) return {};
  return {x0, markY, x1, bottom};
}

// The label of a mark: at the right end of what is visible of its range (left of the Groove chip), the marker row's height.
ui::Rect Ruler::grooveBracketRect(const GrooveStrip::Mark& m) const {
  const TickRange range = m.range;
  if (!view_ || compact_ || !(ax_->devicePxPerTick() > 0.0)) return {};
  const UiScale s = tree() ? tree()->uiScale() : UiScale{};
  const IRect r = area();
  const IRect cols = columns(r);
  const float markY = static_cast<float>(r.y + s.px(am::kRulerNumberRow) + s.px(am::kRulerLoopRow));
  const float x0 = std::max(static_cast<float>(cols.x), std::round(xOf(static_cast<double>(range.start))));
  const float x1 = std::min(static_cast<float>(cols.right()), std::round(xOf(static_cast<double>(range.end))));
  const UiTree* t = tree();
  if (x1 <= x0 || t == nullptr || t->resources() == nullptr || t->resources()->text == nullptr || t->resources()->uiFonts == nullptr) return {};
  const float w = static_cast<float>(t->resources()->text->measure(t->resources()->uiFonts->small, m.label)) + 10.0f * static_cast<float>(std::max(1, s.px(1.0f)));
  float end = x1;
  if (const Rect chip = grooveChipRect(); chip.width() > 0.0f && chip.x1 > end - w && chip.x0 < end) end = chip.x0 - static_cast<float>(s.px(3.0f));
  if (end - x0 < w) return {};
  return {std::round(end - w), markY, std::round(end), static_cast<float>(r.bottom() - 1)};
}

// GU2.1: the labels of the sections most tracks play alike (paint() draws their lines, under the marker labels), then the
// time selection's Groove chip.
void Ruler::paintGroove(PaintContext& ctx) {
  if (!view_ || compact_) return;
  const Theme& th = *ctx.res.theme;
  DrawList& dl = ctx.dl;
  const GrooveStrip& gs = view_->grooveStrip();
  const float px = static_cast<float>(std::max(1, ctx.scale.px(1.0f)));
  for (const GrooveStrip::Mark& r : gs.rulerMarks()) {
    const Rect l = grooveBracketRect(r);
    if (!(l.width() > 0.0f) || !ctx.res.text || !ctx.res.uiFonts) continue;
    dl.addRectFilled(l, r.colour);
    const FontId font = ctx.res.uiFonts->small;
    const float cap = std::round(0.727f * static_cast<float>(ctx.res.text->metrics(font).pixelSize));
    ctx.res.text->draw(dl, font, {std::round(l.x0 + 5.0f * px), std::round(l.y0 + 0.5f * (l.height() + cap))}, r.label, th.surface.background);
  }
  const Rect chip = grooveChipRect();
  if (!(chip.width() > 0.0f)) return;
  dl.addRoundedRectFilled(chip, static_cast<float>(ctx.scale.px(2.0f)), th.accent.primary);
  if (TextSystem* ts = ctx.res.text; ts && ctx.res.uiFonts) {
    const FontId font = ctx.res.uiFonts->small;
    constexpr std::string_view kText = "Groove";
    const float tw = static_cast<float>(ts->measure(font, kText));
    const float cap = std::round(0.727f * static_cast<float>(ts->metrics(font).pixelSize));
    ts->draw(dl, font, {std::round(chip.x0 + (chip.width() - tw) * 0.5f), std::round(chip.y0 + (chip.height() + cap) * 0.5f)}, kText,
             th.text.onAccent);
  }
}

doc::LoopRegion Ruler::shownLoop() const noexcept {
  doc::LoopRegion l = ax_->project().loop;
  if (!pressed_ || !dragging_) return l;
  switch (grab_.grab) {
    case Grab::LoopStart: l.start += dt_; break;
    case Grab::LoopEnd: l.end += dt_; break;
    case Grab::Loop:
      l.start += dt_;
      l.end += dt_;
      break;
    case Grab::LoopNew:
      if (newHi_ > newLo_) {
        l.start = newLo_;
        l.end = newHi_;
        l.enabled = true;
      }
      break;
    default: break;
  }
  return l;
}

Ticks Ruler::shownLocator(uint32_t index) const noexcept {
  const doc::Project& p = ax_->project();
  const doc::Locator& l = (*p.locators)[index];
  return pressed_ && dragging_ && grab_.grab == Grab::Locator && grab_.locatorId == l.id ? l.tick + dt_ : l.tick;
}

bool Ruler::resolveLocatorGrab() {
  if (grab_.grab != Grab::Locator) return true;
  const doc::Project& p = ax_->project();
  if (p.locators)
    for (size_t i = 0; i < p.locators->size(); ++i)
      if ((*p.locators)[i].id == grab_.locatorId) {
        grab_.locator = static_cast<uint32_t>(i);
        return true;
      }
  cancelDrag();  // undone or deleted under the pointer: the gesture ends; the rest of it is ignored
  return false;
}

Cursor Ruler::cursorAt(Vec2 p) const {
  if (!pressed_ && !inRange(p.x)) return Cursor::Inherit;  // TL.1: off the lanes (the canvas under it)
  const Grab g = pressed_ ? grab_.grab : hitAt(p).grab;
  switch (g) {
    case Grab::LoopStart:
    case Grab::LoopEnd:
    case Grab::LoopNew:
    case Grab::Locator: return Cursor::ResizeEW;
    case Grab::Loop: return Cursor::Move;
    case Grab::GrooveChip:
    case Grab::GrooveBracket: return Cursor::Pointer;
    case Grab::Zoom: break;
  }
  return Cursor::ResizeNS;  // a drag zooms or scrubs; a click plays from there
}

bool Ruler::cancelDrag() {
  const bool was = editing();
  pressed_ = dragging_ = scrubbing_ = false;
  grab_ = {};
  dt_ = 0;
  newLo_ = newHi_ = 0;
  if (was) markDirty();
  if (was && view_) view_->editor().dragStateChanged();  // SX.6
  return was;
}

// bug-roll-playhead: the scrub area's click and drag: play from `tick` (snapped to the grid unless Shift), once per new
// position while a scrub runs. SW.7: Shift (mod::kSnapFree) bypasses the grid, as in every time view.
void Ruler::scrubAt(double tick, Mods mods) {
  Ticks t = std::max<Ticks>(0, static_cast<Ticks>(std::floor(tick)));
  if (!mod::snapFree(mods)) t = std::max<Ticks>(0, Grid(ax_->context().grid(), ax_->project().timeline->sigMap, ax_->pxPerTick()).snap(t));
  if (scrubbing_ && t == scrubTick_) return;
  scrubTick_ = t;
  ax_->context().playFrom(t);
}

void Ruler::paintStrip(PaintContext& ctx, const IRect& strip) {
  if (strip.empty()) return;
  strip_ = strip;
  paint(ctx);
  strip_ = {};
}

bool Ruler::pointerStrip(const PointerEvent& e, const IRect& strip) {
  if (strip.empty()) return false;
  strip_ = strip;
  const bool r = onPointer(e);
  strip_ = {};
  return r;
}

void Ruler::paint(PaintContext& ctx) {
  const Theme* thp = ctx.res.theme;
  if (!thp) return;
  const Theme& th = *thp;
  const IRect r = area();
  const IRect c0 = intersect(r, ctx.clip);
  if (c0.empty()) return;
  DrawList& dl = ctx.dl;
  const UiScale s = ctx.scale;
  if (!(ax_->devicePxPerTick() > 0.0)) return;
  const doc::Project& p = ax_->project();
  const TimeSigMap& sigs = p.timeline->sigMap;
  const double k = ax_->devicePxPerTick();
  const double origin = ax_->origin();
  const double ox = static_cast<double>(ax_->x0());
  auto X = [&](double t) { return static_cast<float>(ox + (t - origin) * k); };
  // TL.1: only over the axis's x range (the project patch view's lanes span a part of its canvas).
  const IRect c = intersect(c0, columns(r));
  if (c.empty()) return;
  const Ticks from = std::max<Ticks>(0, static_cast<Ticks>(std::floor(origin + (static_cast<double>(c.x) - ox) / k)) - 1);
  const Ticks to = static_cast<Ticks>(std::ceil(origin + (static_cast<double>(c.right()) - ox) / k)) + 1;

  // Rows (Live 12): bar numbers on top, the loop brace under them, then the marker row (locators, tempo and
  // signature changes, the start marker).
  // TL.4: compact: the number row is the whole strip (no loop brace, no marker row).
  const int32_t numH = compact_ ? std::max(1, r.h - 1) : s.px(am::kRulerNumberRow);
  const int32_t loopH = compact_ ? 0 : s.px(am::kRulerLoopRow);
  const float y0 = static_cast<float>(r.y);
  const float numY = y0;
  const float loopY = numY + static_cast<float>(numH);
  const float markY = loopY + static_cast<float>(loopH);
  const float bottom = static_cast<float>(r.bottom() - 1);
  const float rx0 = static_cast<float>(c.x), rx1 = static_cast<float>(c.right());
  const auto& at = th.arrangement;

  dl.addRectFilled({rx0, y0, rx1, bottom}, at.ruler);
  dl.addRectFilled({rx0, bottom, rx1, bottom + 1.0f}, at.separator);
  dl.pushClip(intersect(r, columns(r)).toRect());

  // Ticks: a short tick per line of a fine adaptive grid, a longer one with a label on a coarser grid (≥ 44 px).
  const Rgba minor = withAlpha(at.rulerText, 110);
  const Grid lines = Grid::adaptive(6.0, sigs, ax_->pxPerTick());
  const float tickB = loopY;
  for (const GridLine& g : lines.lines(from, to)) {
    const float x = std::floor(X(static_cast<double>(g.tick)));
    if (x < rx0 - 1.0f || x >= rx1) continue;
    const float h = g.strength == GridStrength::Bar ? static_cast<float>(numH) * 0.35f
                    : g.strength == GridStrength::Beat ? static_cast<float>(numH) * 0.22f
                                                       : static_cast<float>(numH) * 0.12f;
    dl.addRectFilled({x, tickB - std::max(1.0f, std::round(h)), x + 1.0f, tickB}, minor);
  }
  TextSystem* ts = ctx.res.text;
  const FontId font = ctx.res.uiFonts ? ctx.res.uiFonts->small : kNoFont;
  const int32_t cap = ts && font != kNoFont ? static_cast<int32_t>(std::lround(0.727 * ts->metrics(font).pixelSize)) : 0;
  Grid labels = Grid::adaptive(am::kRulerLabelMinPx, sigs, ax_->pxPerTick());
  // WF.2: a label reads bar.beat.sixteenth, so a labelled line finer than a sixteenth repeated its sixteenth's label
  // ("1.1.1" on each of the four 1/64 lines, once the zoom to the samples spread them out). The labelled lines stop at
  // the sixteenths; the finer lines keep their ticks above.
  if (labels.divisionAt(from).denominator > 16) {
    GridSpec sixteenths;
    sixteenths.mode = GridMode::Fixed;
    sixteenths.fixedExp = 4;
    labels = Grid(sixteenths, sigs, ax_->pxPerTick());
  }
  char buf[kRulerLabelMaxChars];
  // BR.ui: a label left of the painted columns may reach into them (its text runs right of its tick): a partial repaint
  // (the lanes' playhead columns) draws it again, or the column erases a slice of it (user bug 2026-11-13_17-17-10).
  const double textReach = static_cast<double>(s.px(3.0f)) +
                           (ts && font != kNoFont ? 0.7 * static_cast<double>(ts->metrics(font).pixelSize) * kRulerLabelMaxChars : 0.0);
  const Ticks labelFrom = std::max<Ticks>(0, from - static_cast<Ticks>(std::ceil(textReach / k)));
  // WF.2: zoomed in until a sixteenth is wider than the ruler, no labelled line may be in view at all: the sixteenth the
  // view's left edge lies in is then named there, dimmed (it is where the view is, not a line).
  if (const IRect cols = columns(r); ts && font != kNoFont && (!compact_ || numH >= cap) && cols.w > 0) {
    const Ticks sixteenth = kTicksPerWhole / 16;
    const double leftTick = origin + (static_cast<double>(cols.x) - ox) / k;
    if (leftTick >= 0.0 && static_cast<double>(sixteenth) * k > static_cast<double>(cols.w)) {
      const auto lt = static_cast<Ticks>(std::floor(leftTick));
      const RulerPosition rp = rulerPosition(sigs, lt);
      const float lineX = X(static_cast<double>(lt - rp.remainder));  // the sixteenth's own line (its label, if in view)
      const float nextX = X(static_cast<double>(lt - rp.remainder + sixteenth));
      const size_t n = formatRulerPosition(rp, buf);
      const float pad = static_cast<float>(s.px(3.0f));
      const float left = static_cast<float>(cols.x);
      const float wText = static_cast<float>(ts->measure(font, {buf, n}));
      if (lineX < left - 1.0f && nextX > left + 2.0f * pad + wText)
        ts->draw(dl, font, {left + pad, numY + static_cast<float>((numH + cap) / 2)}, {buf, n}, withAlpha(at.rulerText, 120));
    }
  }
  for (const GridLine& g : labels.lines(labelFrom, to)) {
    const float x = std::floor(X(static_cast<double>(g.tick)));
    if (x >= rx1) break;
    dl.addRectFilled({x, numY + std::round(static_cast<float>(numH) * 0.4f), x + 1.0f, tickB}, at.rulerText);
    if (ts && font != kNoFont && (!compact_ || numH >= cap)) {  // TL.4: a strip too thin: ticks only
      const size_t n = formatRulerPosition(rulerPosition(g), buf);
      if (std::isfinite(ax_->numbersEnd()) && x + 2.0f * static_cast<float>(s.px(3.0f)) + static_cast<float>(ts->measure(font, {buf, n})) > ax_->numbersEnd()) continue;
      ts->draw(dl, font, {x + static_cast<float>(s.px(3.0f)), numY + static_cast<float>((numH + cap) / 2)}, {buf, n},
               g.strength == GridStrength::Bar ? at.rulerText : withAlpha(at.rulerText, 170));
    }
  }

  // Loop brace (Live: a bar between two light edges under the numbers, with notched ends; dim when off).
  if (!compact_) {
    const doc::LoopRegion loop = shownLoop();  // T4.16b: a brace drag's preview
    const float lx0 = std::round(X(static_cast<double>(loop.start)));
    const float lx1 = std::round(X(static_cast<double>(loop.end)));
    if (lx1 > rx0 - 2.0f && lx0 < rx1 + 2.0f && lx1 > lx0) {
      const Rgba fill = loop.enabled ? at.loopFill : at.loopOffFill;
      const Rgba edge = loop.enabled ? at.loopEdge : at.loopOffEdge;
      const float a = std::max(lx0, rx0 - 2.0f), b = std::min(lx1, rx1 + 2.0f);
      const float top = loopY + 1.0f, bot = markY - 1.0f;
      dl.addRectFilled({a, top, b, bot}, fill);
      dl.addRectFilled({a, top, b, top + 1.0f}, edge);
      dl.addRectFilled({a, bot - 1.0f, b, bot}, edge);
      const float hh = (bot - top) * 0.5f;
      // Ends: inward-pointing notches in the ruler colour (Live's brace corners).
      if (lx0 >= a && lx1 - lx0 > 4.0f * hh)
        dl.addTriangleFilled({lx0, top + 1.0f}, {lx0 + hh, top + hh}, {lx0, bot - 1.0f}, at.ruler);
      if (lx1 <= b && lx1 - lx0 > 4.0f * hh)
        dl.addTriangleFilled({lx1, top + 1.0f}, {lx1, bot - 1.0f}, {lx1 - hh, top + hh}, at.ruler);
    }
  }

  // Marker row: locators, tempo changes and time-signature changes (the latter two only when there are changes),
  // merged per tick so markers on one tick share one label ("Verse  128  3/4"); each label is cut at the next
  // marker.
  const float markH = bottom - markY;
  const float markBase = markY + std::round((markH + static_cast<float>(cap)) * 0.5f);
  const float pad = static_cast<float>(s.px(3.0f));
  auto& mk = markers_;
  mk.clear();
  if (p.locators && !compact_)
    for (size_t i = 0; i < p.locators->size(); ++i) mk.push_back({shownLocator(static_cast<uint32_t>(i)), 0, static_cast<uint32_t>(i)});
  if (sigs.changeCount() > 1 && !compact_)
    for (size_t i = 0; i < sigs.changeCount(); ++i) mk.push_back({sigs.changeStartTick(i), 1, static_cast<uint32_t>(i)});
  const auto& tempo = p.timeline->tempo;
  if (compact_) mk.clear();  // TL.4: no marker row
  else if (tempo.size() > 1)
    for (size_t i = 0; i < tempo.size(); ++i) mk.push_back({tempo[i].tick, 2, static_cast<uint32_t>(i)});
  std::sort(mk.begin(), mk.end(), [](const Marker& x, const Marker& y) { return x.tick != y.tick ? x.tick < y.tick : x.kind < y.kind; });
  const Rgba dim = withAlpha(at.rulerText, 190);
  if (view_ && !compact_)  // GU2.1: the shared grooves' lines, under the marker labels (their own labels: paintGroove)
    for (const GrooveStrip::Mark& g : view_->grooveStrip().rulerMarks()) {
      const float x0 = std::max(rx0, std::round(X(static_cast<double>(g.range.start)))), x1 = std::min(rx1, std::round(X(static_cast<double>(g.range.end))));
      if (x1 > x0) dl.addRectFilled({x0, bottom - static_cast<float>(std::max(1, s.px(1.0f))), x1, bottom}, g.colour);
    }
  for (size_t i = 0; i < mk.size();) {
    size_t j = i;
    while (j < mk.size() && mk[j].tick == mk[i].tick) ++j;
    const float x = std::floor(X(static_cast<double>(mk[i].tick)));
    const float nextX = j < mk.size() ? std::floor(X(static_cast<double>(mk[j].tick))) - pad : rx1 + 1000.0f;
    if (x < rx1 && nextX > rx0) {
      float tx = x + pad;
      if (mk[i].kind == 0) {  // a locator: Live's right-pointing flag
        const float h = markH - 4.0f;
        const float w = std::round(h * 0.6f);
        dl.addTriangleFilled({x, markY + 2.0f}, {x + w, markY + 2.0f + h * 0.5f}, {x, markY + 2.0f + h}, at.rulerText);
        tx = x + w + pad;
      } else {
        dl.addRectFilled({x, markY, x + 1.0f, bottom}, dim);
      }
      if (ts && font != kNoFont) {
        for (size_t q = i; q < j && tx < nextX; ++q) {
          char tb[48];
          std::string_view text;
          Rgba col = dim;
          if (mk[q].kind == 0) {
            text = (*p.locators)[mk[q].index].name;
            col = at.rulerText;
          } else if (mk[q].kind == 1) {
            const TimeSignature sig = sigs.changeSignature(mk[q].index);
            const int n = std::snprintf(tb, sizeof tb, "%d/%d", sig.numerator, sig.denominator);
            text = {tb, static_cast<size_t>(std::max(0, n))};
          } else {
            text = formatBpm(tempo[mk[q].index].bpm, tb);
          }
          if (text.empty()) continue;
          tx += static_cast<float>(drawTextUpTo(dl, *ts, font, text, tx, markBase, nextX, col)) + 2.0f * pad;
        }
      }
    }
    i = j;
  }
  paintGroove(ctx);  // GR.8
  {
    // Start marker: a small downward triangle at the top of the marker row (where Space plays from).
    // TL.4: compact: at the strip's bottom edge, pointing down into the lane.
    const float x = std::floor(X(static_cast<double>(ax_->context().startMarker())));
    const float h = compact_ ? std::round(std::min(static_cast<float>(numH) * 0.5f, static_cast<float>(s.px(6.0f)))) : std::round(markH * 0.55f);
    const float ty = compact_ ? bottom - h : markY;
    if (x + h >= rx0 && x - h < rx1)
      dl.addTriangleFilled({x - h * 0.6f, ty}, {x + h * 0.6f + 1.0f, ty}, {x + 0.5f, ty + h}, at.startMarker);
  }
  if (const auto& ph = ax_->playhead()) {
    const float x = std::floor(X(static_cast<double>(*ph)));
    const float w = static_cast<float>(std::max(1, s.px(1.0f)));
    if (x + w > rx0 && x < rx1) dl.addRectFilled({x, y0, x + w, bottom + 1.0f}, at.playhead);
  }
  dl.popClip();
}

bool Ruler::onPointer(const PointerEvent& e) {
  // CB.2 / BR.AJ: a middle press pans the view the ruler is in (the tree's pan: its ancestors').
  if (e.type == PointerType::Down && e.button == PointerButton::Middle) return false;
  const bool was = editing();
  const bool r = pointerImpl(e);
  if (view_ && editing() != was) view_->editor().dragStateChanged();  // SX.6: the clip popup hides while it runs
  return r;
}

bool Ruler::pointerImpl(const PointerEvent& e) {
  const float scale = tree() ? tree()->scale() : 1.0f;
  // TL.1: off the lanes' x range a press, the wheel and the hover belong to what is under the ruler.
  if (!pressed_ && !inRange(e.pos.x)) return false;
  if (!(ax_->devicePxPerTick() > 0.0)) return false;
  switch (e.type) {
    case PointerType::Down: {
      if (e.button != PointerButton::Left) return false;
      // GR.8 / GR.14: the Groove chip opens the groove window on the selection; a bracket on its section (the press acts; the
      // rest of its gesture does nothing).
      if (const Hit h = hitAt(e.pos); view_ && (h.grab == Grab::GrooveChip || h.grab == Grab::GrooveBracket)) {
        if (UiTree* t = tree()) t->setFocus(ax_->focusTarget());
        GrooveStrip& gs = view_->grooveStrip();
        if (h.grab == Grab::GrooveChip) {
          (void)gs.openFromSelection();
        } else {
          for (const GrooveStrip::Mark& m : gs.rulerMarks())
            if (m.groove == h.grooveTarget && m.range.start == h.grooveStart) {
              (void)gs.openMark(m);
              break;
            }
        }
        markDirty();
        return true;
      }
      pressed_ = true;
      dragging_ = scrubbing_ = false;
      scrubTick_ = -1;
      pressMods_ = e.mods;
      pressPos_ = e.pos;
      pressTick_ = tickAt(e.pos.x);
      pressZoom_ = ax_->pxPerTick();
      grab_ = hitAt(e.pos);
      dt_ = 0;
      if (UiTree* t = tree()) t->setFocus(ax_->focusTarget());  // the view's keys (Esc cancels a brace drag)
      return true;
    }
    case PointerType::Move: {
      if (!pressed_) return false;
      if (!resolveLocatorGrab()) return true;
      const float dx = e.pos.x - pressPos_.x, dy = e.pos.y - pressPos_.y;
      if (!dragging_) {
        if (std::max(std::abs(dx), std::abs(dy)) < kClickSlop * scale) return true;
        dragging_ = true;
        // bug-roll-playhead: off the brace and the locators a drag that starts sideways scrubs (Live's scrub area);
        // one that starts up or down zooms (and then scrolls sideways).
        scrubbing_ = grab_.grab == Grab::Zoom && std::abs(dx) > std::abs(dy);
      }
      if (scrubbing_) {
        scrubAt(tickAt(e.pos.x), e.mods);
        return true;
      }
      if (grab_.grab != Grab::Zoom) {
        // A brace / locator drag: relative snap from the dragged edge (Live), kept in range.
        const doc::Project& p = ax_->project();
        const Grid g(ax_->context().grid(), p.timeline->sigMap, ax_->pxPerTick());
        if (grab_.grab == Grab::LoopNew) {  // T4.17: both ends on the grid (the cell under each end when snapping)
          const double a = std::max(0.0, std::min(pressTick_, tickAt(e.pos.x)));
          const double b = std::max(0.0, std::max(pressTick_, tickAt(e.pos.x)));
          Ticks lo = static_cast<Ticks>(std::floor(a)), hi = static_cast<Ticks>(std::ceil(b));
          if (g.snapping() && !mod::snapFree(e.mods)) {
            lo = g.snap(lo);
            hi = std::max(g.snap(hi), lo + 1);
          }
          if (lo != newLo_ || hi != newHi_ || dt_ == 0) {
            newLo_ = lo;
            newHi_ = hi;
            dt_ = 1;  // something to commit
            markDirty();
          }
          return true;
        }
        const auto raw = static_cast<Ticks>(std::llround(tickAt(e.pos.x) - pressTick_));
        Ticks origin = 0, lo = 0, hi = doc::kMaxTicks / 2;
        switch (grab_.grab) {
          case Grab::LoopStart:
            origin = p.loop.start;
            lo = -p.loop.start;
            hi = p.loop.end - p.loop.start - 1;
            break;
          case Grab::LoopEnd:
            origin = p.loop.end;
            lo = p.loop.start + 1 - p.loop.end;
            break;
          case Grab::Loop:
            origin = p.loop.start;
            lo = -p.loop.start;
            break;
          case Grab::Locator:
            origin = (*p.locators)[grab_.locator].tick;
            lo = -origin;
            break;
          case Grab::Zoom:
          case Grab::LoopNew:
          case Grab::GrooveChip:
          case Grab::GrooveBracket: break;
        }
        const Ticks dt = std::clamp(g.snapping() && !mod::snapFree(e.mods) ? g.snapDelta(origin, raw) : raw, lo, hi);
        if (dt != dt_) {
          dt_ = dt;
          markDirty();
        }
        return true;
      }
      // The pressed tick stays under the pointer: vertical distance zooms, horizontal movement scrolls.
      const double zoom = std::clamp(pressZoom_ * std::exp(static_cast<double>(dy / scale) * kDragZoomPerPx), am::kMinPxPerTick,
                                     am::kMaxPxPerTick);
      const double dk = zoom * scale;
      ax_->setTimeView(pressTick_ - (static_cast<double>(e.pos.x) - static_cast<double>(ax_->x0())) / dk, zoom);
      return true;
    }
    case PointerType::Up: {
      if (!pressed_ || e.button != PointerButton::Left) return false;
      if (!resolveLocatorGrab()) return true;
      const doc::Project& p = ax_->project();
      if (dragging_ && grab_.grab != Grab::Zoom) {
        // One command, one undo step; the preview stays drawn until the document change repaints the ruler.
        const doc::LoopRegion loop = shownLoop();
        const Ticks locTick = grab_.grab == Grab::Locator ? shownLocator(grab_.locator) : 0;
        const Hit g = grab_;
        const Ticks dt = dt_;
        cancelDrag();
        if (dt != 0) {
          ViewContext& ctx = ax_->context();
          doc::Locator l;
          if (g.grab == Grab::Locator) {
            l = (*p.locators)[g.locator];
            l.tick = locTick;
          }
          const Status st = g.grab == Grab::Locator ? ctx.store().dispatch(doc::UpdateLocator{l}) : ctx.store().dispatch(doc::SetLoop{loop});
          if (!st) ctx.setStatus("Ruler: " + st.error().message);
        }
        return true;
      }
      const bool click = !dragging_;
      const Hit g = grab_;
      pressed_ = dragging_ = scrubbing_ = false;
      grab_ = {};
      // A click on a locator jumps there (Live); elsewhere it plays from the pointer (playing: jumps there).
      // BR17.C: a click on the loop brace selects the loop's span (Live): Ctrl+D / Delete / Ctrl+L then act on it.
      if (click && g.grab == Grab::Locator) ax_->locateAt((*p.locators)[g.locator].tick, false);
      else if (click && g.grab == Grab::Loop) ax_->selectTime(p.loop.start, p.loop.end);
      else if (click) scrubAt(pressTick_, pressMods_ | e.mods);
      return true;
    }
    case PointerType::Wheel:
      // SW.7 (SW-A-11): the rule of every time ruler (arrangement, lanes, piano roll, sample display): the wheel zooms
      // about the pointer (Ctrl too: the content's zoom key), Shift or a sideways wheel scrolls.
      if ((e.mods & mod::kShift) || e.wheel.x != 0.0f) {
        const float notches = e.wheel.x != 0.0f ? e.wheel.x : -e.wheel.y;  // Shift + wheel up = left (ScrollView's rule)
        ax_->scrollByPx(static_cast<double>(notches * 48.0f * scale));
      } else {
        ax_->zoomAt(e.pos.x, std::pow(1.25, static_cast<double>(e.wheel.y)));
      }
      return true;
    default: return false;
  }
}

// --- TimeRuler ------------------------------------------------------------------------------------------

TimeRuler::TimeRuler(ArrangementView& view) : Control("time-ruler"), view_(view) {
  setInfo("Time Ruler", "Minutes and seconds of the arrangement (from the tempo map).");
}

void TimeRuler::paint(PaintContext& ctx) {
  const Theme* thp = ctx.res.theme;
  if (!thp) return;
  const auto& at = thp->arrangement;
  const IRect r = rect();
  const IRect c = intersect(r, ctx.clip);
  if (c.empty()) return;
  DrawList& dl = ctx.dl;
  const float rx0 = static_cast<float>(c.x), rx1 = static_cast<float>(c.right());
  dl.addRectFilled({rx0, static_cast<float>(r.y), rx1, static_cast<float>(r.bottom())}, at.ruler);
  dl.addRectFilled({rx0, static_cast<float>(r.y), rx1, static_cast<float>(r.y + 1)}, at.separator);
  const TempoMap& tm = view_.model().shown->timeline->tempoMap;
  const TickRange vis = view_.visibleTicks();
  const double s0 = tm.ticksToSeconds(std::max<Ticks>(0, vis.start));
  const double s1 = tm.ticksToSeconds(std::max<Ticks>(1, vis.end));
  if (!(s1 > s0) || r.w <= 0) return;
  // Label step: the smallest "nice" number of seconds whose labels are ≥ 50 logical px apart (64 with decimals).
  // WF.2: down to 10 µs (the steps stopped at 1 s: zoomed in to the samples the ruler was empty, or one label).
  const double pxPerSecond = static_cast<double>(r.w) / ctx.scale.factor / (s1 - s0);
  constexpr double kSteps[] = {1e-5, 2e-5, 5e-5, 1e-4, 2e-4, 5e-4, 1e-3, 2e-3, 5e-3, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5,
                               1,    2,    5,    10,   15,   30,   60,   120,  300,  600,  1200, 1800, 3600};
  double step = kSteps[std::size(kSteps) - 1];
  for (double st : kSteps)
    if (st * pxPerSecond >= (st < 1.0 ? 64.0 : 50.0)) {
      step = st;
      break;
    }
  const int decimals = step >= 1.0 ? 0 : static_cast<int>(std::ceil(-std::log10(step) - 1e-9));
  TextSystem* ts = ctx.res.text;
  const FontId font = ctx.res.uiFonts ? ctx.res.uiFonts->small : kNoFont;
  const int32_t cap = ts && font != kNoFont ? static_cast<int32_t>(std::lround(0.727 * ts->metrics(font).pixelSize)) : 0;
  const float base = static_cast<float>(r.y) + std::round((static_cast<float>(r.h) + static_cast<float>(cap)) * 0.5f);
  const double k = view_.devicePxPerTick();
  dl.pushClip(r.toRect());
  for (double i = std::ceil(s0 / step); i * step <= s1 + step * 1e-6; i += 1.0) {
    const double sec = i * step;  // (a multiple of the step: nothing accumulates)
    const double tick = tm.secondsToTicks(sec);
    const float x = std::floor(static_cast<float>(static_cast<double>(r.x) + (tick - view_.originTick()) * k));
    if (x >= rx1) break;
    dl.addRectFilled({x, static_cast<float>(r.y + 1), x + 1.0f, static_cast<float>(r.y + r.h / 2)}, withAlpha(at.rulerText, 130));
    if (ts && font != kNoFont) {
      char buf[40];
      int n = 0;
      if (decimals == 0) {
        const auto total = static_cast<long long>(std::llround(sec));
        n = std::snprintf(buf, sizeof buf, "%lld:%02lld", total / 60, total % 60);
      } else {  // m:ss.d…: the whole steps counted, so 0:01.250 is never 0:01.2499
        const double scale = std::pow(10.0, decimals);
        const auto units = static_cast<long long>(std::llround(sec * scale)), per = static_cast<long long>(std::llround(scale));
        const long long whole = units / per;
        n = std::snprintf(buf, sizeof buf, "%lld:%02lld.%0*lld", whole / 60, whole % 60, decimals, units % per);
      }
      ts->draw(dl, font, {x + static_cast<float>(ctx.scale.px(3.0f)), base}, {buf, static_cast<size_t>(std::max(0, n))},
               withAlpha(at.rulerText, 200));
    }
  }
  dl.popClip();
}

}  // namespace pq::views::arrangement
