// GM.2: the shared groove header controls (groove_controls.h).

#include "groove_controls.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "groove_editor.h"
#include "paint.h"
#include "pq/ui/overlay.h"
#include "pq/ui/theme.h"
#include "pq/views/devices/knob_curve_menu.h"

namespace pq::views::groove {

using namespace pq::ui;

std::span<const double> hardnessSnaps() noexcept {
  static constexpr std::array<double, 9> k = {  // lint-static-ok: constant table
      -3.0 / 5.0, -1.0 / 2.0, -1.0 / 3.0, -1.0 / 5.0, 0.0, 1.0 / 5.0, 1.0 / 3.0, 1.0 / 2.0, 3.0 / 5.0};
  return k;
}

// --- the hardness slider -------------------------------------------------------------------------------------------

namespace {
ValueSpec hardnessSpec() {
  ValueSpec s;
  s.min = -1.0;
  s.max = 1.0;
  s.def = 0.0;
  s.step = 0.0;
  s.keyStep = 0.05;
  s.decimals = 2;
  return s;
}
constexpr float kEndPad = 10.0f;  // logical px at each end: the end labels
}  // namespace

HardnessSlider::HardnessSlider(std::string name) : ValueControl(std::move(name), hardnessSpec()) {
  formatter = [](double v) { return doc::grooveHardnessLabel(static_cast<float>(v)); };
  setSpec(hardnessSpec());  // (the text through the formatter)
}

void HardnessSlider::setMos(doc::GrooveMos m) {
  if (m == mos_) return;
  mos_ = m;
  markDirty();
}

void HardnessSlider::track(float& x0, float& w) const noexcept {
  const float sc = tree() ? tree()->scale() : 1.0f;
  const IRect r = rect();
  const float pad = std::round(kEndPad * sc);
  x0 = static_cast<float>(r.x) + pad;
  w = std::max(1.0f, static_cast<float>(r.w) - 2.0f * pad);
}

float HardnessSlider::xOf(double h) const noexcept {
  float x0, w;
  track(x0, w);
  return x0 + static_cast<float>((std::clamp(h, -1.0, 1.0) + 1.0) * 0.5) * w;
}

double HardnessSlider::hardnessAt(float x) const noexcept {
  float x0, w;
  track(x0, w);
  return std::clamp(static_cast<double>((x - x0) / w) * 2.0 - 1.0, -1.0, 1.0);
}

double HardnessSlider::pick(float x, Mods mods) const noexcept {
  double h = hardnessAt(x);
  if (mods & mod::kShift) return h;
  // Within a few px — but never more than just under half the gap between the two closest targets (3:1 and 4:1 are
  // a twentieth of the travel apart), so a narrow slider (the roll's header) still reaches every target.
  float x0, w;
  track(x0, w);
  const float reach = std::max(1.0f, std::min(kHardnessSnapPx * (tree() ? tree()->scale() : 1.0f), 0.45f * 0.05f * w));
  float best = reach;
  for (const double s : hardnessSnaps()) {
    const float d = std::fabs(xOf(s) - x);
    if (d <= best) {
      best = d;
      h = s;
    }
  }
  return h;
}

bool HardnessSlider::onPointer(const PointerEvent& e) {
  switch (e.type) {
    case PointerType::Down:
      if (e.button != PointerButton::Left) return false;
      if (!mos_.on()) return true;
      if (e.clickCount >= 2) {  // the default: equal steps
        resetToDefault();
        return true;
      }
      down_ = true;
      setPressed(true);
      userSet(pick(e.pos.x, e.mods));
      return true;
    case PointerType::Move:
      if (!down_) return false;
      userSet(pick(e.pos.x, e.mods));
      return true;
    case PointerType::Up:
      if (e.button != PointerButton::Left || !down_) return false;
      down_ = false;
      setPressed(false);
      endGesture();
      return true;
    case PointerType::Wheel: return mos_.on() && handleWheel(e);
    default: return false;
  }
}

void HardnessSlider::onCaptureLost() {
  if (down_) {
    down_ = false;
    setPressed(false);
  }
  ValueControl::onCaptureLost();
}

void HardnessSlider::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const VisualState v = visualState();
  const IRect r = rect();
  const bool off = !mos_.on() || v.disabled;
  paint::box(ctx.dl, r, ctx.scale.exact(th->radius.control), (v.hover && !off) || v.pressed ? th->field.fillHover : th->field.fill,
             v.focus ? th->field.borderFocus : th->field.border);
  const ThemeFonts* f = ctx.res.uiFonts;
  if (off) {
    if (f) paint::text(ctx, f->small, r, "\xE2\x80\x94", th->text.disabled, TextAlign::Center);
    return;
  }
  const float top = static_cast<float>(r.y + 1), bottom = static_cast<float>(r.bottom() - 1);
  const float one = std::max(1.0f, std::round(ctx.scale.factor));
  // The snap marks (the centre taller), the value fill from the centre, the thumb.
  for (const double s : hardnessSnaps()) {
    const float x = std::round(xOf(s));
    const float h = s == 0.0 ? bottom - top : 3.0f * one;
    ctx.dl.addRectFilled(Rect{x, bottom - h, x + one, bottom}, th->control.border);
  }
  const float xc = std::round(xOf(0.0)), xv = std::round(xOf(value()));
  const float fillH = 2.0f * one;
  ctx.dl.addRectFilled(Rect{std::min(xc, xv), bottom - fillH, std::max(xc, xv) + one, bottom}, th->control.value);
  ctx.dl.addRectFilled(Rect{xv - one, top, xv + one, bottom}, v.pressed ? th->text.primary : th->accent.primary);
  if (!f) return;
  // The ends: the equal division each collapses to (left: the s steps alone, right: the L steps alone); the ratio.
  const int32_t pad = ctx.scale.px(2);
  paint::text(ctx, f->small, r, std::to_string(mos_.nS), th->text.secondary, TextAlign::Left, pad, pad);
  paint::text(ctx, f->small, r, std::to_string(mos_.nL), th->text.secondary, TextAlign::Right, pad, pad);
  // The ratio beside the thumb, on the roomier side.
  const int32_t endW = ctx.scale.px(static_cast<float>(kEndPad));
  IRect box = r;
  if (xv >= xc) {
    box.x = r.x + endW;
    box.w = std::max(0, static_cast<int32_t>(xv) - ctx.scale.px(2) - box.x);
    paint::text(ctx, f->small, box, valueText(), th->text.primary, TextAlign::Right);
  } else {
    box.x = static_cast<int32_t>(xv) + ctx.scale.px(3);
    box.w = std::max(0, r.right() - endW - box.x);
    paint::text(ctx, f->small, box, valueText(), th->text.primary, TextAlign::Left);
  }
}

