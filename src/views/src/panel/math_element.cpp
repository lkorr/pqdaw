// MX.6 (docs/plans/MX.md "MX.6 / MX.7"; pq/document/modules.h "the Math module"; pq/document/math_expr.h): the EQUATION
// element ("equation") of the Math module's face — the module's equation as text in a box, typed in place.
//
//   binding  slot 0: a Data binding naming the Math group. The text shown is the element's own `text` style field (the
//            module's stored equation: doc::mathPanel writes it; the panel is rebuilt with every equation).
//   click    left: type a new equation in the box (the stored text to start from). Enter commits — doc::ops::
//            setMathEquation through PanelTarget::run, one undo step (the sides, the atoms and this panel rebuilt) —;
//            Esc cancels; losing the focus commits a text that parses and drops one that does not. A text that does not
//            parse changes nothing: the box stays open, the parser's message and position under the text.
//            right: the radial menu (pq/ui/radial_menu.h) of doc::mathTemplates by category; a pick WRITES that
//            equation (`fold(A, B)`), the same edit.
//            The commit and the pick touch only the target and the group id after the edit (the scene rebuilds inside
//            it: this element is gone by then).
// UI thread only.

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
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

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"group"};
constexpr StyleSpec kStyle[] = {{"text", StyleSpec::Type::Text, 0, ""}};

size_t glyphCount(std::string_view s) noexcept {
  size_t n = 0;
  for (const char c : s) n += (static_cast<unsigned char>(c) & 0xC0u) != 0x80u ? 1 : 0;
  return n;
}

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
    if (env.hovered || typing_ || *open_) outlineRect(p, r, kRadius, 1.4f, typing_ || *open_ ? th.circuit.selected : th.face.hover);
    const std::string shown = typing_ ? text_.shown() : std::string(stored());
    // The text as large as the box's width allows (a long equation shrinks).
    const float room = r.x1 - r.x0 - 12.0f;
    const float px = std::clamp(room / (0.56f * static_cast<float>(std::max<size_t>(glyphCount(shown), 1))), 5.5f, 12.0f);
    const bool failed = typing_ && !error_.empty();
    const Vec2 c{(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f - (failed ? 3.5f : 0.0f)};
    p.text(c, shown.empty() ? std::string_view("?") : std::string_view(shown), px, typing_ ? th.face.ink : th.face.value);
    if (failed) p.text({c.x, r.y1 - 5.0f}, error_, 6.0f, th.code.errorText);
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return kAnyChange; }

  // ---- interaction ----
  bool interactive() const noexcept override { return true; }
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
    for (const doc::MathTemplate& m : doc::mathTemplates()) {
      if (cats.empty() || cats.back().label != m.category) cats.push_back(ui::RadialItem::category(std::string(m.category), {}));
      cats.back().children.push_back(ui::RadialItem::leaf(std::string(m.equation), std::string(m.equation), std::string(m.label), std::string(m.words)));
      if (m.equation == stored()) current = std::string(m.equation);
    }
    // The press in the host's device px: the menu's rings centre on it.
    const float rd = 12.0f * e.pxPerUnit;
    const ui::IRect anchor{static_cast<int32_t>(std::lround(e.device.x - rd)), static_cast<int32_t>(std::lround(e.device.y - rd)),
                           static_cast<int32_t>(std::lround(2.0f * rd)), static_cast<int32_t>(std::lround(2.0f * rd))};
    ui::RadialMenuOptions o;
    o.current = std::move(current);
    PanelTarget* target = &t;
    const doc::DeviceId group = b->device;
    o.onPick = [target, group](std::string_view equation) { (void)write(*target, group, std::string(equation)); };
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
    body = "Click to type an equation: every letter A-Z is an input (A*(1-B), fold(A, B), if(A > B, C, 0)). Enter sets it, Esc "
           "cancels. Right-click: ready-made equations.";
  }
  bool typing() const noexcept { return typing_; }

private:
  static constexpr float kRadius = 5.0f;
  Rect box() const noexcept { return {0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f}; }
  std::string_view stored() const noexcept { return desc_.text(doc::kMathEquationField, ""); }
  void startTyping(std::string text) {
    typing_ = true;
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
  std::shared_ptr<bool> open_ = std::make_shared<bool>(false);
};

std::unique_ptr<Element> makeEquation(const doc::PanelElement& d) { return std::make_unique<Equation>(d); }

}  // namespace

void registerMathElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                     float, float, ElementFactory)) {
  reg(doc::kMathEquationKind, "Equation", kStyle, kSlots, 284, 26, &makeEquation);
}

}  // namespace pq::views::panel
