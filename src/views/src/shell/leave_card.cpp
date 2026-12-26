// SS.4: leave_card.h.

#include "pq/views/leave_card.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "../common/paint.h"
#include "pq/ui/theme.h"
#include "pq/views/view_context.h"

namespace pq::views {

using namespace pq::ui;

namespace {
constexpr int16_t kPad = 20;
constexpr float kButton = 28.0f;
constexpr std::array<LeaveChoice, 3> kChoices{LeaveChoice::Save, LeaveChoice::KeepOpen, LeaveChoice::Discard};
constexpr std::array<const char*, 3> kFoot{"Enter saves.  Esc stays here.", "Enter keeps it open.  Esc stays here.", "Enter goes without saving.  Esc stays here."};
}  // namespace

class LeaveCard::Choice final : public Button {
public:
  using Button::Button;
  void setLit(bool on) {
    if (std::exchange(lit_, on) != on) markDirty();
  }
  void paint(PaintContext& ctx) override {
    if (!lit_ || pressedNow() || ctx.res.theme == nullptr) return Button::paint(ctx);
    const Theme& th = *ctx.res.theme;
    ctx.dl.addRoundedRectFilled(rect().toRect(), ctx.scale.exact(th.radius.control), th.accent.primary);
    if (const ThemeFonts* f = ctx.res.uiFonts) paint::text(ctx, f->small, rect(), text(), th.text.onAccent, TextAlign::Center);
  }
  bool onPointer(const PointerEvent& e) override {
    if (e.type == PointerType::Down) second_ = e.clickCount > 1;  // (of a double click begun on the song)
    return second_ || Button::onPointer(e);
  }

private:
  bool lit_ = false, second_ = false;
};

LeaveCard::LeaveCard(const LeaveQuestion& q, std::function<void(LeaveChoice)> fn) : Popover("leave-card"), fn_(std::move(fn)) {
  setPadding(Insets::all(kPad));
  setGap(0);
  height_ = 2.0f * kPad;
  const auto line = [this](const char* name, std::string text, FontRoleId font, TextTone tone, float h) {
    Label& l = add<Label>(name, std::move(text), font, tone);
    l.setHeight(Length::fixed(h));
    height_ += h;
    return &l;
  };
  const auto space = [this](const char* name, float h) {
    add<Widget>(name).setHeight(Length::fixed(h));
    height_ += h;
  };
  line("title", q.song + " is not saved", FontRoleId::Title, TextTone::Primary, 24.0f);
  line("to", "You are going to " + q.to + ".", FontRoleId::Body, TextTone::Secondary, 22.0f);
  if (q.recordings > 0) {
    const std::string takes = untitledTakesText(q.recordings);
    const size_t second = std::min(takes.find("Don't Save"), takes.size());
    space("gap-takes", 6.0f);
    line("takes", takes.substr(0, second), FontRoleId::Small, TextTone::Secondary, 16.0f);
    line("bin", takes.substr(second), FontRoleId::Small, TextTone::Secondary, 16.0f);
  }
  space("gap-buttons", 14.0f);
  auto& row = add<Widget>("buttons");
  row.setLayout(LayoutKind::Row);
  row.setGap(8);
  row.setHeight(Length::fixed(kButton));
  height_ += kButton;
  const auto button = [&](size_t i, const char* name, const char* text, float w, std::string info) {
    Choice& b = row.add<Choice>(name, text);
    b.setSize(Length::fixed(w), Length::fixed(kButton));
    b.setFocusable(false);
    b.setInfo(text, std::move(info));
    b.onClick = [this, i] { answer(kChoices[i]); };
    choices_[i] = &b;
  };
  button(0, "save", "Save and Go", 112.0f, "Saves it (one that has no place yet asks for it), then goes. It stays in its tab until you go on to a third song.");
  button(1, "keep", "Keep It Open", 112.0f, "Goes, and leaves it in its tab as it is: not saved, with its undo steps.");
  button(2, "discard", "Don't Save", 100.0f, "Goes, and closes it as soon as " + q.to + " is open. What was changed since it was saved is lost then; if " + q.to + " does not open, nothing is.");
  space("gap-foot", 12.0f);
  foot_ = line("foot", "", FontRoleId::Small, TextTone::Secondary, 16.0f);
  setSize(Length::fixed(kWidth), Length::fixed(height_));
  light(0);
}

void LeaveCard::light(size_t i) {
  lit_ = i;
  for (size_t k = 0; k < choices_.size(); ++k) choices_[k]->setLit(k == i);
  foot_->setText(kFoot[i]);
}

void LeaveCard::answer(LeaveChoice c) {
  const std::function<void(LeaveChoice)> fn = std::exchange(fn_, nullptr);
  if (!fn) return;
  if (OverlayLayer* layer = OverlayLayer::of(*this)) layer->close(*this);  // (it goes at the next frame; the focus is back where it was)
  fn(c);
}

bool LeaveCard::onKey(const KeyEvent& e) {
  if (e.key == key::kSpace && (e.mods & mod::kChordMask) == 0) return false;
  if (!e.down) return true;
  const size_t n = choices_.size();
  switch (e.key) {
    case key::kEscape: answer(LeaveChoice::Stay); break;
    case key::kReturn:
      if (!e.repeat) answer(kChoices[lit_]);
      break;
    case key::kLeft: light(lit_ > 0 ? lit_ - 1 : 0); break;
    case key::kRight: light(std::min(lit_ + 1, n - 1)); break;
    case key::kTab: light((lit_ + ((e.mods & mod::kShift) != 0 ? n - 1 : 1)) % n); break;
    default: break;
  }
  return true;
}

InfoText LeaveCard::info() const {
  return {"Not Saved", "The song you are leaving has changes that are not saved. Nothing has happened yet: Esc stays with it."};
}

LeaveCard& askLeave(OverlayLayer& over, const Widget& on, const LeaveQuestion& q, std::function<void(LeaveChoice)> fn) {
  auto made = std::make_unique<LeaveCard>(q, std::move(fn));
  LeaveCard& card = *made;
  const UiScale s(on.tree()->scale());
  const IRect r = on.rect();
  OverlayOptions o;
  o.anchor = {r.x + (r.w - s.px(LeaveCard::kWidth)) / 2, r.y + (r.h - s.px(card.height())) / 2, 0, 0};
  o.placement = Placement::AtPoint;
  o.onOutsidePointer = [](const PointerEvent&) { return true; };  // (nothing under it takes a press, and none dismisses it)
  o.onClosed = [&card] {
    if (const auto left = std::exchange(card.fn_, nullptr)) left(LeaveChoice::Stay);
  };
  over.open(std::move(made), std::move(o));
  return card;
}

}  // namespace pq::views