// --- the MOS tiles (GC.1) ------------------------------------------------------------------------------------------

namespace {
constexpr float kTileGap = 4.0f;  // logical px between tiles (both ways)
const std::string kNoLabel;
// The steps of `shown` (its brightest mode) as it sounds: 1 = L, 0 = s; the plain division of n: all L.
std::vector<uint8_t> wordSteps(doc::GrooveMos shown, int32_t n) {
  std::vector<uint8_t> v(static_cast<size_t>(std::max(n, 0)), uint8_t{1});
  if (!shown.on()) return v;
  const doc::Groove g = doc::grooveSetMos(doc::grooveDivide(static_cast<Ticks>(n) * 64, n), shown.nL, shown.nS);
  const std::string w = doc::grooveWord(g);
  for (size_t k = 0; k < v.size() && k < w.size(); ++k) v[k] = w[k] == 'L' ? 1 : 0;
  return v;
}
}  // namespace

MosPicker::MosPicker(std::string name) : Control(std::move(name)) {}

void MosPicker::setGroove(const doc::Groove& g) {
  const bool mirrored = doc::grooveMosMirrored(g);
  if (g.divisions != divisions_ || mirrored != mirrored_) {  // the only rebuild: a new division count or side
    divisions_ = g.divisions;
    mirrored_ = mirrored;
    items_.clear();
    items_.push_back({doc::GrooveMos{}, "Even", wordSteps({}, g.divisions)});
    for (const doc::GrooveMos p : doc::grooveMosList(g.divisions)) {
      const doc::GrooveMos shown = doc::grooveMosPairShown(g, p);
      items_.push_back({p, doc::grooveMosLabel(shown), wordSteps(shown, g.divisions)});
    }
    hover_ = press_ = -1;
  }
  int32_t sel = 0;
  for (size_t i = 1; i < items_.size(); ++i)
    if (doc::grooveIsMosFamily(g, items_[i].pair)) sel = static_cast<int32_t>(i);
  selected_ = sel;
  hardness_ = g.mos.on() ? g.hardness : 0.0f;
  more_ = overflow() && selected_ >= kSlots - 1 ? items_[static_cast<size_t>(selected_)].label + " \xE2\x96\xBE" : "More \xE2\x96\xBE";
  markDirty();
}

size_t MosPicker::slotCount() const noexcept { return std::min(items_.size(), static_cast<size_t>(kSlots)); }

const std::string& MosPicker::slotLabel(size_t slot) const noexcept {
  if (slot >= slotCount()) return kNoLabel;
  if (overflow() && slot + 1 == static_cast<size_t>(kSlots)) return more_;
  return items_[slot].label;
}

int32_t MosPicker::selectedSlot() const noexcept { return overflow() ? std::min(selected_, kSlots - 1) : selected_; }

IRect MosPicker::slotRect(size_t slot) const noexcept {
  const size_t n = slotCount();
  if (slot >= n) return {};
  const float sc = tree() ? tree()->scale() : 1.0f;
  const UiScale s(sc);
  const IRect R = rect();
  const int32_t gap = s.px(kTileGap);
  const size_t rows = n <= static_cast<size_t>(kPerRow) ? 1 : 2;
  const size_t cols = (n + rows - 1) / rows;
  const size_t row = slot / cols, col = slot % cols;
  const size_t inRow = std::min(cols, n - row * cols);
  const int32_t tileW = (R.w - static_cast<int32_t>(cols - 1) * gap) / static_cast<int32_t>(cols);
  const int32_t tileH = rows == 1 ? R.h : (R.h - gap) / 2;
  // A shorter last row is centred under the full one.
  const int32_t rowW = static_cast<int32_t>(inRow) * tileW + static_cast<int32_t>(inRow - 1) * gap;
  const int32_t x0 = R.x + (R.w - rowW) / 2;
  return {x0 + static_cast<int32_t>(col) * (tileW + gap), R.y + static_cast<int32_t>(row) * (tileH + gap), tileW, tileH};
}

int32_t MosPicker::slotAt(Vec2 p) const noexcept {
  for (size_t i = 0; i < slotCount(); ++i)
    if (slotRect(i).contains(p)) return static_cast<int32_t>(i);
  return -1;
}

void MosPicker::pickSlot(int32_t slot, Vec2 at) {
  if (slot < 0 || !onPick) return;
  if (overflow() && slot == kSlots - 1) {  // the rest in a menu
    std::vector<MenuItem> menu;
    for (size_t i = static_cast<size_t>(kSlots - 1); i < items_.size(); ++i) {
      const doc::GrooveMos p = items_[i].pair;
      MenuItem m = MenuItem::item(items_[i].label, [this, p] {
        if (onPick) onPick(p);
      });
      m.checked = static_cast<int32_t>(i) == selected_;
      menu.push_back(std::move(m));
    }
    (void)openContextMenu(*this, at, std::move(menu));
    return;
  }
  if (slot == selected_) return;  // its own family: nothing to do
  onPick(items_[static_cast<size_t>(slot)].pair);
}

