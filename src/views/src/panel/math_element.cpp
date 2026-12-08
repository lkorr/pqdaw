// MX.6 / MX.7 (docs/plans/MX.md "MX.6 / MX.7", "MX.7 Face"; pq/document/modules.h "the Math module";
// pq/document/math_expr.h): the EQUATION element ("equation") of the Math module's face — the module's equation as text
// in a box across the top of the face, typed in place.
//
//   binding  slot 0: a Data binding naming the Math group. The text shown is the element's own `text` style field (the
//            module's stored equation: doc::mathPanel writes it; the panel is rebuilt with every equation).
//   layout   the box is the top kBoxH units of the element; the line under it is where a refused equation's message
//            shows (only the box takes the pointer).
//   shown    not typing: the stored (canonical) text centred, as large as fits (kMaxPx down to kMinPx), then cut with
//            an ellipsis (the hover info then gives all of it) — fitted once per scale (the element lives as long as
//            its text), so a paint allocates nothing.
//            typing: the whole text at one size with the caret; a text wider than the box scrolls to keep the caret in
//            view.
//   click    left: type a new equation in the box (the stored text to start from). Enter commits — doc::ops::
//            setMathEquation through PanelTarget::run, one undo step (the sides, the atoms and this panel rebuilt) —;
//            Esc cancels; losing the focus commits a text that parses and drops one that does not. A text that does not
//            parse changes nothing: the box stays open, the parser's message under it and the offending position
//            underlined in the text (a stub past the end when that is where something is missing).
//            right: the radial menu (pq/ui/radial_menu.h) of doc::mathTemplates by category; a pick WRITES that
//            equation (`fold(A, B)`), the same edit.
//            The commit and the pick touch only the target and the group id after the edit (the scene rebuilds inside
//            it: this element is gone by then).
// UI thread only.

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "elements_internal.h"
#include "pq/document/edit_ops.h"
#include "pq/document/math_expr.h"
#include "pq/document/model.h"
#include "pq/document/modules.h"
#include "pq/ui/radial_menu.h"
#include "pq/views/face_type_in.h"
#include "pq/views/panel/math_equation.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"group"};
constexpr StyleSpec kStyle[] = {{"text", StyleSpec::Type::Text, 0, ""}};

class Equation final : public Element {
public:
  using Element::Element;

