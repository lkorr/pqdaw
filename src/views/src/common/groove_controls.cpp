// GM.2: the shared groove header controls (groove_controls.h).

#include "groove_controls.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "groove_editor.h"
#include "paint.h"
#include "pq/ui/overlay.h"
#include "pq/ui/theme.h"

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

// --- the controls --------------------------------------------------------------------------------------------------

Controls::Controls(ControlsHost& host, bool wide) : host_(host), wide_(wide) {
  setLayout(LayoutKind::Column);
  setGap(2);
  auto row = [this]() -> Widget& {
    Widget& w = add<Widget>();
    w.setLayout(LayoutKind::Row);
    w.setHeight(Length::fixed(16));
    w.setGap(2);
    return w;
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

  Widget& r1 = row();
  ValueSpec ds;
  ds.min = 2.0;
  ds.max = static_cast<double>(doc::kMaxGrooveDivisions);
  ds.def = 4.0;
  ds.step = 1.0;
  ds.keyStep = 1.0;
  ds.dragPixels = 400.0;
  ds.decimals = 0;
  divisions_ = &r1.add<DragBox>("divisions", ds);
  // The roll's narrow column: "÷64" fits 26 px, which leaves the amount beside it room for "100%" (flex halves cut it).
  divisions_->setWidth(wide_ ? Length::flex(1) : Length::fixed(26));
  divisions_->formatter = [](double v) { return "\xC3\xB7" + std::to_string(std::lround(v)); };
  divisions_->setSpec(ds);
  divisions_->setInfo("Groove Divisions",
                      "How many equal steps the period has: one node between each two. It is also the grid of this track "
                      "inside the section: the piano roll draws and snaps to these steps there. Changing it clears the "
                      "MOS and the hand-moved nodes.");
  gesture(*divisions_, "Groove Divisions", [](const doc::Groove& b, double v) { return doc::grooveSetDivisions(b, std::lround(v)); });
  ValueSpec as;
  as.min = 0.0;
  as.max = 100.0;
  as.def = 100.0;
  as.step = 1.0;
  as.keyStep = 1.0;
  as.dragPixels = 200.0;
  as.decimals = 0;
  as.unit = "%";
  amount_ = &r1.add<DragBox>("amount", as);
  amount_->formatter = [](double v) { return std::to_string(std::lround(v)) + "%"; };
  amount_->setSpec(as);
  amount_->setWidth(Length::flex(1));
  amount_->setInfo("Groove Amount", "How much of the groove plays: 100 % as drawn, 0 % straight (the nodes blended "
                                    "toward straight time).");
  gesture(*amount_, "Groove Amount", [](const doc::Groove& b, double v) {
    doc::Groove g = b;
    g.amount = static_cast<float>(std::clamp(v, 0.0, 100.0) / 100.0);
    return g;
  });

  mos_ = &add<Dropdown>("mos", std::vector<std::string>{doc::grooveMosLabel({})}, 0);
  mos_->setHeight(Length::fixed(16));
  mos_->setFocusable(false);
  mos_->setInfo("Groove MOS",
                "Turns the equal divisions into a rhythm of large (L) and small (s) steps, spread as evenly as possible "
                "— what a MOS scale is to an EDO. Every split of the division count is listed (4L 4s is plain swing). "
                "The nodes move to match; drag them afterwards to offset by hand. Picking another MOS clears the "
                "hand-moved nodes.");
  mos_->onChange = [this](int32_t i) {
    const doc::Groove cur = host_.grooveShown();
    const std::vector<doc::GrooveMos> list = doc::grooveMosList(cur.divisions);
    const doc::GrooveMos m = i >= 1 && static_cast<size_t>(i) <= list.size() ? list[static_cast<size_t>(i - 1)] : doc::GrooveMos{};
    host_.grooveApply(doc::grooveSetMos(cur, m.nL, m.nS), "Groove MOS");
    host_.grooveControlsDone();
  };

  hardness_ = &add<HardnessSlider>("hardness");
  hardness_->setHeight(Length::fixed(16));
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
  rotation_->setInfo("Groove Mode", "Which mode of the MOS the cycle plays: M1 is the brightest (its long steps earliest), "
                                    "each next one a generator step darker (3L 5s: LsLssLss, LssLsLss, LssLssLs, â¦). "
                                    "Hand-moved nodes keep their offsets.");
  gesture(*rotation_, "Groove Mode",
          [](const doc::Groove& b, double v) { return doc::grooveSetRotation(b, static_cast<int32_t>(std::lround(v))); });
  reset_ = &r4.add<Button>("reset", "Reset");
  reset_->setWidth(Length::flex(1));
  reset_->setFocusable(false);
  reset_->setInfo("Reset Groove Nodes", "Clears the hand offsets: every node back where the divisions, the MOS, the "
                                        "hardness and the swing put it. One undo step.");
  reset_->onClick = [this] {
    host_.grooveApply(doc::grooveReset(host_.grooveShown()), "Reset Groove Nodes");
    host_.grooveControlsDone();
  };

  Widget& r5 = row();
  // GR.14: the swing as a number. The roll's column is too narrow for a third item, so there the label itself reads
  // the number whenever there is swing ("Swing" at 0).
  swingLabel_ = &r5.add<Label>("swing-label", "Swing", FontRoleId::Small, TextTone::Secondary);
  swingLabel_->setWidth(Length::fixed(35));
  ValueSpec ss;
  ss.min = -kSwingPercentMax;
  ss.max = kSwingPercentMax;
  ss.def = 0.0;
  ss.step = 1.0;
  ss.keyStep = 1.0;
  ss.dragPixels = 200.0;
  ss.decimals = 0;
  ss.unit = "%";
  swing_ = &r5.add<Fader>("swing", ss, Fader::Orientation::Horizontal);
  swing_->setWidth(Length::flex(1));
  swing_->setInfo("Swing", "Moves every off-beat (every second step) later, or earlier to the left, by this much — the "
                           "same number as the arpeggiator's Groove: 100 % is half a step late, 67 % on eighths a "
                           "triplet feel. It works on top of a MOS; hand-moved nodes keep their offsets.");
  if (wide_) {
    swingValue_ = &r5.add<Label>("swing-value", "0%", FontRoleId::Small, TextTone::Primary);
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
}

bool Controls::onPointer(const PointerEvent& e) {
  if (e.type != PointerType::Down || e.button != PointerButton::Right || !host_.grooveCanAutomate()) return false;
  doc::ParamKind k;
  if (hardness_->rect().contains(e.pos)) k = doc::ParamKind::GrooveHardness;
  else if (swing_->rect().contains(e.pos) || swingLabel_->rect().contains(e.pos)) k = doc::ParamKind::GrooveSwing;
  else if (rotation_->rect().contains(e.pos)) k = doc::ParamKind::GrooveMode;
  else return false;
  ControlsHost* host = &host_;
  std::vector<MenuItem> items;
  items.push_back(MenuItem::item("Show Automation", [host, k] { host->grooveShowAutomation(k); }));
  (void)openContextMenu(*this, e.pos, std::move(items));
  return true;
}

void Controls::showSwing(double percent) {
  const long v = std::lround(percent);
  if (wide_) {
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
  if (!amount_->inGesture()) amount_->setValue(static_cast<double>(g.amount) * 100.0);
  const int32_t mosIndex = g.mos.on() ? g.mos.nL : 0;  // the list is a = 1 … n − 1 after "—"
  if (mosFor_ != g.divisions) {
    mosFor_ = g.divisions;
    std::vector<std::string> items{doc::grooveMosLabel({})};
    for (const doc::GrooveMos m : doc::grooveMosList(g.divisions)) items.push_back(doc::grooveMosLabel(m));
    mos_->setItems(std::move(items), mosIndex);
  } else {
    mos_->setIndex(mosIndex);
  }
  hardness_->setMos(g.mos);
  if (hardness_->enabled() != g.mos.on()) hardness_->setEnabled(g.mos.on());
  if (!hardness_->inGesture()) hardness_->setValue(static_cast<double>(g.hardness));
  if (!rotation_->inGesture()) {
    ValueSpec rs = rotation_->spec();
    const double top = static_cast<double>(std::max(1, doc::grooveModeCount(g.mos) - 1));  // GL.2: the modes
    if (rs.max != top) {
      rs.max = top;
      rotation_->setSpec(rs);
    }
    rotation_->setValue(static_cast<double>(g.mos.rotation));
  }
  if (rotation_->enabled() != g.mos.on()) rotation_->setEnabled(g.mos.on());
  if (reset_->enabled() != !g.offsets.empty()) reset_->setEnabled(!g.offsets.empty());
  if (!swing_->inGesture()) swing_->setValue(std::round(swingPercentOf(g)));
  showSwing(swing_->value());
  markDirty();
}

}  // namespace pq::views::groove