bool MosPicker::onPointer(const PointerEvent& e) {
  switch (e.type) {
    case PointerType::Down: {
      if (e.button != PointerButton::Left) return false;
      press_ = slotAt(e.pos);
      setPressed(press_ >= 0);
      markDirty();
      return press_ >= 0;
    }
    case PointerType::Move: {
      const int32_t h = slotAt(e.pos);
      if (h != hover_) {
        hover_ = h;
        markDirty();
      }
      return captured();
    }
    case PointerType::Up: {
      if (e.button != PointerButton::Left || press_ < 0) return false;
      const int32_t s = press_;
      press_ = -1;
      setPressed(false);
      markDirty();
      if (slotAt(e.pos) == s) pickSlot(s, e.pos);
      return true;
    }
    case PointerType::Leave:
      if (hover_ >= 0) {
        hover_ = -1;
        markDirty();
      }
      return false;
    default: return false;
  }
}

void MosPicker::onHoverChanged(bool hovered) {
  if (!hovered && hover_ >= 0) hover_ = -1;
  markDirty();
}

Cursor MosPicker::cursorAt(Vec2 pos) const { return slotAt(pos) >= 0 ? Cursor::Pointer : Cursor::Arrow; }

void MosPicker::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const ThemeFonts* f = ctx.res.uiFonts;
  const UiScale s = ctx.scale;
  const float one = std::max(1.0f, std::round(s.factor));
  const bool tall = slotCount() <= static_cast<size_t>(kPerRow);
  // The strip's L : s (the current hardness's, 2:1 without one), clamped so the s steps stay visible.
  const double ah = std::min(0.6, std::fabs(static_cast<double>(hardness_)));
  const double ratio = ah > 0.01 ? (1.0 + ah) / (1.0 - ah) : 2.0;
  for (size_t i = 0; i < slotCount(); ++i) {
    const IRect r = slotRect(i);
    const bool sel = static_cast<int32_t>(i) == selectedSlot();
    const bool hov = static_cast<int32_t>(i) == hover_, prs = static_cast<int32_t>(i) == press_;
    const Rgba onCol = th->accent.activator;
    const Rgba fill = sel ? (prs ? paint::pressOf(onCol) : hov ? paint::hoverOf(onCol) : onCol)
                          : (prs ? th->control.fillPressed : hov ? th->control.fillHover : th->control.fill);
    const Rgba ink = sel ? th->text.onAccent : th->text.primary;
    paint::box(ctx.dl, r, s.exact(th->radius.control), fill, sel ? onCol : th->control.border);
    if (!f) continue;
    const bool more = overflow() && i + 1 == static_cast<size_t>(kSlots);
    if (!tall || more) {
      paint::text(ctx, f->small, r, slotLabel(i), ink, TextAlign::Center, s.px(2), s.px(2));
      continue;
    }
    // A tall tile: the name in its upper half, the rhythm under it — the steps as bars in proportion (L : s), L full
    // height, s shorter and fainter.
    const IRect top{r.x, r.y + s.px(3), r.w, r.h / 2 - s.px(1)};
    paint::text(ctx, f->bodyStrong, top, slotLabel(i), ink, TextAlign::Center, s.px(2), s.px(2));
    const std::vector<uint8_t>& st = items_[i].steps;
    if (st.empty()) continue;
    const float pad = s.exact(7.0f);
    const float x0 = static_cast<float>(r.x) + pad, w = static_cast<float>(r.w) - 2.0f * pad;
    const float yb = static_cast<float>(r.bottom()) - s.exact(8.0f), hL = s.exact(9.0f), hS = s.exact(5.0f);
    double total = 0.0;
    for (const uint8_t c : st) total += c != 0 ? ratio : 1.0;
    if (items_[i].pair.on() == false) total = static_cast<double>(st.size());  // Even: equal steps
    const Rgba lc = sel ? setAlpha(th->text.onAccent, 0.85f) : setAlpha(th->text.primary, 0.75f);
    const Rgba sc = sel ? setAlpha(th->text.onAccent, 0.45f) : setAlpha(th->text.secondary, 0.6f);
    double at = 0.0;
    for (const uint8_t c : st) {
      const double len = items_[i].pair.on() ? (c != 0 ? ratio : 1.0) : 1.0;
      const float a = x0 + static_cast<float>(at / total) * w, b = x0 + static_cast<float>((at + len) / total) * w;
      at += len;
      const float h = c != 0 ? hL : hS;
      ctx.dl.addRectFilled(Rect{std::round(a), std::round(yb - h), std::max(std::round(a) + one, std::round(b) - one), std::round(yb)},
                           c != 0 ? lc : sc);
    }
  }
}

// --- the mode slider (GC.1) ----------------------------------------------------------------------------------------

namespace {
constexpr float kModeTextH = 14.0f;   // logical px: the "Mode 3 / 8" line
constexpr float kModeTrackPad = 8.0f;  // logical px at each end of the track (the thumb's room)
ValueSpec modeSpec(int32_t count) {
  ValueSpec s;
  s.min = 0.0;
  s.max = static_cast<double>(std::max(1, count - 1));
  s.def = 0.0;
  s.step = 1.0;
  s.keyStep = 1.0;
  s.decimals = 0;
  return s;
}
}  // namespace

ModeSlider::ModeSlider(std::string name) : ValueControl(std::move(name), modeSpec(2)) {}

void ModeSlider::setModes(int32_t count, std::string word) {
  if (count != count_) {
    count_ = count;
    if (!inGesture()) setSpec(modeSpec(count));
    markDirty();
  }
  if (word != word_) {
    word_ = std::move(word);
    markDirty();
  }
}

void ModeSlider::track(float& x0, float& w) const noexcept {
  const float sc = tree() ? tree()->scale() : 1.0f;
  const IRect r = rect();
  const float pad = std::round(kModeTrackPad * sc);
  x0 = static_cast<float>(r.x) + pad;
  w = std::max(1.0f, static_cast<float>(r.w) - 2.0f * pad);
}

