// MX.19 (docs/plans/MX.md "MX.19"; pq/views/transport_port.h resetDeviceState): the RESET button ("reset") of the Math
// module's face — a momentary button that puts the running state of the module (its delays, its y feedback, every
// module inside it, the cables between them) back to what a fresh compile starts with, at the next audio block. After a
// feedback loop blew up (inf / NaN latched in its y[-1]) it plays again from rest, without a recompile; nothing else on
// the track loses its state unless the module's NaN already reached it (pq/engine/project_program.h "State reset").
//
//   binding  slot 0: a Data binding on the block whose state it resets (the Math module's group).
//   click    PanelTarget::resetState(binding): no document change, no undo step. Lit while pressed.
//   style    "label": the caption above the button when the element is at least 26 tall ("" = none); "text": the
//            button's word ("Reset").
// UI thread only.

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>

#include "elements_internal.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;

namespace {

constexpr std::string_view kSlots[] = {"block"};
constexpr float kPx = 7.5f;

class ResetButton final : public Element {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {"label", StyleSpec::Type::Text, 0, ""},
      {"text", StyleSpec::Type::Text, 0, "Reset"},
  };
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return th.face.track; }
  void paintStatic(ui::FacePainter& p, uint32_t) const override { outlineRect(p, box(), 3.0f, 1.0f, ui::rgba(255, 255, 255)); }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const Rect r = box();
    if (pressed_ && !env.ghost) p.roundedRect(r, 3.0f, th.face.value);
    else if (env.hovered) outlineRect(p, r, 3.0f, 1.25f, th.face.hover);
    p.text({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}, std::string(txt("text", "Reset")), kPx, pressed_ ? th.face.body : th.face.ink);
    const std::string_view label = txt("label", "");
    if (!label.empty() && r.y0 > 6.0f) p.textAligned({r.x0, 4.5f}, std::string(label), kPx, th.face.ink, 0.0f);
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return pressed_ ? 2u : 1u; }
  bool interactive() const noexcept override { return true; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    if (e.kind == K::Down) {
      if (e.button != ui::PointerButton::Left) return false;
      const doc::Binding* b = binding();
      if (b == nullptr) return true;
      pressed_ = true;
      if (!t.resetState(*b)) t.notice("Reset: nothing plays this block now.");
      return true;
    }
    if (e.kind == K::Up && pressed_) {
      pressed_ = false;
      return true;
    }
    return false;
  }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::Pointer; }
  void describe(const PanelTarget& /*t*/, std::string& title, std::string& body) const override {
    title = "Reset";
    body = "Clears what the module remembers while it plays: its delays and y feedback, and every module inside it. After "
           "a feedback loop blew up (the output stuck at infinity or NaN) it plays again from rest. Nothing is recompiled "
           "and nothing is undone; what the blown-up signal reached further on the track is cleared too, the rest keeps "
           "playing.";
  }

private:
  Rect box() const noexcept {
    const float top = !txt("label", "").empty() && desc_.h >= 26.0f ? std::min(10.0f, desc_.h * 0.4f) : 0.0f;
    return {0.5f, top + 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
  }
  bool pressed_ = false;
};

std::unique_ptr<Element> makeReset(const doc::PanelElement& d) { return std::make_unique<ResetButton>(d); }

}  // namespace

void registerResetElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                      float, float, ElementFactory)) {
  reg(doc::kResetKind, "Reset", ResetButton::kStyle, kSlots, 56, 20, &makeReset);
}

}  // namespace pq::views::panel