  // ---- static layers: the box, its rim ----
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? ui::lerp(th.face.body, th.face.track, 0.5f) : th.face.frame;
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rgba white = ui::rgba(255, 255, 255);
    if (layer == 0) p.roundedRect(box(), kRadius, white);
    else outlineRect(p, box(), kRadius, 1.0f, white);
  }

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const Rect r = box();
    const bool open = typing_ || *open_;
    if (env.hovered || open) outlineRect(p, r, kRadius, 1.4f, open ? th.circuit.selected : th.face.hover);
    const float room = r.x1 - r.x0 - 2.0f * kPad, cy = (r.y0 + r.y1) * 0.5f;
    if (!typing_) {
      fit(p, room);
      p.text({(r.x0 + r.x1) * 0.5f, cy}, fitted_, fittedPx_, th.face.value);
      return;
    }
    // Typing: the whole text and the caret's bar at one size, scrolled so the caret stays in the box.
    const std::string shown = text_.shown();
    const size_t caret = std::min<size_t>(text_.caret(), text_.text().size());
    const float total = p.textWidth(shown, kTypePx);
    float left = (r.x0 + r.x1) * 0.5f - total * 0.5f;
    if (total > room) {
      const float caretX = p.textWidth(std::string_view(shown).substr(0, caret + 1), kTypePx);
      scroll_ = std::clamp(scroll_, std::max(0.0f, caretX - room), std::max(0.0f, caretX - 6.0f));
      scroll_ = std::clamp(scroll_, 0.0f, total - room);
      left = r.x0 + kPad - scroll_;
    } else {
      scroll_ = 0.0f;
    }
    const ui::FaceTransform& ft = p.transform();
    ui::DrawList& dl = p.drawList();
    dl.pushClip({ft.origin.x + (r.x0 + 3.0f) * ft.scale, ft.origin.y + r.y0 * ft.scale, ft.origin.x + (r.x1 - 3.0f) * ft.scale,
                 ft.origin.y + r.y1 * ft.scale});
    p.textAligned({left, cy}, shown, kTypePx, th.face.ink, 0.0f);
    if (!error_.empty()) {
      // The offending position underlined: the glyph at the error's offset (the bar of the caret counted in), or a stub
      // past the end when the text stops short.
      const std::string_view sv(shown);
      const size_t at = std::min(sv.size(), errorAt_ + (caret <= errorAt_ ? 1u : 0u));
      size_t end = at;
      if (end < sv.size()) {
        ++end;
        while (end < sv.size() && (static_cast<unsigned char>(sv[end]) & 0xC0u) == 0x80u) ++end;
      }
      const float x0 = left + p.textWidth(sv.substr(0, at), kTypePx);
      const float x1 = end > at ? left + p.textWidth(sv.substr(0, end), kTypePx) : x0 + 5.0f;
      const float y = cy + 0.62f * kTypePx;
      p.line({x0 - 0.5f, y}, {std::max(x1, x0 + 3.0f) + 0.5f, y}, 1.3f, th.code.errorText);
    }
    dl.popClip();
    if (!error_.empty()) {
      const float w = p.textWidth(error_, kErrorPx);
      const float px = w > room ? std::max(5.0f, kErrorPx * room / w) : kErrorPx;
      p.textAligned({r.x0 + kPad, (kBoxH + desc_.h) * 0.5f}, error_, px, th.code.errorText, 0.0f);
    }
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return kAnyChange; }

  // ---- interaction ----
  bool interactive() const noexcept override { return true; }
  bool hit(Vec2 l) const noexcept override { return l.x >= 0.0f && l.y >= 0.0f && l.x <= desc_.w && l.y <= kBoxH; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind != FacePointer::Kind::Down) return false;
    if (e.button == ui::PointerButton::Left) {
      if (!typing_) startTyping(std::string(stored()));
      return true;
    }
    if (e.button != ui::PointerButton::Right) return false;
    const doc::Binding* b = binding();
    ui::Widget* host = t.menuHost();
    if (b == nullptr || host == nullptr) return true;
    typing_ = false;
    std::vector<ui::RadialItem> cats;
    std::string current;
    const std::span<const doc::MathTemplate> all = doc::mathTemplates();
    for (size_t i = 0; i < all.size(); ++i) {
      const doc::MathTemplate& m = all[i];
      if (cats.empty() || cats.back().label != m.category) cats.push_back(ui::RadialItem::category(std::string(m.category), {}));
      cats.back().children.push_back(ui::RadialItem::leaf(leafKey(all, i), std::string(m.equation), std::string(m.label), std::string(m.words)));
      if (current.empty() && m.equation == stored()) current = std::string(m.equation);
    }
    // The press in the host's device px: the menu's rings centre on it.
    const float rd = 12.0f * e.pxPerUnit;
    const ui::IRect anchor{static_cast<int32_t>(std::lround(e.device.x - rd)), static_cast<int32_t>(std::lround(e.device.y - rd)),
                           static_cast<int32_t>(std::lround(2.0f * rd)), static_cast<int32_t>(std::lround(2.0f * rd))};
    ui::RadialMenuOptions o;
    o.current = std::move(current);
    PanelTarget* target = &t;
    const doc::DeviceId group = b->device;
    o.onPick = [target, group](std::string_view key) {
      const std::span<const doc::MathTemplate> ts = doc::mathTemplates();
      for (size_t i = 0; i < ts.size(); ++i)
        if (leafKey(ts, i) == key) {
          (void)write(*target, group, std::string(ts[i].equation));
          return;
        }
    };
    // (The menu can outlive the element — a pick rebuilds the panel: its onClosed holds the flag, not the element.)
    o.onClosed = [open = open_] { *open = false; };
    *open_ = ui::openRadialMenu(*host, anchor, std::move(cats), std::move(o)) != nullptr;
    return true;
  }
  bool wantsText() const noexcept override { return typing_; }
  bool onText(const ui::TextEvent& e, PanelTarget&) override {
    if (!typing_) return false;
    text_.insert(e.text());
    error_.clear();
    return true;
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (!typing_) {
      if (e.down && !e.repeat && (e.mods & ui::mod::kChordMask) == 0 && e.key == ui::key::kReturn) {
        startTyping(std::string(stored()));
        return true;
      }
      return false;
    }
    if (!e.down) return false;
    if (e.key == ui::key::kEscape) {
      typing_ = false;
      return true;
    }
    if (e.key == ui::key::kReturn) {
      commit(t, true);
      return true;
    }
    if (text_.key(e, FaceTypeIn::clipboardOf(t.menuHost()))) error_.clear();
    return true;  // the box holds the keys while typing
  }
  void focusLost(PanelTarget& t) override {
    if (typing_) commit(t, false);
  }
  ui::Cursor cursor() const noexcept override { return typing_ ? ui::Cursor::Text : ui::Cursor::Pointer; }
  void describe(const PanelTarget& /*t*/, std::string& title, std::string& body) const override {
    title = "Equation";
    body = "Click to type an equation: every letter is an input (A*(1-B), fold(A, B), if(A > B, C, 0)); pi, tau, e and phi are constants. Enter sets it, Esc "
           "cancels. Right-click: ready-made equations.";
    if (!typing_ && cut_) body = std::string(stored()) + "\n" + body;  // (the text does not fit the box: all of it here)
  }
  test::EquationState state() const {
    return {typing_, typing_ ? text_.text() : std::string(), typing_ ? error_ : std::string(), errorAt_, fitted_, fittedPx_};
  }

