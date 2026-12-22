// BR17.F (user 2026-12-18; modules.h "the Math module", "ORDER"; panel.h kMathLetterKind): a variable's NAME on the Math
// module's face — the letter of its row, and the handle that reorders the rows. Dragged up or down it moves its letter to
// the row the pointer is over (released: doc::ops::setMathOrder through PanelTarget::run, one undo step — the ports and
// rows follow, the first row is the module's first port). While dragged the letter follows the pointer and a line marks
// where it lands.
//
//   binding  slot 0: a Data binding on the Math module's group.
//   style    "text": the letter; "row": its row (0 = first); "rows": how many; "pitch": the rows' pitch (world units).
// UI thread only.

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "elements_internal.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_math.h"

namespace pq::views::panel {

using ui::Rgba;

namespace {

constexpr std::string_view kSlots[] = {"module"};

class MathLetter final : public Element {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {"text", StyleSpec::Type::Text, 0, "X"},
      {"row", StyleSpec::Type::Number, 0.0, {}, {}, 0.0, 25.0},
      {"rows", StyleSpec::Type::Number, 1.0, {}, {}, 1.0, 26.0},
      {"pitch", StyleSpec::Type::Number, 26.0, {}, {}, 1.0, 256.0},
  };
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const std::string s(txt("text", "X"));
    if (!dragging_ || env.ghost) {
      p.textAligned({0.0f, desc_.h * 0.5f}, s, 9.0f, env.hovered && !env.ghost ? th.face.hover : th.face.ink, 0.0f);
      return;
    }
    // Where it lands: a line across the rows' left (above the row it goes before, below the last).
    const float pitch = static_cast<float>(num("pitch", 26.0));
    const int row = static_cast<int>(num("row", 0.0)), to = target();
    const float lineY = desc_.h * 0.5f + static_cast<float>(to - row) * pitch + (to > row ? 0.5f : -0.5f) * pitch;
    p.line({-14.0f, lineY}, {desc_.w + 64.0f, lineY}, 1.5f, th.face.value);
    p.textAligned({0.0f, desc_.h * 0.5f + dy_}, s, 9.0f, th.face.value, 0.0f);
  }
  uint64_t liveKey(const PanelTarget& /*t*/) const override {
    return dragging_ ? 3u + static_cast<uint64_t>(std::lround(dy_ * 8.0f) + (1 << 20)) : 1u;
  }
  bool interactive() const noexcept override { return num("rows", 1.0) > 1.0; }
  ui::Cursor cursor() const noexcept override { return interactive() ? ui::Cursor::ResizeNS : ui::Cursor::Inherit; }
  bool dragging() const noexcept override { return dragging_; }
  void cancelDrag(PanelTarget& /*t*/) override { dragging_ = false; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    if (e.kind == K::Down) {
      if (e.button != ui::PointerButton::Left || !interactive()) return false;
      dragging_ = true;
      startY_ = e.local.y;
      dy_ = 0.0f;
      return true;
    }
    if (!dragging_) return false;
    if (e.kind == K::Move) {
      dy_ = e.local.y - startY_;
      return true;
    }
    if (e.kind == K::Up || e.kind == K::Leave) {
      dragging_ = false;
      const int row = static_cast<int>(num("row", 0.0)), to = target();
      const doc::Binding* b = binding();
      if (e.kind != K::Up || to == row || b == nullptr) return true;
      const doc::DeviceId group = b->device;
      const char letter = txt("text", "X").empty() ? 'X' : txt("text", "X")[0];
      (void)t.run([group, letter, to](const doc::Project& p, doc::IdSource& ids) -> doc::ops::EditResult {
        const std::optional<doc::MathInfo> m = doc::mathInfo(p, group);
        if (!m) return Error{ErrorCode::InvalidArgument, "not a Math module", {}};
        std::vector<uint32_t> order = doc::mathLetterOrder(m->roles);
        const auto at = std::find(order.begin(), order.end(), static_cast<uint32_t>(letter - 'A'));
        if (at == order.end()) return Error{ErrorCode::InvalidArgument, "the letter is gone", {}};
        const uint32_t l = *at;
        order.erase(at);
        order.insert(order.begin() + std::clamp<std::ptrdiff_t>(to, 0, static_cast<std::ptrdiff_t>(order.size())), l);
        return doc::ops::setMathOrder(p, ids, group, order);
      });
      return true;
    }
    return false;
  }
  void describe(const PanelTarget& /*t*/, std::string& title, std::string& body) const override {
    title = std::string(txt("text", "X"));
    body = "A variable of the equation. Drag it up or down to reorder the variables: the ports follow, and the first one "
           "is the module's first port (where a cable dropped on the module goes).";
  }

private:
  int target() const noexcept {
    const float pitch = static_cast<float>(num("pitch", 26.0));
    const int row = static_cast<int>(num("row", 0.0)), rows = static_cast<int>(num("rows", 1.0));
    return std::clamp(row + static_cast<int>(std::lround(dy_ / pitch)), 0, rows - 1);
  }
  bool dragging_ = false;
  float startY_ = 0.0f, dy_ = 0.0f;
};

std::unique_ptr<Element> makeMathLetter(const doc::PanelElement& d) { return std::make_unique<MathLetter>(d); }

}  // namespace

void registerMathLetterElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                           float, float, ElementFactory)) {
  reg(doc::kMathLetterKind, "Math variable", MathLetter::kStyle, kSlots, 12, 12, &makeMathLetter);
}

}  // namespace pq::views::panel