float ModeSlider::xOfMode(int32_t mode) const noexcept {
  float x0, w;
  track(x0, w);
  if (count_ < 2) return x0;
  return x0 + w * static_cast<float>(std::clamp(mode, 0, count_ - 1)) / static_cast<float>(count_ - 1);
}

int32_t ModeSlider::modeAt(float x) const noexcept {
  float x0, w;
  track(x0, w);
  if (count_ < 2) return 0;
  const float t = std::clamp((x - x0) / w, 0.0f, 1.0f);
  return static_cast<int32_t>(std::lround(t * static_cast<float>(count_ - 1)));
}

float ModeSlider::trackY() const noexcept {
  const float sc = tree() ? tree()->scale() : 1.0f;
  const IRect r = rect();
  const float top = static_cast<float>(r.y) + std::round(kModeTextH * sc);
  return std::round((top + static_cast<float>(r.bottom())) * 0.5f);
}

bool ModeSlider::onPointer(const PointerEvent& e) {
  switch (e.type) {
    case PointerType::Down:
      if (e.button != PointerButton::Left) return false;
      if (count_ < 2 || !enabled()) return true;
      down_ = true;
      setPressed(true);
      userSet(static_cast<double>(modeAt(e.pos.x)));  // a jump to the nearest notch (no change: no gesture yet)
      return true;
    case PointerType::Move:
      if (!down_) return false;
      userSet(static_cast<double>(modeAt(e.pos.x)));
      return true;
    case PointerType::Up:
      if (e.button != PointerButton::Left || !down_) return false;
      down_ = false;
      setPressed(false);
      endGesture();
      return true;
    case PointerType::Wheel: return count_ >= 2 && handleWheel(e);
    default: return false;
  }
}

void ModeSlider::onCaptureLost() {
  // A lost capture mid-drag cancels the drag (as the circle's ring drag does); after a release there is nothing to do.
  if (down_) {
    down_ = false;
    setPressed(false);
    (void)cancelGesture();
    return;
  }
  ValueControl::onCaptureLost();
}

void ModeSlider::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const Theme::MosCircle& T = th->mosCircle;
  const VisualState v = visualState();
  const IRect r = rect();
  const UiScale s = ctx.scale;
  const ThemeFonts* f = ctx.res.uiFonts;
  const bool on = count_ >= 2 && !v.disabled;
  const int32_t textH = s.px(kModeTextH);
  // The line above the track: "Mode 3 / 8" on the left, the mode's word on the right.
  if (f) {
    const IRect line{r.x, r.y, r.w, textH};
    if (on) {
      const int32_t lw = paint::text(ctx, f->small, line, "Mode", th->text.secondary, TextAlign::Left, s.px(2));
      char buf[24];
      std::snprintf(buf, sizeof buf, "%d / %d", static_cast<int>(std::lround(value())) + 1, count_);
      const IRect num{r.x + s.px(2) + lw + s.px(5), r.y, r.w / 2, textH};
      (void)paint::text(ctx, f->numeric, num, buf, v.pressed ? th->accent.primary : th->text.primary, TextAlign::Left);
      (void)paint::text(ctx, f->small, IRect{r.x + r.w / 3, r.y, r.w - r.w / 3, textH}, word_, T.degreeText, TextAlign::Right, 0, s.px(2));
    } else {
      (void)paint::text(ctx, f->small, line, "Mode", th->text.disabled, TextAlign::Left, s.px(2));
      (void)paint::text(ctx, f->small, IRect{r.x + r.w / 3, r.y, r.w - r.w / 3, textH}, "pick a MOS for its modes", th->text.disabled,
                        TextAlign::Right, 0, s.px(2));
    }
  }
  float x0, w;
  track(x0, w);
  const float cy = trackY();
  const float th2 = std::max(2.0f, std::round(s.exact(4.0f)));
  const Rect tr{x0, cy - th2 * 0.5f, x0 + w, cy + th2 * 0.5f};
  ctx.dl.addRoundedRectFilled(tr, th2 * 0.5f, on ? T.sliderTrack : setAlpha(T.sliderTrack, 0.5f));
  if (!on) return;
  const float one = std::max(1.0f, std::round(s.factor));
  const float xv = std::round(xOfMode(static_cast<int32_t>(std::lround(value()))));
  // The travel up to the thumb in the accent, a notch per mode (the passed ones lit), the thumb.
  ctx.dl.addRoundedRectFilled(Rect{x0, tr.y0, std::max(x0 + th2, xv), tr.y1}, th2 * 0.5f, setAlpha(th->accent.primary, 0.55f));
  const float nh = s.exact(5.0f);
  for (int32_t m = 0; m < count_; ++m) {
    const float x = std::round(xOfMode(m));
    ctx.dl.addRectFilled(Rect{x - one * 0.5f, cy - nh, x + one * 0.5f, cy + nh}, x <= xv ? th->accent.primary : T.dimText);
  }
  const Vec2 tc{xv, cy};
  const float rad = s.exact(v.pressed || v.hover ? 6.5f : 6.0f);
  ctx.dl.addCircleFilled(tc, rad, v.pressed ? th->text.primary : th->accent.primary);
  ctx.dl.addCircleStroke(tc, rad, T.sliderThumbEdge, s.exact(1.5f));
}

// --- the divisions box (GC.1) --------------------------------------------------------------------------------------

DivisionBox::DivisionBox(std::string name, ValueSpec spec) : DragBox(std::move(name), spec) {}

bool DivisionBox::onPointer(const PointerEvent& e) {
  if (editing()) return DragBox::onPointer(e);
  const float s = tree() ? tree()->scale() : 1.0f;
  switch (e.type) {
    case PointerType::Down:
      if (e.button != PointerButton::Left) return false;
      if (e.clickCount >= 2 || (e.mods & mod::kCtrl) != 0) {  // type a count
        dragEnd();
        beginEdit();
        return true;
      }
      dragStart(e.pos);
      return true;
    case PointerType::Move:
      if (!dragging()) return false;
      dragMove(e.pos, e.mods, (spec_.max - spec_.min) / (spec_.dragPixels * static_cast<double>(s)), false);  // sideways
      return true;
    default: return DragBox::onPointer(e);
  }
}

