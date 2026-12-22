// FD.3 (docs/plans/FD.md "FD.3"; pq/document/modules.h "Spread"): the Spread module's face elements.
//
// "spread"       THE LINE — the module's N values as ticks on a horizontal line, between two draggable handles.
//   bindings  slot 0: a Control binding on Min, slot 1: one on Max (value blocks), slot 2: a Setting binding on the
//             Spread group (any of its settings: the element reads the group's shape, seed and lane count from the
//             document, once per document and target revision, so a paint looks nothing up).
//   axis      the line is the controls' knob travel, 0 at its left end, 1 at its right: a handle sits at its control's
//             position. Tick i sits between the handles at t_i (doc::spreadFractions) — in VALUE when Min and Max share
//             a curve that is not straight (the tick is then where a knob on that curve would stand at the lane's
//             value), else straight in travel. Ticks follow the handles live (a drag is param writes: no compile) and
//             the shape, seed and N (a new document).
//   drag      a press takes the nearer handle (left of both: the left one, right of both: the right one) and drags it
//             along the line, relative, one store gesture = one undo step (Shift: fine; the curve's detents hold);
//             double-click: that control's default. The handles may cross (Max below Min: the lanes run downwards).
//   readouts  Min's value over the line's left end, Max's over its right (the controls' own units).
//   cables    a cable dropped on the line lands on the nearer handle's control (controlAt); each handle is a control
//             for the host (visitControls, anchorFor): automation LEDs, modulation rings, the ghost.
//
// "spreadshape"  THE SHAPE CELLS — Even | Random | Scatter, the shape lit, and for Random the seed cell ("#12").
//   binding   slot 0: a Setting binding on the Spread group's kSpreadShapeSetting (read from the document as above).
//   click     a shape cell runs doc::ops::setSpread with that shape, the seed cell with the next seed (reshuffle) —
//             through PanelTarget::run: one undo step, the module's inside rebuilt (this element may be gone by then:
//             the click touches only the target and the group id). The lit shape does nothing.
//   value     selection() is the shape's index (Visibility).
// UI thread only.

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "elements_internal.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/model.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr float kTextPx = 7.5f;

// What the Spread group `b` names holds now (cached by its users per document and target revision).
struct SpreadState {
  bool valid = false;
  doc::SpreadShape shape = doc::SpreadShape::Even;
  uint32_t lanes = 0, seed = 0;
  std::vector<float> t;  // the lanes' fractions
};
SpreadState readSpread(const PanelTarget& t, const doc::Binding* b) {
  SpreadState s;
  const doc::Project* p = t.project();
  if (p == nullptr || b == nullptr) return s;
  const doc::Device* d = doc::findDevice(*p, b->device).device;
  if (d == nullptr) return s;
  const doc::DeviceValue* shape = d->setting(doc::kSpreadShapeSetting);
  const doc::DeviceValue* lanes = d->setting(doc::kLaneCountSetting);
  const doc::DeviceValue* seed = d->setting(doc::kSpreadSeedSetting);
  if (shape == nullptr || lanes == nullptr || !(shape->value >= 0.0 && shape->value <= 2.0) ||
      !(lanes->value >= 1.0 && lanes->value <= doc::kMaxLaneCount))
    return s;
  s.shape = static_cast<doc::SpreadShape>(static_cast<uint8_t>(shape->value));
  s.lanes = static_cast<uint32_t>(lanes->value);
  s.seed = seed != nullptr && seed->value >= 0.0 && seed->value <= doc::kSpreadMaxSeed ? static_cast<uint32_t>(seed->value) : 0u;
  s.t = doc::spreadFractions(s.shape, s.lanes, s.seed);
  s.valid = !s.t.empty();
  return s;
}

// The cache both elements keep of it.
class SpreadCache {
public:
  const SpreadState& of(const PanelTarget& t, const doc::Binding* b) const {
    const doc::Project* p = t.project();
    const uint64_t rev = t.revision();
    if (p != of_ || rev != rev_ || !read_) {
      of_ = p;
      rev_ = rev;
      read_ = true;
      state_ = readSpread(t, b);
      ++serial_;
    }
    return state_;
  }
  uint64_t serial() const noexcept { return serial_; }

private:
  mutable const doc::Project* of_ = nullptr;
  mutable uint64_t rev_ = 0, serial_ = 0;
  mutable bool read_ = false;
  mutable SpreadState state_;
};

