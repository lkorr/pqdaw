// VP.9: MIDI Map mode over the Device view (ViewContext::midiMapMode; pq/document/model.h "Control mappings").
// Every control of the shown panels that a controller can move (a block's params: Control bindings, not settings) is
// tinted; a mapped one stronger, with its source ("CC 21") on it; the picked one outlined. A click picks a control (the
// next controller message maps it: ViewContext::midiLearned); a right-click on a mapped one: its takeover, range and
// removal. Wheel events pass through (the chain still scrolls).
#include <algorithm>
#include <cstdio>
#include <optional>
#include <string>

#include "../common/paint.h"
#include "internal.h"
#include "pq/document/commands.h"
#include "pq/ui/overlay.h"
#include "pq/ui/theme.h"
#include "pq/views/panel/group_panel_face.h"

namespace pq::views {
using namespace device_chain;

namespace {

class MidiMapOverlay final : public ui::Widget {
public:
  explicit MidiMapOverlay(DeviceChainView::Impl& impl) : Widget("midi-map-overlay"), impl_(impl) { setHittable(true); }

  struct Target {  // (copies: a visit's bindings may be temporaries)
    doc::DeviceId device;
    std::string param;
    ui::IRect rect;
    doc::Binding binding;
    panel::PanelHost* host = nullptr;
  };
  // Visits the mappable controls of every frame shown; `f` returns true to stop.
  template <class F>
  void forEachTarget(F&& f) const {
    for (const auto& [id, fr] : impl_.all) {
      bool stop = false;
      forEachPanelControl(*fr, [&](const PanelControl& c) {
        if (c.binding == nullptr || c.binding->kind != doc::BindingKind::Control || c.host == nullptr ||
            c.host->panelFace() == nullptr)
          return false;
        const panel::BoundInfo& info = c.host->panelFace()->target().info(*c.binding);
        if (!info.valid || info.setting) return false;
        return stop = f(Target{c.device, std::string(c.param), c.rect, *c.binding, c.host});
      });
      if (stop) return;
    }
  }
  std::optional<Target> targetAt(ui::Vec2 p) const {
    std::optional<Target> hit;
    forEachTarget([&](const Target& t) {
      if (t.rect.contains(p)) hit = t;
      return hit.has_value();
    });
    return hit;
  }

  ui::Cursor cursorAt(ui::Vec2 p) const override { return targetAt(p) ? ui::Cursor::Pointer : ui::Cursor::Arrow; }

  bool onPointer(const ui::PointerEvent& e) override {
    if (e.type == ui::PointerType::Move) {
      const std::optional<Target> t = targetAt(e.pos);
      setHover(t ? t->rect : ui::IRect{});
      return false;
    }
    if (e.type != ui::PointerType::Down) return e.type == ui::PointerType::Up;
    ViewContext& ctx = impl_.ctx();
    const std::optional<Target> t = targetAt(e.pos);
    if (!t) {
      ctx.setMidiMapTarget(std::nullopt);
      return true;
    }
    if (tree()) tree()->setFocus(&impl_.view);  // Delete removes the picked control's mapping (device.delete)
    ctx.setMidiMapTarget(ViewContext::MidiMapTarget::device(t->device, t->param));
    if (e.button == ui::PointerButton::Right) openMenu(*t, e.pos);
    markDirty();
    return true;
  }

  ui::InfoText info() const override {
    return {"MIDI Map Mode", "Click a control, then move a knob, fader or key of a MIDI controller: it moves that control "
                             "from now on. Right-click a mapped control for its takeover and range; Delete removes its "
                             "mapping. Ctrl+M ends MIDI Map mode."};
  }

  void paint(ui::PaintContext& ctx) override {
    const ui::Theme* th = ctx.res.theme;
    if (th == nullptr) return;
    const doc::Project& p = impl_.doc();
    const std::optional<ViewContext::MidiMapTarget>& picked = impl_.ctx().midiMapTarget();
    const ui::Rgba tint = th->accent.primary;
    forEachTarget([&](const Target& t) {
      const doc::ControlMapping* m = doc::findControlMapping(p, doc::ParamRef::device(t.device, t.param));
      const bool isPicked = picked && picked->ref == doc::ParamRef::device(t.device, t.param);
      const bool hot = t.rect == hover_;
      paint::box(ctx.dl, t.rect, 0.0f, ui::withAlpha(tint, m != nullptr ? 110 : hot ? 70 : 40),
                 isPicked || hot ? th->accent.focus : ui::withAlpha(tint, 200));
      if (isPicked) {  // a second outline: the picked control reads at a glance
        const int32_t g = ctx.scale.px(2.0f);
        paint::box(ctx.dl, {t.rect.x - g, t.rect.y - g, t.rect.w + 2 * g, t.rect.h + 2 * g}, 0.0f, 0, th->accent.focus);
      }
      if (m != nullptr && ctx.res.uiFonts != nullptr && ctx.res.text != nullptr) {  // its source, on a pill at the bottom
        const std::string label = doc::controlSourceLabel(*m);
        const ui::FontId font = ctx.res.uiFonts->small;
        const int32_t pad = ctx.scale.px(3.0f), h = ctx.scale.px(13.0f);
        const int32_t w = std::min(t.rect.w, ctx.res.text->shape(font, label).advance + 2 * pad);
        const ui::IRect pill{t.rect.x + (t.rect.w - w) / 2, t.rect.bottom() - h, w, h};
        ctx.dl.addRoundedRectFilled(pill.toRect(), 0.5f * static_cast<float>(h), ui::withAlpha(tint, 230));
        paint::text(ctx, font, pill, label, th->surface.background, ui::TextAlign::Center);
      }
      return false;
    });
  }

private:
  void setHover(ui::IRect r) {
    if (r == hover_) return;
    hover_ = r;
    markDirty();
  }

