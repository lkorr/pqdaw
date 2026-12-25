#include "added_sign.h"

#include <algorithm>
#include <utility>

#include "../common/paint.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/theme.h"

namespace pq::views::visualizer {

using namespace pq::ui;

namespace {
constexpr float kPad = 8.0f, kCross = 7.0f, kGap = 7.0f;  // logical px
}

std::string addedSoloHelp(bool card, bool shows) {
  std::string s = "Plays only what the effects on the group or the master track put in: a reverb's tail, echoes, the harmonics of a drive. Of an EQ you hear what it "
                  "changed, a cut as well as a boost; a volume or a pan is silent, and so is most of what a compressor does. As loud as it is in the mix, so often quiet. ";
  s += card ? "Click it again to end it; it also ends with the highlight. " : "Click it again to end it. ";
  s += "Soloing a track ends it too; with a track soloed in the mixer before, it is what the effects add to that. ";
  s += shows ? "The pictures show only Added meanwhile. " : "";
  return s + "Meters, recordings and exports stay as they are.";
}

AddedSign::AddedSign() : Control("added-sign") {
  setFocusable(false);
  setKeepsFocus(true);
  setVisible(false);
}

void AddedSign::set(std::string text) {
  if (text == text_) return;
  text_ = std::move(text);
  setInfo("Only Added Is Heard", "You hear only what the effects add, not the mix. Click here to hear everything again.");
  if (visible() != !text_.empty()) setVisible(!text_.empty());
  markDirty();
}

int32_t AddedSign::width() const {
  const UiTree* const t = tree();
  if (t == nullptr) return 0;
  const PaintResources* const res = t->resources();
  const UiScale s = t->uiScale();
  const float w = res != nullptr && res->text != nullptr && res->uiFonts != nullptr ? res->text->measure(res->uiFonts->small, text_) : 6.0f * s.exact(static_cast<float>(text_.size()));
  return static_cast<int32_t>(w + 0.999f) + s.px(2.0f * kPad + kCross + kGap);
}

void AddedSign::paint(PaintContext& ctx) {
  const Theme* const th = ctx.res.theme;
  if (th == nullptr) return;
  const IRect r = rect();
  const VisualState v = visualState();
  const Rgba fill = th->mixer.soloOn, ink = th->mixer.activatorText;
  paint::box(ctx.dl, r, ctx.scale.exact(th->radius.control), v.hover ? paint::hoverOf(fill) : fill, fill);
  const int32_t pad = ctx.scale.px(kPad), cross = ctx.scale.px(kCross);
  if (ctx.res.uiFonts != nullptr) paint::text(ctx, ctx.res.uiFonts->small, r, text_, ink, TextAlign::Left, pad, pad + cross + ctx.scale.px(kGap));
  FacePainter p(ctx.dl, {{0.0f, 0.0f}, 1.0f});
  const float x = static_cast<float>(r.right() - pad - cross), y = static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h - cross), w = static_cast<float>(cross), thick = ctx.scale.exact(1.3f);
  p.line({x, y}, {x + w, y + w}, thick, ink);
  p.line({x, y + w}, {x + w, y}, thick, ink);
}

bool AddedSign::onPointer(const PointerEvent& e) {
  if (e.type != PointerType::Down) return false;
  if (e.button == PointerButton::Left && onEnd) onEnd();
  return true;  // (the window is not moved by it)
}

}  // namespace pq::views::visualizer