uint64_t mixKey(uint64_t h, uint64_t v) noexcept {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  return h;
}

// ---- the line -----------------------------------------------------------------------------------------------------

constexpr std::string_view kLineSlots[] = {"min", "max", "spread"};

class SpreadLine final : public ValueElement {
public:
  using ValueElement::ValueElement;

  // ---- static layer: the groove ----
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return th.face.track; }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    p.roundedRect({x0(), lineY() - 1.0f, x1(), lineY() + 1.0f}, 1.0f, ui::rgba(255, 255, 255));
  }

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    const double pmin = pos(t, 0), pmax = pos(t, 1);
    const float xa = xOf(pmin), xb = xOf(pmax), y = lineY();
    if (!env.ghost) lastX_[0] = xa, lastX_[1] = xb;  // where a cable finds the handles
    const Rgba accent = th.face.value;
    // The span between the handles, then the lanes' ticks on it.
    if (std::fabs(xb - xa) > 0.2f) p.roundedRect({std::min(xa, xb), y - 1.0f, std::max(xa, xb), y + 1.0f}, 1.0f, ui::mulAlpha(accent, 0.45f));
    for (const float x : ticks(t, pmin, pmax)) p.line({x, y - kTickHalf}, {x, y + kTickHalf}, 1.1f, accent);
    // The handles (Min's and Max's), a ring round a driven one.
    for (size_t s = 0; s < 2; ++s) {
      const doc::Binding* b = binding(s);
      if (b == nullptr) continue;
      const float x = s == 0 ? xa : xb;
      const bool hot = (env.hovered && hover_ == static_cast<int32_t>(s)) || (drag_ && slot_ == s);
      const Rgba cap = !editable(t, s) ? ui::lerp(th.face.track, th.face.handle, 0.5f) : hot ? ui::lerp(th.face.handle, th.face.value, 0.35f) : th.face.handle;
      const Rect h{x - kHandleHalfW, y - kHandleHalfH, x + kHandleHalfW, y + kHandleHalfH};
      if (t.driven(*b)) outlineRect(p, {h.x0 - 2.0f, h.y0 - 2.0f, h.x1 + 2.0f, h.y1 + 2.0f}, 3.0f, 1.1f, th.face.valueDriven);
      p.roundedRect({h.x0 - 1.0f, h.y0 - 1.0f, h.x1 + 1.0f, h.y1 + 1.0f}, 2.0f, ui::mulAlpha(th.face.body, 0.9f));
      p.roundedRect(h, 1.5f, cap);
    }
    // The readouts: Min's left, Max's right.
    if (const doc::Binding* b = binding(0)) p.textAligned({x0() - 2.0f, kReadoutY}, readout(t, *b, pmin, 0), kTextPx, th.face.ink, 0.0f);
    if (const doc::Binding* b = binding(1)) p.textAligned({x1() + 2.0f, kReadoutY}, readout(t, *b, pmax, 1), kTextPx, th.face.ink, 1.0f);
  }
  uint64_t liveKey(const PanelTarget& t) const override {
    (void)cache_.of(t, binding(2));
    uint64_t h = mixKey(0x53505244ull, cache_.serial());
    for (size_t s = 0; s < 2; ++s) {
      const doc::Binding* b = binding(s);
      if (b == nullptr) continue;
      h = mixKey(h, t.info(*b).generation);
      h = mixKey(h, std::bit_cast<uint64_t>(t.position(*b)));
      h = mixKey(h, t.driven(*b) ? 1u : 0u);
      if (const std::optional<double> g = t.ghostPosition(*b)) h = mixKey(h, std::bit_cast<uint64_t>(*g));  // a ghost that moved
    }
    h = mixKey(h, static_cast<uint64_t>(hover_ + 1) | (drag_ ? 0x100u : 0u) | (static_cast<uint64_t>(slot_) << 12));
    return h == kAnyChange ? h - 1 : h;
  }

  // ---- interaction ----
  bool interactive() const noexcept override { return true; }
  bool hit(Vec2 l) const noexcept override {
    return l.x >= x0() - kHandleHalfW - 3.0f && l.x <= x1() + kHandleHalfW + 3.0f && std::fabs(l.y - lineY()) <= kHandleHalfH + 2.0f;
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    if (e.kind == K::Move && !drag_) {
      const int32_t h = hit(e.local) ? static_cast<int32_t>(nearest(t, e.local.x)) : -1;
      const bool changed = h != hover_;
      hover_ = h;
      return changed;
    }
    if (e.kind == K::Leave && !drag_) {
      const bool changed = hover_ != -1;
      hover_ = -1;
      return changed;
    }
    if (e.kind == K::Down) {
      if (e.button != ui::PointerButton::Left) return false;
      const size_t s = nearest(t, e.local.x);
      const doc::Binding* b = binding(s);
      if (b == nullptr || !editable(t, s)) return false;
      if (e.clicks >= 2) {
        t.reset(*b);
        return true;
      }
      slot_ = s;
      drag_ = true;
      startDev_ = e.device;
      start_[s] = pos(t, s);
      t.begin(*b, s == 0 ? "Spread Min" : "Spread Max");
      return true;
    }
    if (e.kind == K::Move && drag_) {
      const double px = static_cast<double>(e.device.x) - startDev_.x;
      const double axis = static_cast<double>((x1() - x0()) * e.pxPerUnit);
      t.setPosition(*binding(slot_), std::clamp(travelled(t, e, slot_, px, axis), 0.0, 1.0));
      return true;
    }
    if (e.kind == K::Up && drag_) {
      endDrag(t);
      return true;
    }
    return false;
  }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::ResizeEW; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    const SpreadState& s = cache_.of(t, binding(2));
    title = "Spread";
    if (!s.valid || binding(0) == nullptr || binding(1) == nullptr) {
      body = "Not bound to a Spread module.";
      return;
    }
    body = std::to_string(s.lanes) + " lanes from " + t.format(*binding(0), pos(t, 0)) + " to " + t.format(*binding(1), pos(t, 1)) + ", " +
           std::string(doc::spreadShapeName(s.shape)) +
           ". Drag the handles: Min and Max (Shift: fine, double-click: default). Each tick is a lane's value.";
  }
  // The handle a cable dropped at `local` lands on.
  const doc::Binding* controlAt(Vec2 local) const override {
    // (No target here: by the handles' places at the last paint.)
    return binding(std::fabs(local.x - lastX_[0]) <= std::fabs(local.x - lastX_[1]) ? 0 : 1);
  }
  std::optional<ControlAnchor> anchorFor(const doc::Binding& want, bool /*shownOnly*/) const override {
    for (size_t s = 0; s < 2; ++s)
      if (const doc::Binding* b = binding(s); b != nullptr && *b == want) return ControlAnchor{{lastX_[s], lineY()}, kHandleHalfH, kHandleHalfW + 2.0f};
    return std::nullopt;
  }
  void visitControls(const ControlVisitor& fn) const override {
    for (size_t s = 0; s < 2; ++s)
      if (const doc::Binding* b = binding(s); b != nullptr && b->kind == doc::BindingKind::Control)
        fn(*b, {lastX_[s] - kHandleHalfW - 2.0f, lineY() - kHandleHalfH - 2.0f, lastX_[s] + kHandleHalfW + 2.0f, lineY() + kHandleHalfH + 2.0f});
  }

