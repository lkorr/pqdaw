// The "Knob Curve" submenu (TX.knob-curves). See pq/views/devices/knob_curve_menu.h.

#include "pq/views/devices/knob_curve_menu.h"

#include <algorithm>
#include <memory>
#include <vector>

#include "../common/paint.h"
#include "pq/document/devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/lower.h"
#include "pq/document/note_devices.h"
#include "pq/document/plugin_devices.h"
#include "pq/graph/param_curve.h"
#include "pq/meta/registry.h"
#include "pq/views/devices/device_model.h"
#include "pq/ui/theme.h"
#include "pq/views/view_context.h"

namespace pq::views {

void paintMidiMapMark(ui::PaintContext& ctx, ui::IRect r, bool mode, const doc::ControlMapping* m, bool picked, bool hot) {
  const ui::Theme* th = ctx.res.theme;
  if (th == nullptr || r.w <= 0 || r.h <= 0) return;
  const ui::Rgba tint = th->accent.primary;
  if (!mode) {  // a mapped control's mark: a small accent dot at its top right
    if (m == nullptr) return;
    const float d = std::max(1.5f, 2.0f * ctx.scale.factor);
    ctx.dl.addCircleFilled({static_cast<float>(r.x + r.w) - d - 1.0f, static_cast<float>(r.y) + d + 1.0f}, d, tint);
    return;
  }
  paint::box(ctx.dl, r, 0.0f, ui::withAlpha(tint, m != nullptr ? 110 : hot ? 70 : 40),
             picked || hot ? th->accent.focus : ui::withAlpha(tint, 200));
  if (picked) {  // a second outline: the picked control reads at a glance
    const int32_t g = ctx.scale.px(2.0f);
    paint::box(ctx.dl, {r.x - g, r.y - g, r.w + 2 * g, r.h + 2 * g}, 0.0f, 0, th->accent.focus);
  }
  if (m != nullptr && ctx.res.uiFonts != nullptr && ctx.res.text != nullptr) {  // its source, on a pill at the bottom
    const std::string label = doc::controlSourceLabel(*m);
    const ui::FontId font = ctx.res.uiFonts->small;
    const int32_t pad = ctx.scale.px(3.0f), h = std::min(r.h, ctx.scale.px(13.0f));
    const int32_t w = std::min(r.w, ctx.res.text->shape(font, label).advance + 2 * pad);
    // (a thin control — a slider, a fader — has it at its right end: at its bottom it would cover the whole track)
    const bool thin = r.h < 2 * ctx.scale.px(13.0f);
    const ui::IRect pill = thin ? ui::IRect{r.x + r.w - w, r.y + (r.h - h) / 2, w, h} : ui::IRect{r.x + (r.w - w) / 2, r.bottom() - h, w, h};
    ctx.dl.addRoundedRectFilled(pill.toRect(), 0.5f * static_cast<float>(h), ui::withAlpha(tint, 230));
    paint::text(ctx, font, pill, label, th->surface.background, ui::TextAlign::Center);
  }
}

void appendMidiLearnItems(std::vector<ui::MenuItem>& items, ViewContext& ctx, const doc::ParamRef& ref, const std::string& param) {
  const doc::Snapshot& d = ctx.doc();
  if (!d || !doc::paramTargetExists(*d, ref)) return;
  if (ref.kind == doc::ParamKind::DeviceParam && (param.empty() || ref != doc::ParamRef::device(doc::DeviceId{ref.owner}, param)))
    return;
  ViewContext* c = &ctx;
  const std::string name = ref.kind == doc::ParamKind::DeviceParam ? param : std::string();
  items.push_back(ui::MenuItem::item("MIDI Learn", [c, ref, name] { c->learnOnce(ViewContext::MidiMapTarget{ref, name}); }));
  if (const doc::ControlMapping* m = doc::findControlMapping(*d, ref))
    items.push_back(ui::MenuItem::item("Remove MIDI Mapping (" + doc::controlSourceLabel(*m) + ")", [c, ref] {
      if (doc::findControlMapping(*c->doc(), ref) != nullptr) (void)c->store().dispatch(doc::RemoveControlMapping{ref});
    }));
}

std::optional<ui::MenuItem> knobCurveMenu(ViewContext& ctx, doc::DeviceId device, const std::string& param) {
  const doc::DeviceLoc loc = ctx.findDevice(device);
  const doc::DeviceLibrary* lib = ctx.deviceLibrary();
  if (loc.device == nullptr || lib == nullptr || param.empty()) return std::nullopt;
  if (doc::isPluginDevice(*loc.device) || doc::isNoteDevice(*loc.device)) return std::nullopt;  // AQ.4: refused there (ops::setParamCurve)
  const graph::Patch* patch = lib->patchOf(*loc.device);
  const graph::ParamDecl* decl = patch != nullptr ? doc::findParamDecl(*patch, param) : nullptr;
  if (decl == nullptr) return std::nullopt;
  // GU.1: the presets over the declared curve (doc::curvePresets); the one on is the stored curve's (else the declared).
  const dsp::Curve declared = graph::declaredCurve(*decl);
  const dsp::Curve* stored = loc.device->curve(param);
  const dsp::Curve& on = stored != nullptr ? *stored : declared;
  auto sameItem = [](dsp::CurvePreset a, dsp::CurvePreset b) {
    auto norm = [](dsp::CurvePreset x) { return x == dsp::CurvePreset::Exp0 ? dsp::CurvePreset::Octave : x; };
    return norm(a) == norm(b);
  };
  std::vector<ui::MenuItem> items;
  for (const dsp::CurvePreset c : doc::curvePresets(declared)) {
    std::string label = devices::knobCurveLabel(c);
    if (sameItem(c, declared.preset)) label += " (default)";
    ViewContext* cx = &ctx;
    ui::MenuItem it = ui::MenuItem::item(std::move(label), [cx, device, param, c] {
      const doc::DeviceLibrary* l = cx->deviceLibrary();
      if (l == nullptr) return;
      if (auto e = doc::ops::setParamCurvePreset(*cx->doc(), *l, device, param, c); !e) cx->setStatus(e.error().message);
      else if (!e->empty()) (void)cx->store().dispatch(e->command);
    });
    it.checked = sameItem(c, on.preset);
    items.push_back(std::move(it));
  }
  if (items.size() < 2) return std::nullopt;
  return ui::MenuItem::sub("Knob Curve", std::move(items));
}

}  // namespace pq::views