Cursor DivisionBox::cursorAt(Vec2 pos) const { return editing() ? Cursor::Text : (void(pos), Cursor::ResizeEW); }

void DivisionBox::paint(PaintContext& ctx) {
  if (editing()) {
    DragBox::paint(ctx);
    return;
  }
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const VisualState v = visualState();
  const IRect r = rect();
  const bool lit = (v.hover && !v.disabled) || v.pressed;
  paint::box(ctx.dl, r, ctx.scale.exact(th->radius.control), lit ? th->field.fillHover : th->field.fill,
             v.focus ? th->field.borderFocus : th->field.border);
  const ThemeFonts* f = ctx.res.uiFonts;
  TextSystem* ts = ctx.res.text;
  if (!f || !ts) return;
  // "÷" small and quiet, the count large: centred as one group.
  const std::string n = std::to_string(std::lround(value()));
  const std::string_view div = "\xC3\xB7";
  const int32_t gap = ctx.scale.px(4);
  const int32_t wd = static_cast<int32_t>(ts->measure(f->body, div)), wn = static_cast<int32_t>(ts->measure(f->title, n));
  const int32_t x = r.x + (r.w - (wd + gap + wn)) / 2;
  (void)paint::text(ctx, f->body, IRect{x, r.y, wd + 1, r.h}, div, th->text.secondary, TextAlign::Left);
  (void)paint::text(ctx, f->title, IRect{x + wd + gap, r.y, wn + 2, r.h}, n, v.pressed ? th->accent.primary : th->text.primary,
                    TextAlign::Left);
}

// --- the controls --------------------------------------------------------------------------------------------------