private:
  static constexpr float kHandleHalfW = 2.5f, kHandleHalfH = 7.0f, kTickHalf = 4.5f, kReadoutY = 3.5f;
  float x0() const noexcept { return 5.0f; }
  float x1() const noexcept { return std::max(6.0f, desc_.w - 5.0f); }
  float lineY() const noexcept { return desc_.h - kHandleHalfH - 2.0f; }
  float xOf(double position) const noexcept { return x0() + (x1() - x0()) * static_cast<float>(std::clamp(position, 0.0, 1.0)); }
  // The nearer handle to x (both at one place: the left one from its left, the right one from its right).
  size_t nearest(const PanelTarget& t, float x) const {
    const float xa = xOf(pos(t, 0)), xb = xOf(pos(t, 1));
    const float da = std::fabs(x - xa), db = std::fabs(x - xb);
    if (da != db) return da < db ? 0 : 1;
    return (x < xa) == (xa <= xb) ? 0 : 1;
  }
  // The ticks' x for the handles at pmin / pmax (cached: recomputed when a handle, the curves or the lanes changed).
  const std::vector<float>& ticks(const PanelTarget& t, double pmin, double pmax) {
    const SpreadState& s = cache_.of(t, binding(2));
    const BoundInfo& a = bound(t, 0);
    const BoundInfo& b = bound(t, 1);
    const uint64_t key = mixKey(mixKey(mixKey(cache_.serial(), std::bit_cast<uint64_t>(pmin)), std::bit_cast<uint64_t>(pmax)),
                                mixKey(a.generation, b.generation));
    if (key == tickKey_ && ticksValid_) return ticks_;
    tickKey_ = key;
    ticksValid_ = true;
    ticks_.clear();
    if (!s.valid) return ticks_;
    // One bent curve for both: the tick stands where that curve's knob gives the lane's value; else straight in travel.
    const bool byValue = a.valid && b.valid && a.curve == b.curve && !dsp::curveIsLinear(a.curve);
    const double vmin = byValue ? dsp::evalCurve(a.curve, pmin) : 0.0, vmax = byValue ? dsp::evalCurve(a.curve, pmax) : 0.0;
    for (const float f : s.t) {
      const double p = byValue ? dsp::curvePosition(a.curve, vmin + (vmax - vmin) * static_cast<double>(f), pmin + (pmax - pmin) * f)
                               : pmin + (pmax - pmin) * static_cast<double>(f);
      ticks_.push_back(xOf(p));
    }
    return ticks_;
  }
  const std::string& readout(const PanelTarget& t, const doc::Binding& b, double position, size_t s) {
    const uint64_t gen = t.info(b).generation;
    if (gen != textGen_[s] || position != textPos_[s]) {
      textGen_[s] = gen;
      textPos_[s] = position;
      text_[s] = t.format(b, position);
    }
    return text_[s];
  }

  SpreadCache cache_;
  std::vector<float> ticks_;
  uint64_t tickKey_ = 0;
  bool ticksValid_ = false;
  float lastX_[2] = {0.0f, 0.0f};
  std::string text_[2];
  uint64_t textGen_[2] = {~0ull, ~0ull};
  double textPos_[2] = {-1.0, -1.0};
  size_t slot_ = 0;
  int32_t hover_ = -1;
};

