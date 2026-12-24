#include "response_card.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>

#include "../meta/stereo_response.h"
#include "pq/ui/controls.h"

namespace pq::views::visualizer {

using namespace pq::ui;
using sheet::Opt;

namespace {

struct Row {
  const char* name;
  const Opt& opt;
  float VisualizerResponse::*value;
  const char* unit;
  const char* help;
};
constexpr std::array<Row, 6> kRows{{
    {"attack", stereo::kAttackOpt, &VisualizerResponse::attackMs, "ms", "How quickly a track lights up when it gets louder. Short: every hit shows at once."},
    {"release", stereo::kReleaseOpt, &VisualizerResponse::releaseMs, "ms", "How quickly a track fades when it gets quieter, and how quickly it moves to another place between left and right."},
    {"width", stereo::kWidthTimeOpt, &VisualizerResponse::widthMs, "ms", "How quickly a track gets wider or narrower. Long: a calm outline."},
    {"floor", stereo::kFloorOpt, &VisualizerResponse::floorDb, "dB", "The level at which a track is invisible in the stereo image. Lower: quieter sounds show too. The spectrogram keeps levels of its own."},
    {"ceiling", stereo::kCeilOpt, &VisualizerResponse::ceilDb, "dB", "The level at which a track is at its brightest in the stereo image. Higher: loud sounds differ more from each other. The spectrogram keeps levels of its own."},
    {"contrast", stereo::kContrastOpt, &VisualizerResponse::contrast, "%", "Makes the loud sounds brighter and the quiet ones fainter at once, between the two levels above. 0 %: brightness follows the level in a straight line."},
}};

}  // namespace

VisualizerResponse clamped(const VisualizerResponse& r) noexcept {
  VisualizerResponse out = r;
  for (const Row& row : kRows) out.*row.value = std::clamp(r.*row.value, static_cast<float>(row.opt.lo), static_cast<float>(row.opt.hi));
  return out;
}

ResponseCard::ResponseCard(const VisualizerResponse& r) : Popover("response-card"), now_(clamped(r)) {
  setSize(Length::fixed(kW), Length::fixed(kH));
  setGap(4);
  setInfo("Response", "How the stereo image follows the sound: how quickly tracks light up, fade and move, which levels show and with how much "
                       "contrast. It stays open while you work; drag it by its free ground.");
  auto row = [&](const char* name) -> Widget& {
    Widget& w = add<Widget>(name);
    w.setLayout(LayoutKind::Row);
    w.setHeight(Length::fixed(18));
    w.setAlign(Align::Start, Align::Center);
    w.setGap(3);
    return w;
  };
  Widget& title = row("title");
  title.add<Label>("name", "Response").setWidth(Length::flex(1));
  Button& close = title.add<Button>("close", "\xC3\x97");  // ×
  close.setSize(Length::fixed(18), Length::fixed(18));
  close.setFocusable(false);
  close.setTooltip("Close");
  close.onClick = [this] {
    if (OverlayLayer* layer = OverlayLayer::of(*this)) layer->close(*this);
  };
  Widget& presets = add<Choices>("presets");  // (none is on when a time was set by hand)
  presets.setLayout(LayoutKind::Row);
  presets.setHeight(Length::fixed(18));
  for (size_t i = 0; i < kPresets.size(); ++i) {
    const Preset& p = kPresets[i];
    Toggle& t = presets.add<Toggle>(p.name, p.name, ToggleStyle::Choice, false);
    t.setSize(Length::flex(1), Length::fixed(18));
    t.setFocusable(false);
    char help[160];
    std::snprintf(help, sizeof help, "Attack %.0f ms, release %.0f ms, width smoothing %.0f ms. The levels stay as they are.", static_cast<double>(p.attackMs),
                  static_cast<double>(p.releaseMs), static_cast<double>(p.widthMs));
    t.setInfo(p.name, help);
    t.onToggle = [this, &p](bool) {
      now_.attackMs = p.attackMs, now_.releaseMs = p.releaseMs, now_.widthMs = p.widthMs;
      tell(true);
    };
    preset_[i] = &t;
  }
  const VisualizerResponse first;
  for (size_t i = 0; i < kRows.size(); ++i) {
    const Row& k = kRows[i];
    Widget& w = row(k.name);
    w.add<Label>("label", k.opt.label).setWidth(Length::flex(1));
    // The box holds the option's travel (its times are logarithmic), 0 … 1, as a row of the module's sheet is dragged.
    ValueSpec spec;
    spec.def = sheet::toTravel(k.opt, static_cast<double>(first.*k.value));
    spec.keyStep = k.opt.step > 0.0 ? k.opt.step / (k.opt.hi - k.opt.lo) : 0.02;  // (a dB; an eighth of a time)
    DragBox& b = w.add<DragBox>("value", spec);
    b.setSize(Length::fixed(66), Length::fixed(18));
    b.setInfo(k.opt.label, std::string(k.help) + " Drag up or down (Shift: fine), or type a number; double-click for the usual value.");
    b.formatter = [&k](double t) {
      char buf[32];
      std::snprintf(buf, sizeof buf, k.opt.fmt, sheet::fromTravel(k.opt, t));
      return std::string(buf);
    };
    b.parser = [&k](std::string_view text) -> std::optional<double> {
      ValueSpec unit;
      unit.unit = k.unit;
      const std::optional<double> v = parseValue(text, unit);
      return v ? std::optional<double>(sheet::toTravel(k.opt, std::clamp(*v, k.opt.lo, k.opt.hi))) : std::nullopt;
    };
    b.setSpec(spec);  // (its text is the formatter's now)
    b.onChange = [this, &k](double t) {
      now_.*k.value = static_cast<float>(std::round(sheet::fromTravel(k.opt, t)));  // (what the box says)
      tell(false);
    };
    box_[i] = &b;
  }
  hold_ = &add<Toggle>("hold", stereo::kHoldOpt.label, ToggleStyle::Accent, now_.hold);
  hold_->setSize(Length::flex(1), Length::fixed(18));
  hold_->setFocusable(false);
  hold_->setInfo(stereo::kHoldOpt.label, "On: a track that falls silent fades where it was. Off: it returns to the middle as it fades.");
  hold_->onToggle = [this](bool on) {
    now_.hold = on;
    tell(false);
  };
  tell(true);
}

OverlayOptions ResponseCard::options(const IRect& at) {
  OverlayOptions o;
  o.anchor = at;
  o.placement = Placement::Free;
  o.dismissOnOutsideClick = o.takeFocus = false;
  return o;
}

bool ResponseCard::onPointer(const PointerEvent& e) {
  const IRect r = rect();
  if (e.type == PointerType::Down) {
    if (e.button == PointerButton::Left) grip_ = Vec2{e.pos.x - static_cast<float>(r.x), e.pos.y - static_cast<float>(r.y)};
    return true;
  }
  if (e.type == PointerType::Move && grip_ && captured()) {
    if (OverlayLayer* layer = OverlayLayer::of(*this)) {
      const IRect room = layer->rect();
      const int32_t x = static_cast<int32_t>(std::lround(e.pos.x - grip_->x)), y = static_cast<int32_t>(std::lround(e.pos.y - grip_->y));
      (void)layer->move(*this, {std::clamp(x, room.x, std::max(room.x, room.right() - r.w)), std::clamp(y, room.y, std::max(room.y, room.bottom() - r.h)), 0, 0}, Placement::Free);
    }
    return true;
  }
  if (e.type == PointerType::Up && e.button == PointerButton::Left) grip_.reset();
  return Popover::onPointer(e);
}

void ResponseCard::tell(bool boxes) {
  for (size_t i = 0; i < kPresets.size(); ++i)
    preset_[i]->setOn(now_.attackMs == kPresets[i].attackMs && now_.releaseMs == kPresets[i].releaseMs && now_.widthMs == kPresets[i].widthMs);
  if (boxes)
    for (size_t i = 0; i < kRows.size(); ++i) box_[i]->setValue(sheet::toTravel(kRows[i].opt, static_cast<double>(now_.*kRows[i].value)));
  if (onChange) onChange(now_);
}

}  // namespace pq::views::visualizer