Controls::Controls(ControlsHost& host, Style style) : host_(host), style_(style) {
  const bool panel = style_ == Style::Panel;
  const bool wide = style_ != Style::Column;
  setLayout(LayoutKind::Column);
  setGap(panel ? 6 : 2);
  auto row = [this, panel](float h = 16.0f) -> Widget& {
    Widget& w = add<Widget>();
    w.setLayout(LayoutKind::Row);
    w.setHeight(Length::fixed(h));
    w.setGap(panel ? 4 : 2);
    if (panel) w.setAlign(Align::Start, Align::Center);
    return w;
  };
  // GC.1: the panel's captions (a fixed column, so the rows' controls line up).
  auto caption = [](Widget& r, const char* text, const char* name = "") {
    Label& l = r.add<Label>(name, text, FontRoleId::Small, TextTone::Secondary);
    l.setWidth(Length::fixed(56));
    return &l;
  };
  // A value control whose drag is one groove gesture: `make` builds the proposal from the gesture's base.
  auto gesture = [this](ValueControl& c, const char* label, std::function<doc::Groove(const doc::Groove&, double)> make,
                        std::function<void(double)> after = {}) {
    c.onGestureBegin = [this, label] { host_.grooveBegin(label); };
    c.onChange = [this, label, make = std::move(make), after = std::move(after)](double v) {
      if (!host_.grooveGestureOpen()) host_.grooveBegin(label);
      host_.groovePreview(make(host_.grooveBase(), v));
      if (after) after(v);
    };
    c.onGestureEnd = [this] { host_.grooveEnd(true); };
    c.onGestureCancel = [this] { host_.grooveEnd(false); };
  };
  static constexpr const char* kMosInfo =  // lint-static-ok: constant text
      "Turns the equal divisions into a rhythm of large (L) and small (s) steps, spread as evenly as possible — what a "
      "MOS scale is to an EDO. One entry per family: 3L 5s and 5L 3s are the same family, the hardness slider's left "
      "half plays the mirror, so the list reads as the rhythm sounds. 4L 4s is plain swing. The nodes move to match; "
      "drag them afterwards to offset by hand. Picking another MOS clears the hand-moved nodes.";
  static constexpr const char* kModeInfo =  // lint-static-ok: constant text
      "Which mode of the MOS the cycle plays: mode 1 is the brightest (its long steps earliest), each next one a "
      "generator step darker (3L 5s: LsLssLss, LssLsLss, LssLssLs, \xE2\x80\xA6). Hand-moved nodes keep their offsets.";

  ValueSpec ds;
  ds.min = 2.0;
  ds.max = static_cast<double>(doc::kMaxGrooveDivisions);
  ds.def = 4.0;
  ds.step = 1.0;
  ds.keyStep = 1.0;
  ds.dragPixels = panel ? 500.0 : 400.0;
  ds.decimals = 0;
  static constexpr const char* kDivInfo =  // lint-static-ok: constant text
      "How many equal steps the period has: one node between each two. It is also the grid of this track inside the "
      "section: the piano roll draws and snaps to these steps there. Changing it takes the pattern nearest to "
      "half large and half small, keeps the hardness and clears the hand-moved nodes.";

  ValueSpec as;
  as.min = 0.0;
  as.max = 100.0;
  as.def = 100.0;
  as.step = 1.0;
  as.keyStep = 1.0;
  as.dragPixels = 200.0;
  as.decimals = 0;
  as.unit = "%";
  auto makeAmount = [&](Widget& parent) {
    amount_ = &parent.add<DragBox>("amount", as);
    amount_->formatter = [](double v) { return std::to_string(std::lround(v)) + "%"; };
    amount_->setSpec(as);
    amount_->setInfo("Groove Amount", "How much of the groove plays: 100 % as drawn, 0 % straight (the nodes blended "
                                      "toward straight time).");
    gesture(*amount_, "Groove Amount", [](const doc::Groove& b, double v) {
      doc::Groove g = b;
      g.amount = static_cast<float>(std::clamp(v, 0.0, 100.0) / 100.0);
      return g;
    });
  };
  auto makeHardness = [&](Widget& parent) {
    hardness_ = &parent.add<HardnessSlider>("hardness");
    hardness_->setHeight(Length::fixed(panel ? 18.0f : 16.0f));
    hardness_->setInfo("Groove Hardness",
                       "The size of the MOS's large steps against its small ones, shown as L:s. The centre is equal steps "
                       "(the plain division); to the right the large steps grow until the small ones vanish (the number "
                       "at the right end: that many equal steps); to the left the family mirrors (3L 5s becomes 5L 3s) "
                       "down to the number at the left end. Snaps to 1:1, 3:2, 2:1, 3:1, 4:1 and their mirrors (Shift: "
                       "free). Hand-moved nodes keep their offsets. Double-click: equal.");
    gesture(
        *hardness_, "Groove Hardness", [](const doc::Groove& b, double v) { return doc::grooveSetHardness(b, v); },
        [this](double v) {
          // DR.4: with the family that sounds (left of centre 3L 5s plays as 5L 3s; the stored key stays).
          doc::Groove g;
          g.mos = hardness_->mos();
          g.hardness = static_cast<float>(v);
          host_.grooveStatus("Hardness L:s " + doc::grooveHardnessLabel(g.hardness) +
                             (g.mos.on() ? " · " + doc::grooveMosLabel(doc::grooveSoundingMos(g)) : std::string()));
        });
  };
  auto makeReset = [&](Widget& parent) {
    reset_ = &parent.add<Button>("reset", panel ? "Reset Nodes" : "Reset");
    reset_->setFocusable(false);
    reset_->setInfo("Reset Groove Nodes", "Clears the hand offsets: every node back where the divisions, the MOS, the "
                                          "hardness and the swing put it. One undo step.");
    reset_->onClick = [this] {
      host_.grooveApply(doc::grooveReset(host_.grooveShown()), "Reset Groove Nodes");
      host_.grooveControlsDone();
    };
  };
  ValueSpec ss;
  ss.min = -kSwingPercentMax;
  ss.max = kSwingPercentMax;
  ss.def = 0.0;
  ss.step = 1.0;
  ss.keyStep = 1.0;
  ss.dragPixels = 200.0;
  ss.decimals = 0;
  ss.unit = "%";
  auto makeSwing = [&](Widget& parent) {
    swing_ = &parent.add<Fader>("swing", ss, Fader::Orientation::Horizontal);
    swing_->setWidth(Length::flex(1));
    swing_->setInfo("Swing", "Moves every off-beat (every second step) later, or earlier to the left, by this much — the "
                             "same number as the arpeggiator's Groove: 100 % is half a step late, 67 % on eighths a "
                             "triplet feel. It works on top of a MOS; hand-moved nodes keep their offsets.");
    if (wide) {
      swingValue_ = &parent.add<Label>("swing-value", "0%", FontRoleId::Small, TextTone::Primary, panel ? TextAlign::Right : TextAlign::Left);
      swingValue_->setWidth(Length::fixed(34));
    }
    gesture(
        *swing_, "Swing", [](const doc::Groove& b, double v) { return withSwingPercent(b, v); },
        [this](double v) {
          char buf[32];
          std::snprintf(buf, sizeof buf, "Swing %+.0f %%", v);
          host_.grooveStatus(buf);
          showSwing(v);
        });
  };

  if (panel) {
    // GC.1: the MOS tiles, the mode slider, then captioned rows.
    picker_ = &add<MosPicker>("mos-picker");
    picker_->setHeight(Length::fixed(48));
    picker_->setFocusable(false);
    picker_->setInfo("Groove MOS", kMosInfo);
    picker_->onPick = [this](doc::GrooveMos p) {
      const doc::Groove cur = host_.grooveShown();
      const doc::Groove next = doc::grooveSetMosPair(cur, p.nL, p.nS);
      if (next == doc::normalizeGroove(cur)) return;
      host_.grooveApply(next, "Groove MOS");
      host_.grooveControlsDone();
    };
    mode_ = &add<ModeSlider>("mode");
    mode_->setHeight(Length::fixed(34));
    mode_->setFocusable(false);
    mode_->setInfo("Groove Mode", std::string(kModeInfo) + " Drag along the notches, click one, or use the wheel; a "
                                                           "drag round the circle's ring does the same.");
    gesture(*mode_, "Groove Mode",
            [](const doc::Groove& b, double v) { return doc::grooveSetRotation(b, static_cast<int32_t>(std::lround(v))); });

    Widget& r1 = row(26);
    caption(r1, "Steps");
    divDown_ = &r1.add<Button>("divisions-down", "\xE2\x88\x92");
    divDown_->setSize(Length::fixed(26), Length::fixed(22));
    divDown_->setFocusable(false);
    divDown_->setInfo("Fewer Steps", "One step fewer in the period (keeps the hardness, clears the hand-moved nodes). One undo step.");
    divDown_->onClick = [this] { stepDivisions(-1); };
    divisions_ = &r1.add<DivisionBox>("divisions", ds);
    divisions_->setSize(Length::flex(1), Length::fixed(24));
    divisions_->formatter = [](double v) { return "\xC3\xB7" + std::to_string(std::lround(v)); };
    divisions_->setSpec(ds);
    divisions_->setInfo("Groove Divisions", std::string(kDivInfo) + " Drag sideways or use the wheel; double-click to type a "
                                                                    "count.");
    gesture(*divisions_, "Groove Divisions", [](const doc::Groove& b, double v) { return doc::grooveSetDivisions(b, std::lround(v)); });
    divUp_ = &r1.add<Button>("divisions-up", "+");
    divUp_->setSize(Length::fixed(26), Length::fixed(22));
    divUp_->setFocusable(false);
    divUp_->setInfo("More Steps", "One step more in the period (keeps the hardness, clears the hand-moved nodes). One undo step.");
    divUp_->onClick = [this] { stepDivisions(+1); };

    Widget& r2 = row(18);
    caption(r2, "Hardness");
    makeHardness(r2);
    hardness_->setWidth(Length::flex(1));

    Widget& r3 = row(18);
    swingLabel_ = caption(r3, "Swing", "swing-label");
    makeSwing(r3);

    Widget& r4 = row(18);
    caption(r4, "Amount");
    makeAmount(r4);
    amount_->setWidth(Length::fixed(56));
    r4.add<Widget>().setWidth(Length::flex(1));
    makeReset(r4);
    reset_->setWidth(Length::fixed(84));
    syncMidiMap();
    return;
  }

  Widget& r1 = row();
  divisions_ = &r1.add<DragBox>("divisions", ds);
  // The roll's narrow column: "÷64" fits 26 px, which leaves the amount beside it room for "100%" (flex halves cut it).
  divisions_->setWidth(wide ? Length::flex(1) : Length::fixed(26));
  divisions_->formatter = [](double v) { return "\xC3\xB7" + std::to_string(std::lround(v)); };
  divisions_->setSpec(ds);
  divisions_->setInfo("Groove Divisions", kDivInfo);
  gesture(*divisions_, "Groove Divisions", [](const doc::Groove& b, double v) { return doc::grooveSetDivisions(b, std::lround(v)); });
  makeAmount(r1);
  amount_->setWidth(Length::flex(1));

  mos_ = &add<Dropdown>("mos", std::vector<std::string>{doc::grooveMosLabel({})}, 0);
  mos_->setHeight(Length::fixed(16));
  mos_->setFocusable(false);
  mos_->setInfo("Groove MOS", kMosInfo);
  mos_->onChange = [this](int32_t i) {
    const doc::Groove cur = host_.grooveShown();
    const std::vector<doc::GrooveMos> list = doc::grooveMosList(cur.divisions);
    const doc::GrooveMos m = i >= 1 && static_cast<size_t>(i) <= list.size() ? list[static_cast<size_t>(i - 1)] : doc::GrooveMos{};
    const doc::Groove next = doc::grooveSetMosPair(cur, m.nL, m.nS);
    if (next == doc::normalizeGroove(cur)) return;
    host_.grooveApply(next, "Groove MOS");
    host_.grooveControlsDone();
  };

  makeHardness(*this);

  Widget& r4 = row();
  ValueSpec rs;
  rs.min = 0.0;
  rs.max = 1.0;
  rs.def = 0.0;
  rs.step = 1.0;
  rs.keyStep = 1.0;
  rs.dragPixels = 200.0;
  rs.decimals = 0;
  rotation_ = &r4.add<DragBox>("rotation", rs);
  rotation_->setWidth(Length::fixed(26));  // ("R12": the Reset beside it keeps its word in the roll's column)
  rotation_->formatter = [](double v) { return "M" + std::to_string(std::lround(v) + 1); };  // GL.2: the mode, 1 = brightest
  rotation_->setSpec(rs);
  rotation_->setInfo("Groove Mode", kModeInfo);
  gesture(*rotation_, "Groove Mode",
          [](const doc::Groove& b, double v) { return doc::grooveSetRotation(b, static_cast<int32_t>(std::lround(v))); });
  makeReset(r4);
  reset_->setWidth(Length::flex(1));

  Widget& r5 = row();
  // GR.14: the swing as a number. The roll's column is too narrow for a third item, so there the label itself reads
  // the number whenever there is swing ("Swing" at 0).
  swingLabel_ = &r5.add<Label>("swing-label", "Swing", FontRoleId::Small, TextTone::Secondary);
  swingLabel_->setWidth(Length::fixed(35));
  makeSwing(r5);
  syncMidiMap();
}