std::unique_ptr<Element> makeSpreadLine(const doc::PanelElement& d) { return std::make_unique<SpreadLine>(d); }

// ---- the shape cells ------------------------------------------------------------------------------------------------

constexpr std::string_view kShapeSlots[] = {"shape"};
constexpr size_t kShapes = 3;
constexpr size_t kSeedCell = kShapes;  // the fourth cell (Random only)

class SpreadShapeCells final : public Element {
public:
  using Element::Element;

  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return ui::lerp(th.face.body, th.face.track, 0.6f); }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    for (size_t k = 0; k < kShapes; ++k) p.roundedRect(cell(k), 3.0f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    if (env.target == nullptr) return;
    const SpreadState& s = cache_.of(*env.target, binding());
    for (size_t k = 0; k < kShapes; ++k) {
      const Rect c = cell(k);
      const bool on = s.valid && static_cast<size_t>(s.shape) == k;
      if (on) p.roundedRect(c, 3.0f, th.face.value);
      else if (env.hovered && static_cast<int32_t>(k) == hoverCell_) p.roundedRect(c, 3.0f, ui::mulAlpha(th.face.hover, 0.35f));
      p.text({(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f}, doc::spreadShapeName(static_cast<doc::SpreadShape>(k)), kTextPx,
             on ? th.face.body : th.face.ink);
    }
    if (s.valid && s.shape == doc::SpreadShape::Random) {  // the seed: a click reshuffles
      const Rect c = cell(kSeedCell);
      const bool hot = env.hovered && hoverCell_ == static_cast<int32_t>(kSeedCell);
      p.roundedRect(c, 3.0f, hot ? ui::mulAlpha(th.face.hover, 0.35f) : ui::lerp(th.face.body, th.face.track, 0.6f));
      p.text({(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f}, "#" + std::to_string(s.seed), kTextPx, th.face.value);
    }
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& t) const override {
    const SpreadState& s = cache_.of(t, binding());
    return (static_cast<uint64_t>(s.seed) << 16) | (static_cast<uint64_t>(s.shape) << 8) | (s.valid ? 0x80u : 0u) |
           static_cast<uint64_t>(static_cast<uint8_t>(hoverCell_ + 1));
  }

  bool interactive() const noexcept override { return true; }
  bool hit(Vec2 l) const noexcept override { return cellAt(l) >= 0; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind == FacePointer::Kind::Move || e.kind == FacePointer::Kind::Leave) {
      const int32_t h = e.kind == FacePointer::Kind::Move ? shownCell(t, e.local) : -1;
      const bool changed = h != hoverCell_;
      hoverCell_ = h;
      return changed;
    }
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    const int32_t k = shownCell(t, e.local);
    const doc::Binding* b = binding();
    if (k < 0) return false;
    const SpreadState& s = cache_.of(t, b);
    if (b == nullptr || !s.valid) return true;
    doc::ops::SpreadChange change;
    if (static_cast<size_t>(k) == kSeedCell) change.seed = doc::spreadNextSeed(s.seed);
    else if (static_cast<size_t>(k) != static_cast<size_t>(s.shape)) change.shape = static_cast<doc::SpreadShape>(k);
    else return true;  // the lit shape
    const doc::DeviceId group = b->device;
    (void)t.run([group, change](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setSpread(p, ids, group, change); });
    return true;
  }
  // SW.U4: the arrows choose the next / previous shape (Right / Down: next). (A new Random seed: a click on its cell.)
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (!e.down || (e.mods & ui::mod::kChordMask) != 0) return false;
    const int dir = e.key == ui::key::kRight || e.key == ui::key::kDown ? 1 : e.key == ui::key::kLeft || e.key == ui::key::kUp ? -1 : 0;
    const doc::Binding* b = binding();
    if (dir == 0 || b == nullptr) return false;
    const SpreadState& s = cache_.of(t, b);
    if (!s.valid) return false;
    const int k = std::clamp(static_cast<int>(s.shape) + dir, 0, static_cast<int>(kShapes) - 1);
    if (k == static_cast<int>(s.shape)) return true;
    doc::ops::SpreadChange change;
    change.shape = static_cast<doc::SpreadShape>(k);
    const doc::DeviceId group = b->device;
    (void)t.run([group, change](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setSpread(p, ids, group, change); });
    return true;
  }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::Pointer; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    const SpreadState& s = cache_.of(t, binding());
    title = s.valid ? "Shape: " + std::string(doc::spreadShapeName(s.shape)) : std::string("Shape");
    body = "How the lanes' values lie between Min and Max. Even: equal steps. Random: by the seed (click # for another). "
           "Scatter: for delay lengths, no two lanes in a simple ratio.";
  }
  std::optional<double> selection(const PanelTarget& t) const override {
    const SpreadState& s = cache_.of(t, binding());
    return s.valid ? std::optional<double>(static_cast<double>(s.shape)) : std::nullopt;
  }