private:
  static constexpr float kRadius = 5.0f, kBoxH = 26.0f, kPad = 6.0f;
  static constexpr float kMaxPx = 12.0f, kMinPx = 8.0f, kTypePx = 11.0f, kErrorPx = 7.0f;
  Rect box() const noexcept { return {0.5f, 0.5f, desc_.w - 0.5f, std::min(desc_.h, kBoxH) - 0.5f}; }
  // A leaf's key in the radial menu: its equation; a later template with the same equation (ring mod is A * B, as × is)
  // gets its label in front, so keys stay unique.
  static std::string leafKey(std::span<const doc::MathTemplate> all, size_t i) {
    for (size_t k = 0; k < i; ++k)
      if (all[k].equation == all[i].equation) return std::string(all[i].label) + ": " + std::string(all[i].equation);
    return std::string(all[i].equation);
  }
  // The stored text as it is drawn while not typing: the largest size from kMaxPx down to kMinPx at which it fits `room`,
  // and at kMinPx cut at a glyph with an ellipsis. Once per scale (text widths follow the device px size).
  void fit(const ui::FacePainter& p, float room) {
    const float scale = p.transform().scale;
    if (fittedAt_ == scale && fittedRoom_ == room) return;
    fittedAt_ = scale, fittedRoom_ = room;
    const std::string_view text = stored();
    cut_ = false;
    fitted_.assign(text.empty() ? std::string_view("?") : text);
    fittedPx_ = kMaxPx;
    while (fittedPx_ > kMinPx && p.textWidth(fitted_, fittedPx_) > room) fittedPx_ = std::max(kMinPx, fittedPx_ - 0.5f);
    if (p.textWidth(fitted_, fittedPx_) <= room) return;
    cut_ = true;
    size_t n = text.size();
    while (n > 0) {
      --n;
      while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0u) == 0x80u) --n;
      size_t keep = n;
      while (keep > 0 && text[keep - 1] == ' ') --keep;
      fitted_.assign(text.substr(0, keep));
      fitted_ += "\xE2\x80\xA6";  // …
      if (p.textWidth(fitted_, fittedPx_) <= room) return;
    }
  }
  std::string_view stored() const noexcept { return desc_.text(doc::kMathEquationField, ""); }
  void startTyping(std::string text) {
    typing_ = true;
    scroll_ = 0.0f;
    error_.clear();
    text_.start(std::move(text));
  }
  // The edit (one undo step). The element is gone when it returns true (the panel was rebuilt).
  static bool write(PanelTarget& t, doc::DeviceId group, std::string text) {
    return t.run([group, text = std::move(text)](const doc::Project& p, doc::IdSource& ids) {
      return doc::ops::setMathEquation(p, ids, group, text);
    });
  }
  // Enter (`keepOpen`: a text that does not parse leaves the box open with the message) or focus loss.
  void commit(PanelTarget& t, bool keepOpen) {
    const doc::Binding* b = binding();
    doc::MathExprError err;
    const std::optional<doc::MathExpr> e = doc::parseMathExpr(text_.text(), &err);
    if (!e) {
      error_ = err.message + " (at " + std::to_string(err.offset + 1) + ")";
      errorAt_ = err.offset;
      t.notice("Equation: " + error_);
      if (!keepOpen) typing_ = false;
      return;
    }
    typing_ = false;
    if (b == nullptr || doc::mathExprText(*e) == stored()) return;  // nothing to change
    (void)write(t, b->device, text_.text());  // (`this` may be gone now)
  }

  bool typing_ = false;
  FaceTypeIn text_;
  std::string error_;
  size_t errorAt_ = 0;       // the error's byte offset in the typed text
  float scroll_ = 0.0f;      // typing: how far a text wider than the box is scrolled (units)
  std::string fitted_;       // not typing: the text drawn (fit)
  float fittedPx_ = kMaxPx, fittedAt_ = 0.0f, fittedRoom_ = 0.0f;
  bool cut_ = false;         // fitted_ is cut short
  std::shared_ptr<bool> open_ = std::make_shared<bool>(false);
};

std::unique_ptr<Element> makeEquation(const doc::PanelElement& d) { return std::make_unique<Equation>(d); }

}  // namespace

void registerMathElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                     float, float, ElementFactory)) {
  reg(doc::kMathEquationKind, "Equation", kStyle, kSlots, 284, 35, &makeEquation);
}

namespace test {
std::optional<EquationState> equationState(const Element& e) {
  const auto* q = dynamic_cast<const Equation*>(&e);
  if (q == nullptr) return std::nullopt;
  return q->state();
}
}  // namespace test

}  // namespace pq::views::panel
