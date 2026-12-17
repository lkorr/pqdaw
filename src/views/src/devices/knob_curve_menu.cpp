// The "Knob Curve" submenu (TX.knob-curves). See pq/views/devices/knob_curve_menu.h.

#include "pq/views/devices/knob_curve_menu.h"

#include <memory>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_ops.h"
#include "pq/document/lower.h"
#include "pq/graph/param_curve.h"
#include "pq/meta/registry.h"
#include "pq/views/devices/device_model.h"
#include "pq/views/view_context.h"

namespace pq::views {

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
  const doc::DeviceLoc loc = doc::findDevice(*ctx.doc(), device);
  const doc::DeviceLibrary* lib = ctx.deviceLibrary();
  if (loc.device == nullptr || lib == nullptr || param.empty()) return std::nullopt;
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