private:
  // Three shape cells and the seed cell, four equal columns.
  Rect cell(size_t k) const noexcept {
    const float gap = 2.0f, w = (desc_.w - gap * 3.0f) / 4.0f;
    const float x = static_cast<float>(k) * (w + gap);
    return {x, 0.5f, x + w, desc_.h - 0.5f};
  }
  int32_t cellAt(Vec2 l) const noexcept {
    for (size_t k = 0; k <= kSeedCell; ++k) {
      const Rect c = cell(k);
      if (l.x >= c.x0 && l.x <= c.x1 && l.y >= c.y0 && l.y <= c.y1) return static_cast<int32_t>(k);
    }
    return -1;
  }
  // (The seed cell exists only for Random.)
  int32_t shownCell(const PanelTarget& t, Vec2 l) const {
    const int32_t k = cellAt(l);
    if (k != static_cast<int32_t>(kSeedCell)) return k;
    const SpreadState& s = cache_.of(t, binding());
    return s.valid && s.shape == doc::SpreadShape::Random ? k : -1;
  }
  SpreadCache cache_;
  int32_t hoverCell_ = -1;
};

std::unique_ptr<Element> makeSpreadShape(const doc::PanelElement& d) { return std::make_unique<SpreadShapeCells>(d); }

}  // namespace

void registerSpreadElements(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                        float, float, ElementFactory)) {
  reg("spread", "Spread Line", {}, kLineSlots, 152, 24, &makeSpreadLine);
  reg("spreadshape", "Spread Shape", {}, kShapeSlots, 152, 13, &makeSpreadShape);
}

}  // namespace pq::views::panel