// ---- MM.2: MIDI Map mode --------------------------------------------------------------------------------------------

std::vector<Controls::Mappable> Controls::mappables() const {
  std::vector<Mappable> out;
  out.push_back({hardness_, doc::ParamKind::GrooveHardness});
  out.push_back({swing_, doc::ParamKind::GrooveSwing});
  if (rotation_ != nullptr) out.push_back({rotation_, doc::ParamKind::GrooveMode});
  if (mode_ != nullptr) out.push_back({mode_, doc::ParamKind::GrooveMode});
  return out;
}

std::optional<doc::ParamRef> Controls::mappableParam(doc::ParamKind k) const {
  ViewContext* ctx = host_.grooveContext();
  if (ctx == nullptr || !ctx->doc()) return std::nullopt;
  std::optional<doc::ParamRef> r = host_.grooveParam(k);
  if (r && !doc::paramTargetExists(*ctx->doc(), *r)) r.reset();
  return r;
}

void Controls::syncMidiMap() {
  ViewContext* ctx = host_.grooveContext();
  if (ctx == nullptr) return;
  if (!mapSubscribed_) {
    mapSubscribed_ = true;
    mapSub_ = ctx->observe([this](uint32_t bits) {
      if (bits & view_change::kMidiMap) syncMidiMap();
    });
  }
  const bool on = ctx->midiMapMode();
  if (on != mapMode_) {
    mapMode_ = on;
    // While on, a press on a mappable control reaches onPointer (it picks the control) instead of moving it.
    for (const Mappable& m : mappables()) m.widget->setHittable(!on);
  }
  markDirty();
}

void Controls::paintOver(PaintContext& pc) {
  ViewContext* ctx = host_.grooveContext();
  if (ctx == nullptr || !ctx->doc()) return;
  const doc::Project& p = *ctx->doc();
  if (!mapMode_ && doc::controlMappingsOf(p).empty()) return;
  const std::optional<ViewContext::MidiMapTarget>& picked = ctx->midiMapTarget();
  for (const Mappable& m : mappables()) {
    if (!m.widget->visible()) continue;
    const std::optional<doc::ParamRef> r = mappableParam(m.kind);
    if (!r) continue;
    paintMidiMapMark(pc, m.widget->rect(), mapMode_, doc::findControlMapping(p, *r), picked && picked->ref == *r);
  }
}

