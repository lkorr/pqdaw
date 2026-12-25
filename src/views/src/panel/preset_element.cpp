// PS.1: a module's preset on its strip (doc::withStrip, kind "presetmenu", bound to the group): the name, a star once something was
// changed, a quiet "Presets" without one; a click opens the list (views::openPresetMenu). UI thread only.

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "elements_internal.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"module"};
constexpr float kTextPx = 7.0f;

class PresetSlot final : public Element {
public:
  explicit PresetSlot(const doc::PanelElement& d) : Element(d) {}

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    if (env.hovered) p.roundedRect({0.0f, 0.5f, desc_.w, desc_.h - 0.5f}, 3.0f, ui::lerp(th.face.track, th.face.hover, 0.35f));
    if (env.target == nullptr) return;
    const std::string& t = text(*env.target);
    const bool none = t == "Presets";
    const float cy = desc_.h * 0.5f, x = desc_.w >= 24.0f ? desc_.w - 5.0f : desc_.w * 0.5f;
    const ui::Rgba ink = none ? ui::mulAlpha(th.face.ink, 0.55f) : th.face.ink;
    p.triangle({x - 2.5f, cy - 1.5f}, {x + 2.5f, cy - 1.5f}, {x, cy + 1.5f}, ui::mulAlpha(ink, 0.8f));
    if (desc_.w >= 24.0f) p.textAligned({3.0f, cy}, fitted(p, t, desc_.w - 14.0f), kTextPx, ink, 0.0f);
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& t) const override {
    const uint64_t h = std::hash<std::string>{}(text(t));
    return h == kAnyChange ? h - 1 : h;
  }

  bool interactive() const noexcept override { return true; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    if (const doc::Binding* b = binding(); b != nullptr) (void)t.openPresets(b->device, e.device);
    return true;
  }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::Pointer; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    const std::string& s = text(t);
    title = s == "Presets" ? s : "Preset: " + s;
    body = "The preset this module has (* : changed since). Click for the built-in ones and yours: Up / Down puts one in place while it "
           "plays, Enter keeps it, Esc puts back what was there. Cables and automation stay. Save Preset\xE2\x80\xA6 is in the same list.";
  }

private:
  const std::string& text(const PanelTarget& t) const {
    const doc::Project* p = t.project();
    const uint64_t rev = t.revision();
    if (p == of_ && rev == rev_) return text_;
    of_ = p;
    rev_ = rev;
    const doc::Binding* b = binding();
    text_ = b != nullptr ? t.presetText(b->device) : std::string();
    return text_;
  }
  // The text cut to `w` with an ellipsis; the star of a changed preset stays.
  static std::string fitted(const ui::FacePainter& p, const std::string& s, float w) {
    if (p.textWidth(s, kTextPx) <= w) return s;
    const bool star = s.ends_with('*');
    const std::string tail = star ? "\xE2\x80\xA6*" : "\xE2\x80\xA6";
    std::string head = star ? s.substr(0, s.size() - 1) : s;
    while (!head.empty() && p.textWidth(head + tail, kTextPx) > w) {
      while (head.size() > 1 && (static_cast<unsigned char>(head.back()) & 0xC0) == 0x80) head.pop_back();  // (whole UTF-8 characters)
      head.pop_back();
    }
    return head + tail;
  }
  mutable const doc::Project* of_ = nullptr;
  mutable uint64_t rev_ = ~0ull;
  mutable std::string text_;
};

std::unique_ptr<Element> makePresetSlot(const doc::PanelElement& d) { return std::make_unique<PresetSlot>(d); }

}  // namespace

void registerPresetElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                       float, float, ElementFactory)) {
  reg("presetmenu", "Preset", {}, kSlots, 96, 18, &makePresetSlot);
}

}  // namespace pq::views::panel
