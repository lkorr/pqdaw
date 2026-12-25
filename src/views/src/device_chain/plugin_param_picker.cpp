// VP.7: a plugin device's "+" picker (pq/views/device_chain/plugin_param_picker.h).

#include "pq/views/device_chain/plugin_param_picker.h"

#include <algorithm>
#include <cmath>

#include "../common/paint.h"
#include "pq/document/edit_panels.h"
#include "pq/document/plugin_devices.h"
#include "pq/library/index.h"
#include "pq/library/search.h"
#include "pq/ui/theme.h"

namespace pq::views {

using namespace pq::ui;

namespace {

constexpr uint32_t kHiddenOrReadOnly = 2u | 4u;  // plugins::ParamInfo::Hidden | ReadOnly

const doc::Device* pluginDevice(const ViewContext& ctx, doc::DeviceId id) {
  const doc::Device* d = ctx.doc() != nullptr ? ctx.findDevice(id).device : nullptr;
  return d != nullptr && doc::isPluginDevice(*d) && d->plugin ? d : nullptr;
}

}  // namespace

// The rows: a check box and the param's name; a click toggles, the wheel scrolls.
class PickerList final : public Control {
public:
  explicit PickerList(PluginParamPicker& p) : Control("params"), p_(p) {
    setHeight(Length::fixed(PluginParamPicker::kRow * 13.0f));
    setInfo("Parameters", p.list() == PluginParamList::Strip
                              ? "Click a parameter to show it on the plugin's block (cables, automation and MIDI reach it there); "
                                "click again to remove it."
                              : "Click a parameter to expose it as a knob on the device (automatable, mappable); click again "
                                "to remove it.");
  }
  int32_t scroll = 0;  // first shown row
  int32_t rowsVisible() const noexcept {
    const float s = tree() ? tree()->scale() : 1.0f;
    return std::max(1, static_cast<int32_t>(static_cast<float>(rect().h) / (PluginParamPicker::kRow * s)));
  }
  IRect rowRect(size_t i) const noexcept {
    const int32_t k = static_cast<int32_t>(i) - scroll;
    if (k < 0 || k >= rowsVisible()) return {};
    const float s = tree() ? tree()->scale() : 1.0f;
    const auto h = static_cast<int32_t>(std::lround(PluginParamPicker::kRow * s));
    return {rect().x + 1, rect().y + 1 + k * h, rect().w - 2, h};
  }
  void paint(PaintContext& ctx) override {
    if (p_.seen_ != p_.ctx_.doc()) p_.refresh();
    const Theme* th = ctx.res.theme;
    const ThemeFonts* f = ctx.res.uiFonts;
    if (!th) return;
    paint::box(ctx.dl, rect(), 0.0f, th->surface.sunken, th->surface.divider);
    if (!f) return;
    const doc::Device* d = pluginDevice(p_.ctx_, p_.device_);
    const int32_t pad = ctx.scale.px(6.0f), box = ctx.scale.px(10.0f);
    if (p_.shown_.empty()) {
      paint::text(ctx, f->small, rowRect(static_cast<size_t>(scroll)), d == nullptr ? "The device is gone" : "No parameter matches",
                  th->text.disabled, TextAlign::Left, pad, pad);
      return;
    }
    for (size_t i = static_cast<size_t>(scroll); i < p_.shown_.size(); ++i) {
      const IRect r = rowRect(i);
      if (r.empty()) break;
      const uint32_t id = p_.shown_[i];
      const bool on = p_.exposed(id);
      const IRect cb{r.x + pad, r.y + (r.h - box) / 2, box, box};
      paint::box(ctx.dl, cb, ctx.scale.exact(2.0f), on ? th->accent.activator : th->field.fill, th->field.border);
      const doc::PluginParamRef* pr = d != nullptr ? d->plugin->param(id) : nullptr;
      const std::string name = pr != nullptr && !pr->name.empty() ? pr->name : doc::pluginParamName(id);
      paint::text(ctx, f->small, {cb.right() + pad, r.y, r.right() - cb.right() - pad, r.h}, name,
                  on ? th->text.primary : th->text.secondary, TextAlign::Left, 0, pad);
    }
  }
  bool onPointer(const PointerEvent& e) override {
    if (e.type == PointerType::Wheel) {
      const int32_t maxScroll = std::max(0, static_cast<int32_t>(p_.shown_.size()) - rowsVisible());
      scroll = std::clamp(scroll - static_cast<int32_t>(std::lround(e.wheel.y * 3.0f)), 0, maxScroll);
      markDirty();
      return true;
    }
    if (e.type != PointerType::Down || e.button != PointerButton::Left) return e.type == PointerType::Up;
    for (size_t i = static_cast<size_t>(scroll); i < p_.shown_.size(); ++i) {
      const IRect r = rowRect(i);
      if (r.empty()) break;
      if (r.contains(e.pos)) {
        (void)p_.toggle(p_.shown_[i]);
        markDirty();
        return true;
      }
    }
    return true;
  }

private:
  PluginParamPicker& p_;
};

PluginParamPicker::PluginParamPicker(ViewContext& ctx, doc::DeviceId device, PluginParamList list)
    : Popover("plugin-params"), ctx_(ctx), device_(device), of_(list) {
  setSize(Length::fixed(kWidth), Length::fixed(kHeight));
  const doc::Device* d = pluginDevice(ctx_, device_);
  add<Label>("title", std::string(of_ == PluginParamList::Strip ? "Parameters \xC2\xB7 " : "Expose Parameters \xC2\xB7 ") + (d != nullptr ? d->plugin->name : std::string("Plugin")),
             FontRoleId::BodyStrong, TextTone::Primary)
      .setHeight(Length::fixed(18));
  search_ = &add<TextEdit>("search", "");
  search_->setHeight(Length::fixed(22));
  search_->setPlaceholder("Search parameters");
  search_->revertOnEscape = false;
  search_->onChange = [this](const std::string& t) { setQuery(t); };
  search_->setInfo("Search", "Narrows the list to the parameters whose name contains these letters in order.");
  list_ = &add<PickerList>(*this);
  footer_ = &add<Label>("footer", "", FontRoleId::Small, TextTone::Secondary);
  footer_->setHeight(Length::fixed(16));
  refresh();
}

void PluginParamPicker::setQuery(std::string q) {
  if (q == query_) return;
  query_ = std::move(q);
  if (search_->text() != query_) search_->setText(query_);
  static_cast<PickerList*>(list_)->scroll = 0;
  refresh();
}

bool PluginParamPicker::exposed(uint32_t id) const noexcept { return std::binary_search(exposed_.begin(), exposed_.end(), id); }

void PluginParamPicker::refresh() {
  seen_ = ctx_.doc();
  shown_.clear();
  exposed_.clear();
  const doc::Device* d = pluginDevice(ctx_, device_);
  if (d != nullptr) {
    const doc::DeviceLoc loc = doc::findDevice(*seen_, device_);
    if (loc.track != nullptr)
      exposed_ = of_ == PluginParamList::Strip ? doc::pluginStripParams(*seen_, *loc.track, *d) : doc::exposedPluginParams(*seen_, *loc.track, *d);
    std::sort(exposed_.begin(), exposed_.end());  // (the strip's are in the order they were chosen)
    std::string term;
    for (char c : query_)
      if (c != ' ') term += library::foldChar(c);
    std::vector<int32_t> scratch;
    for (const doc::PluginParamRef& p : d->plugin->params) {
      if ((p.flags & kHiddenOrReadOnly) != 0 && !exposed(p.id)) continue;
      if (!term.empty() && library::fuzzyScore(term, p.name.empty() ? doc::pluginParamName(p.id) : p.name, scratch) == library::kNoMatch)
        continue;
      shown_.push_back(p.id);
    }
  }
  const size_t all = d != nullptr ? d->plugin->params.size() : 0;
  const std::string text = std::to_string(exposed_.size()) + " of " + std::to_string(all) +
                           (of_ == PluginParamList::Strip ? " shown" : " exposed") +
                           (exposed_.size() >= doc::kMaxExposedPluginParams ? " (the most a device shows)" : "");
  if (footer_->text() != text) footer_->setText(text);
  list_->markDirty();
}

bool PluginParamPicker::toggle(uint32_t id) {
  if (seen_ != ctx_.doc()) refresh();
  const doc::Device* d = pluginDevice(ctx_, device_);
  const doc::PluginParamRef* pr = d != nullptr ? d->plugin->param(id) : nullptr;
  if (pr == nullptr) return false;
  const bool on = exposed(id);
  if (!on && exposed_.size() >= doc::kMaxExposedPluginParams) {
    ctx_.setStatus("A plugin device exposes at most " + std::to_string(doc::kMaxExposedPluginParams) + " parameters");
    return false;
  }
  Status s = Ok{};
  if (of_ == PluginParamList::Strip) {
    s = ctx_.store().dispatch(doc::SetPluginParamConfigured{device_, id, !on});
  } else {
    const std::optional<double> value = on ? std::nullopt : std::optional<double>(std::clamp(pr->defaultValue, 0.0, 1.0));
    const doc::ops::EditResult e = doc::ops::setDeviceParam(*ctx_.doc(), device_, doc::pluginParamName(id), value);
    if (!e) s = e.error();
    else if (!e->empty()) s = ctx_.store().dispatch(e->command);
  }
  if (!s) {
    ctx_.setStatus("Parameters: " + s.error().message);
    return false;
  }
  refresh();
  if (on && exposed(id))
    ctx_.setStatus(pr->name + (of_ == PluginParamList::Strip ? " stays" : " stays exposed") + ": it is automated, wired or mapped");
  return true;
}

IRect PluginParamPicker::rowRect(size_t i) const noexcept { return static_cast<const PickerList*>(list_)->rowRect(i); }

const std::string& PluginParamPicker::footerText() const noexcept { return footer_->text(); }

PluginParamPicker* openPluginParamPicker(Widget& from, IRect anchor, ViewContext& ctx, doc::DeviceId device, PluginParamList list) {
  OverlayLayer* layer = OverlayLayer::of(from);
  if (layer == nullptr || pluginDevice(ctx, device) == nullptr) return nullptr;
  auto p = std::make_unique<PluginParamPicker>(ctx, device, list);
  PluginParamPicker* raw = p.get();
  OverlayOptions o;
  o.anchor = OverlayLayer::anchorRect(from, anchor);
  o.placement = Placement::Below;
  layer->open(std::move(p), std::move(o));
  if (UiTree* t = layer->tree()) {
    t->layoutNow();
    t->setFocus(&raw->search(), true);
  }
  return raw;
}

}  // namespace pq::views