void Controls::stepDivisions(int32_t delta) {
  const doc::Groove cur = host_.grooveShown();
  const int64_t n = std::clamp<int64_t>(static_cast<int64_t>(cur.divisions) + delta, 2, doc::kMaxGrooveDivisions);
  const doc::Groove next = doc::grooveSetDivisions(cur, n);
  if (next.divisions == cur.divisions) return;
  host_.grooveApply(next, "Groove Divisions");
  host_.grooveControlsDone();
}

bool Controls::onPointer(const PointerEvent& e) {
  if (mapMode_ && e.type == PointerType::Down && e.button == PointerButton::Left) {  // MM.2: a pick
    ViewContext* ctx = host_.grooveContext();
    for (const Mappable& m : mappables())
      if (m.widget->visible() && m.widget->rect().contains(e.pos)) {
        if (const std::optional<doc::ParamRef> r = mappableParam(m.kind); r && ctx != nullptr) {
          ctx->setMidiMapTarget(ViewContext::MidiMapTarget{*r, {}});
          markDirty();
        }
        return true;  // (a control that cannot be mapped now does not move either)
      }
    return false;
  }
  if (e.type != PointerType::Down || e.button != PointerButton::Right || !host_.grooveCanAutomate()) return false;
  doc::ParamKind k;
  if (hardness_->rect().contains(e.pos)) k = doc::ParamKind::GrooveHardness;
  else if (swing_->rect().contains(e.pos) || swingLabel_->rect().contains(e.pos)) k = doc::ParamKind::GrooveSwing;
  else if ((rotation_ != nullptr && rotation_->rect().contains(e.pos)) || (mode_ != nullptr && mode_->rect().contains(e.pos)))
    k = doc::ParamKind::GrooveMode;
  else return false;
  ControlsHost* host = &host_;
  std::vector<MenuItem> items;
  items.push_back(MenuItem::item("Show Automation", [host, k] { host->grooveShowAutomation(k); }));
  if (const std::optional<doc::ParamRef> r = mappableParam(k)) appendMidiLearnItems(items, *host_.grooveContext(), *r);  // MM.1
  (void)openContextMenu(*this, e.pos, std::move(items));
  return true;
}

void Controls::showSwing(double percent) {
  const long v = std::lround(percent);
  if (style_ != Style::Column) {
    if (std::string t = std::to_string(v) + "%"; t != swingValue_->text()) swingValue_->setText(std::move(t));
    return;
  }
  std::string t = v == 0 ? std::string("Swing") : std::to_string(v) + "%";
  if (t != swingLabel_->text()) swingLabel_->setText(std::move(t));
}

void Controls::refresh() {
  if (!host_.grooveEditable()) {
    markDirty();
    return;
  }
  const doc::Groove g = host_.grooveShown();
  if (!divisions_->inGesture()) divisions_->setValue(static_cast<double>(g.divisions));
  if (divDown_ != nullptr && divDown_->enabled() != (g.divisions > 2)) divDown_->setEnabled(g.divisions > 2);
  if (divUp_ != nullptr && divUp_->enabled() != (g.divisions < doc::kMaxGrooveDivisions))
    divUp_->setEnabled(g.divisions < doc::kMaxGrooveDivisions);
  if (!amount_->inGesture()) amount_->setValue(static_cast<double>(g.amount) * 100.0);
  if (picker_ != nullptr) picker_->setGroove(g);
  if (mos_ != nullptr) {
    // GC.1: one entry per family, labelled as it sounds (rebuilt when the count or the mirrored side changes).
    const bool mirrored = doc::grooveMosMirrored(g);
    const std::vector<doc::GrooveMos> list = doc::grooveMosList(g.divisions);
    int32_t mosIndex = 0;
    for (size_t i = 0; i < list.size(); ++i)
      if (doc::grooveIsMosFamily(g, list[i])) mosIndex = static_cast<int32_t>(i) + 1;
    if (mosFor_ != g.divisions || mosMirrored_ != mirrored) {
      mosFor_ = g.divisions;
      mosMirrored_ = mirrored;
      std::vector<std::string> items{doc::grooveMosLabel({})};
      for (const doc::GrooveMos m : list) items.push_back(doc::grooveMosLabel(doc::grooveMosPairShown(g, m)));
      mos_->setItems(std::move(items), mosIndex);
    } else {
      mos_->setIndex(mosIndex);
    }
  }
  hardness_->setMos(g.mos);
  if (hardness_->enabled() != g.mos.on()) hardness_->setEnabled(g.mos.on());
  if (!hardness_->inGesture()) hardness_->setValue(static_cast<double>(g.hardness));
  const int32_t modes = g.mos.on() ? doc::grooveModeCount(g.mos) : 0;
  if (rotation_ != nullptr) {
    if (!rotation_->inGesture()) {
      ValueSpec rs = rotation_->spec();
      const double top = static_cast<double>(std::max(1, modes - 1));  // GL.2: the modes
      if (rs.max != top) {
        rs.max = top;
        rotation_->setSpec(rs);
      }
      rotation_->setValue(static_cast<double>(g.mos.rotation));
    }
    if (rotation_->enabled() != g.mos.on()) rotation_->setEnabled(g.mos.on());
  }
  if (mode_ != nullptr) {
    if (!mode_->inGesture()) {
      mode_->setModes(modes, g.mos.on() ? doc::grooveWord(g) : std::string());
      mode_->setValue(static_cast<double>(g.mos.rotation));
    } else {
      mode_->setModes(mode_->count(), g.mos.on() ? doc::grooveWord(g) : std::string());  // the word follows the drag
    }
  }
  if (reset_->enabled() != !g.offsets.empty()) reset_->setEnabled(!g.offsets.empty());
  if (!swing_->inGesture()) swing_->setValue(std::round(swingPercentOf(g)));
  showSwing(swing_->value());
  markDirty();
}

}  // namespace pq::views::groove
