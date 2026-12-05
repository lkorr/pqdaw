#include "pq/views/depth_arcs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "pq/document/edit_ops.h"
#include "pq/document/wire_depth.h"
#include "pq/views/view_context.h"

namespace pq::views {

void depthArcSpan(double pos, double depth, bool bipolar, float& lo, float& hi, float& end) noexcept {
  const double p = std::clamp(pos, 0.0, 1.0);
  const double e = std::clamp(p + depth, 0.0, 1.0);
  const double a = bipolar ? std::clamp(p - std::fabs(depth), 0.0, 1.0) : std::min(p, e);
  const double b = bipolar ? std::clamp(p + std::fabs(depth), 0.0, 1.0) : std::max(p, e);
  lo = static_cast<float>(a);
  hi = static_cast<float>(b);
  end = static_cast<float>(e);
}

ui::Rgba depthColour(const doc::Wire& w) noexcept {
  // (no amber or yellow: the knobs' own value arcs are amber)
  static constexpr ui::Rgba kPalette[] = {
      ui::signal_theme::kAccent, ui::rgba(110, 226, 170), ui::signal_theme::kViolet,
      ui::rgba(255, 128, 160),   ui::rgba(90, 214, 236),  ui::rgba(170, 230, 90),
  };
  const uint32_t key = w.fromNoteSource() ? w.noteSource.value * 7u + 3u : w.from.value;
  return kPalette[key % std::size(kPalette)];
}

void depthArcs(const doc::Project& p, std::span<const doc::WireId> focus, doc::DeviceId device, std::string_view param,
               double pos, std::vector<DepthArc>& out) {
  out.clear();
  if (focus.empty()) return;
  bool any = false;
  for (const doc::Wire& w : doc::wiresOf(p)) {
    if (!w.depth() || w.toMixer() || w.to != device || w.param != param) continue;
    DepthArc a;
    a.wire = w.id;
    a.depth = w.amount;
    a.bipolar = w.bipolar;
    a.focused = std::binary_search(focus.begin(), focus.end(), w.id);
    a.colour = depthColour(w);
    depthArcSpan(pos, w.amount, w.bipolar, a.lo, a.hi, a.end);
    any = any || a.focused;
    out.push_back(a);
  }
  if (!any) {
    out.clear();
    return;
  }
  std::stable_partition(out.begin(), out.end(), [](const DepthArc& a) { return !a.focused; });
}

std::vector<doc::WireId> modulationFocusOf(const doc::Project& p, std::span<const doc::WireId> wires,
                                           std::span<const doc::DeviceId> devices) {
  std::vector<doc::WireId> out;
  for (const doc::WireId id : wires)
    if (const doc::Wire* w = doc::findWire(p, id); w != nullptr && w->depth()) out.push_back(id);
  if (!devices.empty())
    for (const doc::Wire& w : doc::wiresOf(p)) {
      if (!w.depth() || w.fromNoteSource() || !w.from.valid()) continue;
      const doc::DeviceLoc from = doc::findDevice(p, w.from);
      if (from.device == nullptr || from.track == nullptr) continue;
      for (const doc::DeviceId d : devices)
        if (w.from == d || doc::groupContains(from.track->devices, d, w.from)) {
          out.push_back(w.id);
          break;
        }
    }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

std::string depthSourceName(const doc::Project& p, const doc::Wire& w) {
  if (w.fromNoteSource()) {
    const doc::Track* t = doc::findTrackPtr(p, w.noteSource);
    const doc::NoteOutput* o = doc::findNoteOutput(w.port);
    return (t != nullptr ? t->name : std::string("Track")) + " " + (o != nullptr ? std::string(o->label) : std::string("notes"));
  }
  const doc::DeviceLoc l = doc::findDevice(p, w.from);
  const doc::Device* d = l.device;
  // A block inside a group (the LFO's adder, an envelope's engine) is named by its group.
  for (uint32_t k = 0; d != nullptr && d->name.empty() && d->group.valid() && l.track != nullptr && k < doc::kMaxGroupDepth; ++k) {
    const doc::Device* g = nullptr;
    for (const doc::DevicePtr& x : l.track->devices)
      if (x->id == d->group) g = x.get();
    if (g == nullptr) break;
    d = g;
  }
  if (d != nullptr && !d->name.empty()) return d->name;
  return d != nullptr ? d->patch : std::string("Modulation");
}

std::string depthText(const doc::Project& p, const doc::Wire& w) {
  char buf[64];
  std::snprintf(buf, sizeof buf, ": depth %+.0f %% %s", w.amount * 100.0, w.bipolar ? "bipolar" : "unipolar");
  return depthSourceName(p, w) + buf;
}

void appendDepthItems(std::vector<ui::MenuItem>& items, ViewContext& ctx, doc::WireId id) {
  const doc::Snapshot& s = ctx.doc();
  if (!s) return;
  const doc::Wire* w = doc::findWire(*s, id);
  if (w == nullptr || !doc::knobTarget(*s, *w)) return;
  ViewContext* c = &ctx;
  auto run = [c](doc::ops::EditResult e) {
    if (e && !e->empty()) (void)c->store().dispatch(e->command);
  };
  items.push_back(ui::MenuItem::sep());
  for (const bool bi : {false, true}) {
    ui::MenuItem it = ui::MenuItem::item(bi ? "Bipolar" : "Unipolar", [c, id, bi, run] {
      const doc::Wire* x = doc::findWire(*c->doc(), id);
      if (x == nullptr) return;
      run(x->raw() ? doc::ops::setWireLaw(*c->doc(), id, doc::WireLaw::Depth, bi) : doc::ops::setWirePolarity(*c->doc(), id, bi));
    });
    it.checked = w->depth() && w->bipolar == bi;
    items.push_back(std::move(it));
  }
  ui::MenuItem raw = ui::MenuItem::item("Raw (Adds in the Knob's Units)", [c, id, run] {
    const doc::Wire* x = doc::findWire(*c->doc(), id);
    if (x == nullptr) return;
    run(doc::ops::setWireLaw(*c->doc(), id, x->raw() ? doc::WireLaw::Depth : doc::WireLaw::Raw));
  });
  raw.checked = w->raw();
  items.push_back(std::move(raw));
  ui::MenuItem inv = ui::MenuItem::item("Invert", [c, id, run] {
    if (const doc::Wire* x = doc::findWire(*c->doc(), id)) run(doc::ops::setWireAmount(*c->doc(), id, -x->amount));
  });
  inv.enabled = w->depth();
  items.push_back(std::move(inv));
  ui::MenuItem reset = ui::MenuItem::item("Reset Depth (50 %)", [c, id, run] {
    run(doc::ops::setWireAmount(*c->doc(), id, doc::kDefaultWireAmount));
  });
  reset.enabled = w->depth();
  items.push_back(std::move(reset));
}

}  // namespace pq::views