  // Takeover, range and removal of a mapped control (one undo step each).
  void openMenu(const Target& t, ui::Vec2 at) {
    ViewContext& ctx = impl_.ctx();
    const doc::ParamRef ref = doc::ParamRef::device(t.device, t.param);
    const doc::ControlMapping* cur = doc::findControlMapping(impl_.doc(), ref);
    if (cur == nullptr) {
      ctx.setStatus("MIDI Map: move a controller to map " + std::string(t.param));
      return;
    }
    const double here = t.host->panelFace()->target().position(t.binding);
    auto edit = [&ctx, ref](auto change) {
      return [&ctx, ref, change] {
        const doc::ControlMapping* m = doc::findControlMapping(*ctx.doc(), ref);
        if (m == nullptr) return;
        doc::ControlMapping n = *m;
        change(n);
        if (Status s = ctx.store().dispatch(doc::SetControlMapping{n}); !s) ctx.setStatus("MIDI Map: " + s.error().message);
      };
    };
    std::vector<ui::MenuItem> takeover;
    const std::pair<doc::ControlTakeover, const char*> kinds[] = {
        {doc::ControlTakeover::Pickup, "Pickup"}, {doc::ControlTakeover::Scale, "Value Scaling"}, {doc::ControlTakeover::None, "None"}};
    for (const auto& [k, name] : kinds) {
      ui::MenuItem it = ui::MenuItem::item(name, edit([k](doc::ControlMapping& n) { n.takeover = k; }));
      it.checked = cur->takeover == k;
      takeover.push_back(std::move(it));
    }
    char range[64];
    std::snprintf(range, sizeof range, "Range %.0f%% \xE2\x86\x92 %.0f%%", cur->min * 100.0, cur->max * 100.0);
    std::vector<ui::MenuItem> items;
    ui::MenuItem head = ui::MenuItem::item(doc::controlSourceLabel(*cur) + (cur->port.empty() ? "" : " \xC2\xB7 " + cur->port));
    head.enabled = false;
    items.push_back(std::move(head));
    items.push_back(ui::MenuItem::sub("Takeover", std::move(takeover)));
    ui::MenuItem r = ui::MenuItem::item(range);
    r.enabled = false;
    items.push_back(std::move(r));
    items.push_back(ui::MenuItem::item("Set Min to Current", edit([here](doc::ControlMapping& n) { n.min = here; })));
    items.push_back(ui::MenuItem::item("Set Max to Current", edit([here](doc::ControlMapping& n) { n.max = here; })));
    items.push_back(ui::MenuItem::item("Invert Range", edit([](doc::ControlMapping& n) { std::swap(n.min, n.max); })));
    items.push_back(ui::MenuItem::item("Full Range", edit([](doc::ControlMapping& n) {
      n.min = 0.0;
      n.max = 1.0;
    })));
    items.push_back(ui::MenuItem::sep());
    items.push_back(ui::MenuItem::item("Remove Mapping", [&ctx] { (void)ctx.removePickedMapping(); }, "Delete"));
    ui::openContextMenu(*this, at, std::move(items));
  }

  DeviceChainView::Impl& impl_;
  ui::IRect hover_{};
};

}  // namespace

// Shows or hides the overlay as the context's MIDI Map mode says (kept the last child but the frozen veil: sync()).
void DeviceChainView::Impl::syncMidiMap() {
  const bool on = ctx().midiMapMode();
  if (on && midiOverlay == nullptr) {
    midiOverlay = &content->addChild(std::make_unique<MidiMapOverlay>(*this));
    content->invalidateArrange();
  } else if (!on && midiOverlay != nullptr) {
    retiredFrames.push_back(content->removeChild(*midiOverlay));  // (a click on it may be dispatching)
    midiOverlay = nullptr;
    content->invalidateArrange();
  }
  if (midiOverlay != nullptr) midiOverlay->markDirty();
}

}  // namespace pq::views
