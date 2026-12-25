// The Device view (T4.1; racks T4.8): pq/views/device_chain/device_chain.h.
#include "pq/document/plugin_devices.h"
#include "pq/views/plugin_editors.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/note_preview.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <utility>

#include "../common/eq_menu.h"
#include "../common/paint.h"
#include "../common/items_menu.h"
#include "internal.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules.h"
#include "pq/document/lower.h"
#include "pq/ui/controls.h"
#include "pq/ui/theme.h"
#include "pq/views/device_chain/wiring.h"
#include "pq/views/device_chain/plugin_param_picker.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/devices/knob_curve_menu.h"
#include "pq/views/meta/face_targets.h"
#include "pq/views/shell/shell.h"
#include "pq/document/meta.h"
#include "pq/document/note_devices.h"
#include "pq/document/plugin_devices.h"
#include "pq/graph/patch_file.h"
#include "pq/meta/registry.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views {

using namespace device_chain;

// ---- Impl ------------------------------------------------------------------------------------------------------

bool DeviceChainView::Impl::run(const doc::ops::EditResult& e, bool selectResult) {
  if (!e) {
    view.ctx_.setStatus(e.error().message);
    return false;
  }
  if (e->empty()) return false;
  if (Status s = view.ctx_.store().dispatch(e->command); !s) {
    view.ctx_.setStatus(s.error().message);
    return false;
  }
  if (selectResult && !e->devices.empty()) {
    // (AQ.7: what has a frame — not the macros of a pasted rack.)
    std::vector<doc::DeviceId> shownOnes;
    for (const doc::DeviceId d : e->devices)
      if (frameOf(d) != nullptr) shownOnes.push_back(d);
    view.select(shownOnes.empty() ? e->devices : shownOnes);
  }
  return true;
}

void DeviceChainView::Impl::live(const doc::ops::EditResult& e) {
  if (e && !e->empty()) (void)view.ctx_.store().dispatch(e->command);
}

int32_t DeviceChainView::Impl::frameIndex(doc::DeviceId id) const noexcept {
  for (size_t i = 0; i < frames.size(); ++i)
    if (frames[i]->id() == id) return static_cast<int32_t>(i);
  return -1;
}

FrameBase* DeviceChainView::Impl::frameOf(doc::DeviceId id) const noexcept {
  const auto it = all.find(id.value);
  return it == all.end() ? nullptr : it->second;
}

void DeviceChainView::Impl::reindex() {
  all.clear();
  for (FrameBase* f : frames) f->collect(all);
  for (auto& [id, f] : all)
    f->setSelected(std::find(view.selection_.begin(), view.selection_.end(), doc::DeviceId{id}) != view.selection_.end());
}

std::string DeviceChainView::Impl::templateKey(const doc::DeviceLibrary* lib, const doc::Device& d) {
  (void)lib;
  // TMM.10: a native engine's form follows its position (first: the note source reaches it).
  if (doc::isMetaDevice(d)) return d.patch + (d.kind == doc::DeviceKind::Instrument ? "#instrument" : "#effect");
  return d.patch;
}

const PanelTemplate* DeviceChainView::Impl::templateFor(const doc::Device& d) {
  const doc::DeviceLibrary* lib = view.ctx_.deviceLibrary();
  const std::string key = templateKey(lib, d);
  if (key.empty()) return nullptr;
  if (const auto it = templates.find(key); it != templates.end()) return it->second.get();
  std::unique_ptr<PanelTemplate>& t = templates[key];
  const graph::Patch* callee = lib != nullptr ? lib->patchOf(d) : nullptr;
  if (callee == nullptr) return nullptr;
  t = std::make_unique<PanelTemplate>();
  t->sig = devices::signatureOf(*callee);
  if (const meta::Type* type = meta::findType(doc::metaDeviceType(d)); type != nullptr) t->title = std::string(type->name);
  else if (const doc::DeviceInfo* info = lib->infoOf(d)) t->title = info->name;
  else t->title = d.patch;
  return t.get();
}

const devices::ParamInfo* DeviceChainView::Impl::paramInfo(doc::DeviceId device, std::string_view param) {
  const doc::DeviceLibrary* lib = view.ctx_.deviceLibrary();
  const doc::Device* d = doc::findDevice(doc(), device).device;
  const graph::Patch* patch = lib != nullptr && d != nullptr ? lib->patchOf(*d) : nullptr;
  if (patch == nullptr) return nullptr;
  std::unique_ptr<devices::DeviceSignature>& sig = sigs[patch];
  if (!sig) sig = std::make_unique<devices::DeviceSignature>(devices::signatureOf(*patch));
  const devices::ParamInfo* info = sig->findParam(param);
  if (info == nullptr) return nullptr;
  paramScratch = *info;
  paramScratch.curve = devices::storedCurve(*info, *d);  // GU.1: the block's own knob curve
  return &paramScratch;
}

const DeviceChainView::Impl::DevIx* DeviceChainView::Impl::devIx(doc::DeviceId id) const {
  const doc::Track* t = track();
  if (t == nullptr) return nullptr;
  if (ixFrom != view.ctx_.doc() || ixTrack != t->id) {
    ixFrom = view.ctx_.doc();
    ixTrack = t->id;
    ix.clear();
    ix.reserve(t->devices.size());
    for (const doc::DevicePtr& d : t->devices) ix.emplace(d->id.value, DevIx{d.get(), {}});
    for (auto& [key, e] : ix) {  // as doc::outermostGroup (a group outside the list ends the walk)
      const doc::Device* at = e.device;
      for (uint32_t step = 0; at != nullptr && at->group.valid() && step < doc::kMaxGroupDepth; ++step) {
        e.outer = at->group;
        const auto g = ix.find(at->group.value);
        at = g != ix.end() ? g->second.device : nullptr;
      }
    }
  }
  const auto it = ix.find(id.value);
  return it != ix.end() ? &it->second : nullptr;
}

FrameBase* DeviceChainView::Impl::frameFor(doc::DeviceId device) const {
  if (FrameBase* f = frameOf(device)) return f;
  // A member: the nearest group around it that has a frame of its own (not a rack: its chains' blocks have theirs).
  const doc::Project& p = doc();
  auto find = [&](doc::DeviceId id) {  // SW.P1: the shown track's by its index (a project walk per level otherwise)
    const DevIx* e = devIx(id);
    return e != nullptr ? e->device : doc::findDevice(p, id).device;
  };
  const doc::Device* d = find(device);
  for (uint32_t depth = 0; d != nullptr && d->group.valid() && depth < 64; ++depth) {
    if (FrameBase* f = frameOf(d->group)) return f->isRack() ? nullptr : f;
    d = find(d->group);
  }
  return nullptr;
}

panel::PanelHost* DeviceChainView::Impl::hostOf(doc::DeviceId device, std::string_view param, doc::Binding* binding) const {
  const FrameBase* f = frameFor(device);
  if (f == nullptr) return nullptr;
  panel::PanelHost* out = nullptr;
  forEachPanelControl(*f, [&](const PanelControl& c) {
    if (c.device != device || c.param != param) return false;
    out = c.host;
    if (binding != nullptr) *binding = *c.binding;
    return true;
  });
  return out;
}

bool DeviceChainView::Impl::showAutomated(size_t k, std::optional<double> pos) {
  const doc::Binding& b = autoControls[k];
  const FrameBase* f = frameFor(b.device);
  if (f == nullptr) return false;
  autoHosts.clear();
  f->hosts(autoHosts);
  bool seen = false;
  for (panel::PanelHost* h : autoHosts) {
    panel::GroupPanelFace* g = h->panelFace();
    if (g == nullptr || (pos && !h->inView())) continue;
    seen = true;
    if (g->target().showPosition(b, pos) && std::find(autoMoved.begin(), autoMoved.end(), h) == autoMoved.end()) autoMoved.push_back(h);
  }
  return seen;
}

std::vector<ui::MenuItem> DeviceChainView::Impl::deviceMenu(doc::TrackId trackId, doc::ChainId chain, uint32_t index,
                                                            bool instruments) {
  std::vector<ui::MenuItem> items;
  const doc::DeviceLibrary* lib = view.ctx_.deviceLibrary();
  if (lib == nullptr || (!trackId.valid() && !chain.valid())) {
    ui::MenuItem none = ui::MenuItem::item(lib == nullptr ? "No device library" : "No track selected");
    none.enabled = false;
    items.push_back(std::move(none));
    return items;
  }
  DeviceChainView* v = &view;
  // T5.11: a new device applies its default preset (the User Library's Defaults/<Device>.pqpreset) when there is one.
  auto add = [v, trackId, chain, index](std::string patch, doc::DeviceKind kind) {
    std::vector<doc::DeviceId> beside;
    auto r = addCatalogDevice(v->ctx_, patch, kind, DeviceSlot{trackId, index, chain, &beside});
    if (!r) {
      v->ctx_.setStatus("Add Device: " + r.error().message);
      return;
    }
    const doc::DeviceId one[1] = {*r};
    if (!showBeside(v->ctx_, beside)) v->select(one);  // BR25.E (beside the path: in the free rack; the path's selection stays)
  };
  // AP.2 (pq/document/note_devices.h): the note effects — on a MIDI track's notes link (ops::addDevice puts them after
  // the note effects there, before the instrument), never in a rack chain.
  {
    ui::MenuItem head = ui::MenuItem::item("Note Effects");
    head.enabled = false;
    items.push_back(std::move(head));
    for (const doc::NoteDeviceType& t : doc::noteDeviceTypes()) {
      const std::string patch = doc::noteDevicePatch(t.id);
      ui::MenuItem it = ui::MenuItem::item("   " + t.name, [add, patch] { add(patch, doc::DeviceKind::AudioEffect); });
      it.enabled = instruments && !chain.valid();
      items.push_back(std::move(it));
    }
  }
  for (const doc::DeviceKind kind : {doc::DeviceKind::Instrument, doc::DeviceKind::AudioEffect}) {
    ui::MenuItem head = ui::MenuItem::item(kind == doc::DeviceKind::Instrument ? "Instruments" : "Audio Effects");
    head.enabled = false;
    if (!items.empty()) items.push_back(ui::MenuItem::sep());
    items.push_back(std::move(head));
    // GU.11: the built-in modules of that kind (group presets: Utility, Saturator, LFO, the instruments).
    for (const doc::ModuleInfo& m : doc::moduleInfos()) {
      const bool stockEffect = m.kind == doc::ModuleKind::Utility || m.kind == doc::ModuleKind::Saturator || m.kind == doc::ModuleKind::Lfo;
      if (kind == doc::DeviceKind::Instrument ? !m.instrument : (m.instrument || !stockEffect)) continue;
      const std::string patch = std::string(doc::kModuleItemPrefix) + std::string(m.key);
      ui::MenuItem it = ui::MenuItem::item("   " + std::string(m.name), [add, patch, kind] { add(patch, kind); });
      it.enabled = kind == doc::DeviceKind::AudioEffect || instruments;
      items.push_back(std::move(it));
    }
    // T4.8: the racks (Live lists them with the devices of their kind).
    const bool instrumentRack = kind == doc::DeviceKind::Instrument;
    ui::MenuItem rack = ui::MenuItem::item(instrumentRack ? "   Instrument Rack" : "   Audio Effect Rack",
                                           [add, instrumentRack, kind] {
                                             add(std::string(instrumentRack ? doc::kInstrumentRack : doc::kAudioEffectRack), kind);
                                           });
    rack.enabled = !instrumentRack || instruments;
    items.push_back(std::move(rack));
  }
  // VP.4 (pq/document/plugin_devices.h): the scanned plugins (instruments replace the instrument heading the path).
  // VP.7: the browser's op (addCatalogDevice: its default preset, a rack chain too; effects only there).
  if (const auto plugins = view.ctx_.pluginCatalog(); !plugins->empty()) {
    items.push_back(ui::MenuItem::sep());
    ui::MenuItem head = ui::MenuItem::item("Plugins");
    head.enabled = false;
    items.push_back(std::move(head));
    for (const doc::PluginRef& r : *plugins) {
      const bool inst = doc::pluginRefIsInstrument(r);
      const std::string label = "   " + r.name + (r.format == "clap" ? "  (CLAP)" : "  (VST3)");
      ui::MenuItem it = ui::MenuItem::item(label, [add, patch = doc::pluginDevicePatch(r.format, r.uid), inst] {
        add(patch, inst ? doc::DeviceKind::Instrument : doc::DeviceKind::AudioEffect);
      });
      it.enabled = inst ? (!chain.valid() && instruments) : true;
      items.push_back(std::move(it));
    }
  }
  // TMM.10: the meta modules — a chain meta device (its panel is its face). TMM.10-fix1: every one fits every slot of
  // every track; what it plays follows from what its chain input receives there (the note source first on a MIDI track,
  // else the previous device's signal); it replaces nothing (ops::addMetaDevice).
  {
    items.push_back(ui::MenuItem::sep());
    ui::MenuItem head = ui::MenuItem::item("Modules");
    head.enabled = false;
    items.push_back(std::move(head));
    for (const meta::Type* t : metaModuleTypes()) {
      const std::string patch = std::string(doc::kMetaDevicePrefix) + std::string(t->id);
      auto kind = doc::ops::metaDeviceKindAt(doc(), *t, trackId, index);
      ui::MenuItem it = ui::MenuItem::item("   " + std::string(t->name), [add, patch, k = kind ? *kind : doc::DeviceKind::Instrument] {
        add(patch, k);
      });
      it.enabled = kind.ok();
      items.push_back(std::move(it));
    }
  }
  return items;
}

void DeviceChainView::Impl::startDrag(doc::DeviceId id, const ui::PointerEvent& e) {
  drag.begin(e);
  dragging = id;
  dragged = dragList(id);
  collapse = view.selection().size() > 1 && (e.mods & (ui::mod::kShift | ui::mod::kCtrl)) == 0;
  drop = DropTarget{};
}

std::vector<doc::DeviceId> DeviceChainView::Impl::dragList(doc::DeviceId id) const {
  const std::span<const doc::DeviceId> sel = view.selection();
  if (std::find(sel.begin(), sel.end(), id) == sel.end()) return {id};
  std::vector<std::pair<int32_t, doc::DeviceId>> at;  // by its place in the list
  const doc::ChainId chain = frameIndex(id) >= 0 ? doc::ChainId{} : chainPlaceOf(doc(), id).chain;
  for (const doc::DeviceId d : sel) {
    int32_t i = frameIndex(d);
    if (chain.valid()) {
      const ChainPlace c = i < 0 ? chainPlaceOf(doc(), d) : ChainPlace{};
      i = c.chain == chain ? c.index : -1;
    }
    if (i >= 0) at.emplace_back(i, d);
  }
  std::sort(at.begin(), at.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::vector<doc::DeviceId> out;
  for (const auto& [i, d] : at) out.push_back(d);
  if (std::find(out.begin(), out.end(), id) == out.end()) return {id};
  return out;
}

namespace {
constexpr const char* kOneInstrument = "A chain holds one instrument";
}  // namespace

// T4.16c: a drop the document would refuse.
const char* DeviceChainView::Impl::refusal(const DropTarget& d, doc::DeviceId moved) const {
  if (d.kind != DropTarget::Kind::Chain && d.kind != DropTarget::Kind::NewChain) return nullptr;
  const doc::Project& p = doc();
  const doc::DeviceLoc moving = doc::findDevice(p, moved);
  // GU.9: the target rack (derived: a set of parallel groups); a rack being dragged is all of its chains.
  const std::optional<doc::RackInfo> into = doc::rackOf(p, d.kind == DropTarget::Kind::NewChain ? d.rack : d.chain);
  if (moving.device == nullptr || !into) return nullptr;
  const std::optional<doc::RackInfo> self = moving.track != nullptr ? doc::rackOfChain(p, *moving.track, moved) : std::nullopt;
  bool inside = false;
  if (self)
    for (const doc::RackChain& c : self->chains)
      inside = inside || into->findChain(c.id) != nullptr || into->holds(p, c.id) ||
               (moving.track != nullptr && groupContains(moving.track->devices, c.id, into->chains.front().id));
  else
    inside = moving.track != nullptr && groupContains(moving.track->devices, moved, into->chains.front().id);
  if (inside) return "A rack cannot go inside itself";
  if (moving.device->kind == doc::DeviceKind::Instrument && !doc::isMetaDevice(*moving.device) && !into->instrument)
    return "An instrument goes into an Instrument Rack, not an Audio Effect Rack";
  return nullptr;
}

void DeviceChainView::Impl::moveDrag(const ui::PointerEvent& e) {
  const float s = view.tree() ? view.tree()->scale() : 1.0f;
  drag.move(e.pos, s);
  if (!drag.moved) return;
  DropTarget d;
  // T4.8: a rack's chain list or the chain it shows, deepest first (a nested rack's frame lies inside its parent's).
  FrameBase* best = nullptr;
  for (auto& [id, f] : all) {
    if (!f->isRack() || !f->rect().contains(e.pos)) continue;
    if (best == nullptr || (f->rect().w <= best->rect().w && f->rect().h <= best->rect().h)) best = f;
  }
  bool inRack = false;
  // TX.free-rack: over the free-device rack (its tab or its canvas): out of the chain (a device of the track's own chain).
  const bool overFree = freeRack != nullptr && freeRack->visible() && freeRack->rect().contains(e.pos) && frameIndex(dragging) >= 0;
  if (overFree) {
    d.kind = DropTarget::Kind::Free;
    inRack = true;
  } else if (best != nullptr && best->id() != dragging) {
    inRack = best->dropAt(e.pos, d);
  }
  if (freeRack != nullptr) freeRack->setDropHighlight(overFree);
  if (!inRack) d = trackSlot(e.pos, dragging);
  // T4.16c: a drop the document would refuse shows NotAllowed instead of a marker.
  for (const doc::DeviceId id : dragged)
    if (d.refused == nullptr) d.refused = refusal(d, id);
  // A chain's instrument is replaced by the next one put there (Live): the second of two would delete the first.
  if (dragged.size() > 1 && (d.kind == DropTarget::Kind::Chain || d.kind == DropTarget::Kind::NewChain) && d.refused == nullptr &&
      std::count_if(dragged.begin(), dragged.end(), [&](doc::DeviceId id) {
        const doc::Device* x = doc::findDevice(doc(), id).device;
        return x != nullptr && (x->kind == doc::DeviceKind::Instrument || view.ctx_.isInstrumentGroup(id));
      }) > 1)
    d.refused = kOneInstrument;
  if (d.kind != drop.kind || d.index != drop.index || d.chain != drop.chain || d.rack != drop.rack || d.refused != drop.refused) {
    drop = d;
    content->markDirty();
  }
}

DropTarget DeviceChainView::Impl::trackSlot(ui::Vec2 pos, doc::DeviceId /*moving*/) const {
  DropTarget d;
  const float s = view.tree() ? view.tree()->scale() : 1.0f;
  // The track's chain: the gap nearest the pointer (before the first frame whose centre is right of it).
  d.kind = DropTarget::Kind::Track;
  auto slot = static_cast<uint32_t>(frames.size());
  for (size_t i = 0; i < frames.size(); ++i) {
    const ui::IRect r = frames[i]->rect();
    if (pos.x < static_cast<float>(r.x) + static_cast<float>(r.w) * 0.5f) {
      slot = static_cast<uint32_t>(i);
      break;
    }
  }
  // TX.all-free: the list is the main path and has no order rule (an instrument may move from the head like any block:
  // the cables decide what the notes reach). A rack chain keeps its own (rack_frame.cpp).
  d.index = slot;
  int32_t x = 0;
  const auto n = static_cast<uint32_t>(frames.size());
  if (slot < n) x = frames[slot]->rect().x - static_cast<int32_t>(std::lround(kFrameGap * s)) / 2;
  else if (n > 0) x = frames.back()->rect().right() + static_cast<int32_t>(std::lround(kFrameGap * s)) / 2;
  else x = content->rect().x + static_cast<int32_t>(std::lround(kChainPad * s));
  const ui::IRect r = content->rect();
  const int32_t w = std::max(2, static_cast<int32_t>(std::lround(2.0f * s)));
  const int32_t pad = static_cast<int32_t>(std::lround(kChainPad * s));
  d.marker = {x - w / 2, r.y + pad, w, r.h - 2 * pad};
  return d;
}

void DeviceChainView::Impl::endDrag(bool commit) {
  DropTarget d = drop;
  const bool moved = drag.moved;
  const doc::DeviceId pressed = dragging;
  const std::vector<doc::DeviceId> ids = std::exchange(dragged, {});
  const bool alone = std::exchange(collapse, false);
  drag.end();
  dragging = {};
  if (freeRack != nullptr) freeRack->setDropHighlight(false);
  if (drop.kind != DropTarget::Kind::None) {
    drop = DropTarget{};
    content->markDirty();
  }
  if (commit && !moved && alone) view.select(std::span<const doc::DeviceId>(&pressed, 1));
  if (!commit || !moved || d.kind == DropTarget::Kind::None) return;
  if (d.refused != nullptr) {
    view.ctx_.setStatus(d.refused);
    return;
  }
  const std::optional<doc::RackInfo> rk = d.kind == DropTarget::Kind::Chain ? doc::rackOf(doc(), d.chain) : std::nullopt;
  // The last goes to the drop, then each one before it right in front of the one placed before: one undo step. (From the back:
  // while one moves, what plays it is still ahead of it, so no effect stands for the instrument in between.) A drop in front of
  // dragged ones is behind them: neighbours dropped where they are stay there.
  const auto taken = [&](doc::DeviceId x) { return std::find(ids.begin(), ids.end(), x) != ids.end(); };
  if (d.kind == DropTarget::Kind::Track)
    while (d.index < frames.size() && taken(frames[d.index]->id())) ++d.index;
  if (const doc::RackChain* c = rk ? rk->findChain(d.chain) : nullptr; c != nullptr)
    while (d.index < c->devices.size() && taken(c->devices[d.index]->id)) ++d.index;
  doc::DocumentStore& st = view.ctx_.store();
  if (Status s = st.beginGesture(ids.size() > 1 && d.kind != DropTarget::Kind::Free ? "Move Devices" : ""); !s) {
    view.ctx_.setStatus(s.error().message);
    return;
  }
  bool any = false;
  for (size_t i = ids.size(); i-- > 0;) {
    const doc::ops::EditResult e = placeDragged(d, ids[i], i + 1 < ids.size() ? ids[i + 1] : doc::DeviceId{});
    Status s = !e ? Status(e.error()) : e->empty() ? Status(Ok{}) : st.dispatch(e->command);
    if (s && std::any_of(ids.begin(), ids.end(), [&](doc::DeviceId x) { return doc::findDevice(doc(), x).device == nullptr; }))
      s = Error{ErrorCode::InvalidArgument, kOneInstrument, {}};  // (whatever it was: a drag loses nothing it carries)
    if (!s) {
      (void)st.cancelGesture();
      view.ctx_.setStatus(s.error().message);
      return;
    }
    any = any || !e->empty();
  }
  if (!any) {  // where they were
    (void)st.cancelGesture();
    return;
  }
  (void)st.commitGesture();
  if (d.kind == DropTarget::Kind::Free) view.selection_.clear();
  else view.select(ids);
  if (rk)  // the rack's frame (its chain on the path) shows the chain they went into
    for (const doc::RackChain& c : rk->chains) shownChain[c.id.value] = d.chain;
}

doc::ops::EditResult DeviceChainView::Impl::placeDragged(const DropTarget& d, doc::DeviceId id, doc::DeviceId before) const {
  const doc::Project& p = doc();
  doc::IdSource& ids = view.ctx_.store().ids();
  const doc::DeviceLibrary* lib = view.ctx_.deviceLibrary();
  switch (d.kind) {
    case DropTarget::Kind::Track: {
      // TX.all-free: a reorder rewires — the device leaves the path where it was (dissolved there: the path stays
      // connected) and is spliced in at the slot (counted with it in its old place, as the frames show it).
      uint32_t slot = d.index;
      if (const doc::Track* t = track(); before.valid() && t != nullptr) {
        const doc::MainPath path = doc::mainPath(p, *t);
        int32_t at = path.indexOf(before);
        if (const std::optional<doc::RackInfo> r = doc::rackOfChain(p, *t, before))  // (a rack: one of its chains is on the path)
          for (const doc::RackChain& c : r->chains) at = std::max(at, path.indexOf(c.id));
        slot = at < 0 ? doc::kAppend : static_cast<uint32_t>(at);
      }
      return doc::ops::moveOnPath(p, ids, lib, id, view.track_, slot);
    }
    case DropTarget::Kind::NewChain:
      if (!before.valid()) return doc::ops::moveDeviceToNewChain(p, ids, id, d.rack);
      [[fallthrough]];
    case DropTarget::Kind::Chain: {
      const auto placeOf = [&](doc::DeviceId x) {  // (a nested rack stands in the chain's list by its first chain)
        const doc::Track* t = track();
        const std::optional<doc::RackInfo> r = t != nullptr ? doc::rackOfChain(p, *t, x) : std::nullopt;
        return chainPlaceOf(p, r ? r->chains.front().id : x);
      };
      const ChainPlace at = placeOf(id), next = before.valid() ? placeOf(before) : ChainPlace{};
      const doc::ChainId chain = before.valid() ? next.chain : d.chain;
      uint32_t to = before.valid() ? static_cast<uint32_t>(next.index) : d.index;
      if (at.chain == chain && at.index >= 0) {
        if (to > static_cast<uint32_t>(at.index)) --to;
        if (to == static_cast<uint32_t>(at.index)) break;  // where it is
      }
      return doc::ops::moveIntoChain(p, ids, id, to, chain);  // TX.all-free: off the path first
    }
    case DropTarget::Kind::Free: return doc::ops::takeOffPath(p, ids, lib, std::span<const doc::DeviceId>(&id, 1));  // TX.free-rack
    case DropTarget::Kind::None: break;
  }
  return doc::ops::Edit{};
}

namespace {

// ---- A leaf's frame: its panel (GU.13: a synthetic group-system panel in a Live-style frame), plus selection, the reorder
// drag and the context menu ------------------------------------------------------------------------------------------

class DeviceFrame final : public FrameBase {
public:
  DeviceFrame(DeviceChainView::Impl& impl, ViewContext& ctx, const doc::Device& d, const PanelTemplate* tpl, std::string key)
      : FrameBase("device[" + std::to_string(d.id.value) + "]", impl, ctx, d.id), key_(std::move(key)) {
    setLayout(ui::LayoutKind::Custom);
    if (tpl != nullptr) {
      bool face = false;
      exposed_ = exposedOf(ctx, d);  // VP.7: a plugin's knobs are its exposed params
      auto p = std::make_shared<const doc::Panel>(panel::leafPanel(tpl->sig, d, &face, exposed_));
      auto gf = std::make_unique<panel::GroupPanelFace>([p]() -> doc::PanelPtr { return p; },
                                                         panel::makeDocPanelTarget(ctx, d.id, [this]() -> ui::Widget* {
                                                           return panel_ != nullptr ? &panel_->host() : nullptr;
                                                         }));
      gf->setOwner(d.id);
      panel::BlockFrame::Options o;
      o.title = tpl->title;
      o.exports = tpl->sig.exports;
      if (face) o.minWidth = 212.0f;  // the title bar keeps room for a module's name (BR.I: the face at 1:1)
      if (doc::isPluginDevice(d)) o.minWidth = 212.0f;  // VP.7: its name, "+", ED and the preset slot
      panel_ = &add<panel::BlockFrame>("panel", std::move(gf), std::move(o));
      panel_->setActive(d.active);
      panel_->onActivate = [this](bool on) {
        impl_.run(doc::ops::setDevicesActive(*ctx_.doc(), std::vector<doc::DeviceId>{id_}, on), false);
      };
      panel_->onSizeChanged = [this] { impl_.content->invalidateLayout(); };
      // T4.7: a jack press and the drag after it go to the cable layer (installWiring).
      panel_->onJackPressed = [this](std::string_view port, ui::Vec2 pos) {
        ui::PointerEvent e;
        e.type = ui::PointerType::Down;
        e.button = ui::PointerButton::Left;
        e.pos = pos;
        if (impl_.view.onJack) impl_.view.onJack(id_, port, e);
      };
      panel_->onJackDrag = [this](const ui::PointerEvent& e) {
        if (impl_.view.onJack) impl_.view.onJack(id_, {}, e);
      };
      title_ = tpl->title;
      if (!d.name.empty()) panel_->setTitle(d.name);  // T4.17
      // T5.11: the preset slot names the last preset loaded here; a click hot-swaps the device's presets in the browser.
      panel_->setPresetName(ctx.library().presetName(d.id));
      panel_->onPresetClick = [this] { impl_.view.hotSwap(id_); };
      plugin_ = doc::isPluginDevice(d);
      refreshProblem();
    }
    if (tpl == nullptr) missing_ = "'" + d.patch + "' is not available: bypassed";
  }

  // VP.4b: a plugin's instance problem (a missing plugin: red title, the message below it). Asked again at the next
  // frame: the playback link makes the instance in its own listener of the same edit, maybe after this view's.
  void refreshProblem() {
    if (!plugin_ || panel_ == nullptr) return;
    panel_->setError(ctx_.pluginProblem(id_).text);
    requestFrame();
  }
  void onFrame(double) override {
    if (plugin_ && panel_ != nullptr) panel_->setError(ctx_.pluginProblem(id_).text);
  }

  bool keeps(const doc::Device& d) const override {
    // Its template key (TMM.10-fix1: a native engine's key carries its position, so its face's socket follows it).
    // VP.7: a plugin's exposed params (a knob more or less: a new panel).
    return DeviceChainView::Impl::templateKey(ctx_.deviceLibrary(), d) == key_ && (!plugin_ || exposedOf(ctx_, d) == exposed_);
  }

  panel::BlockFrame* panel() const noexcept override { return panel_; }
  // The device changed in the document (values, settings, activation): the panel shows it.
  void update(const doc::Device& d) override {
    if (!panel_) return;
    panel_->setTitle(d.name.empty() ? title_ : d.name);  // T4.17
    panel_->setActive(d.active);
    panel_->setPresetName(ctx_.library().presetName(d.id));
    refreshProblem();  // VP.4b
    panel_->host().notifyChanged();
  }
  void paramsChanged(const doc::Device&, std::span<const doc::ParamRef>) override {
    if (panel_) panel_->host().notifyChanged();
  }
  float logicalWidth() const override { return panel_ ? panel_->logicalWidth() : 160.0f; }
  float naturalHeight() const override { return panel_ ? panel_->logicalHeight() : 0.0f; }
  // M4 review UI item 3: an open panel fills the Device view's height (its background continues below its controls, as
  // Live's devices do); folded, the title bar only.
  float logicalHeight(float available) const override {
    return panel_ && panel_->folded() ? std::min(available, panel_->logicalHeight()) : available;
  }

  ui::InfoText info() const override {
    return {"Device", "Drag the title bar to move the device in the chain or into a rack's chain. Left / Right select the "
                      "neighbouring device (Shift: add it to the selection), Ctrl+Left / Right move it. Delete removes "
                      "it, 0 turns it on or off, Ctrl+C / Ctrl+V / Ctrl+D copy, paste and duplicate it. Ctrl+click or "
                      "Shift+Right selects several: Ctrl+G groups them into a rack. Right-click for more."};
  }

  void arrange(ui::LayoutPass& pass) override {
    if (panel_) pass.place(*panel_, rect());
  }

  void paint(ui::PaintContext& ctx) override {
    if (panel_ || !ctx.res.theme) return;
    const ui::Theme* t = ctx.res.theme;
    paint::box(ctx.dl, rect(), 0.0f, t->surface.raised, t->surface.divider);
    if (ctx.res.uiFonts)
      paint::text(ctx, ctx.res.uiFonts->small, paint::inset(rect(), ctx.scale.px(6.0f)), missing_, t->text.secondary,
                  ui::TextAlign::Left);
  }

  bool inTitle(ui::Vec2 p) const override { return panel_ ? panel_->titleRect().contains(p) : FrameBase::inTitle(p); }

private:
  std::string key_;  // the template it was built from (Impl::templateKey)
  std::string title_;
  panel::BlockFrame* panel_ = nullptr;
  std::string missing_;
  bool plugin_ = false;  // VP.4b: a plugin device (its instance's problem shown)
  std::vector<uint32_t> exposed_;  // VP.7: the exposed params the panel shows

  static std::vector<uint32_t> exposedOf(const ViewContext& ctx, const doc::Device& d) {
    if (!doc::isPluginDevice(d) || ctx.doc() == nullptr) return {};
    const doc::DeviceLoc loc = ctx.findDevice(d.id);
    return loc.track != nullptr ? doc::exposedPluginParams(*ctx.doc(), *loc.track, d) : std::vector<uint32_t>{};
  }
  void paintOver(ui::PaintContext& ctx) override {
    FrameBase::paintOver(ctx);
    // VP.7: nothing exposed yet: where to start.
    if (plugin_ && exposed_.empty() && panel_ != nullptr && !panel_->folded() && ctx.res.theme && ctx.res.uiFonts) {
      const ui::IRect r = panel_->host().rect();  // the (empty) panel, two columns wide for this line
      paint::text(ctx, ctx.res.uiFonts->small, r, "Add knobs: the sliders above", ctx.res.theme->text.secondary,
                  ui::TextAlign::Center, ctx.scale.px(4.0f), ctx.scale.px(4.0f));
    }
  }
};

// ---- The chain: frames left → right, then the add slot ---------------------------------------------------------

class AddSlot final : public ui::Control {
public:
  explicit AddSlot(DeviceChainView& view) : Control("add"), view_(view) {
    setInfo("Add Device", "Opens the device menu: instruments, audio effects and racks (until the browser arrives). A "
                          "new device goes after the selected one, else at the end of the chain.");
    setCursor(ui::Cursor::Pointer);  // T4.16c: opens a menu
  }
  void setHint(std::string h) {
    if (h == hint_) return;
    hint_ = std::move(h);
    markDirty();
  }
  void paint(ui::PaintContext& ctx) override {
    const ui::Theme* t = ctx.res.theme;
    if (!t) return;
    const ui::IRect r = rect();
    const ui::VisualState vs = visualState();
    paint::box(ctx.dl, r, ctx.scale.exact(3.0f), vs.hover ? t->surface.raised : t->surface.sunken, t->surface.divider);
    if (!ctx.res.uiFonts) return;
    const int32_t plus = ctx.scale.px(24.0f);
    const ui::IRect top{r.x, r.y + r.h / 2 - plus, r.w, plus};
    paint::text(ctx, ctx.res.uiFonts->title, top, "+", t->text.secondary, ui::TextAlign::Center);
    const ui::IRect below{r.x, r.y + r.h / 2, r.w, ctx.scale.px(18.0f)};
    paint::text(ctx, ctx.res.uiFonts->small, below, hint_, t->text.secondary, ui::TextAlign::Center,
                ctx.scale.px(4.0f), ctx.scale.px(4.0f));
  }
  bool onPointer(const ui::PointerEvent& e) override {
    if (e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left) {
      setPressed(true);
      return true;
    }
    if (e.type == ui::PointerType::Up && e.button == ui::PointerButton::Left) {
      setPressed(false);
      if (rect().contains(e.pos)) ui::openContextMenu(*this, {static_cast<float>(rect().x), static_cast<float>(rect().bottom())},
                                                      view_.deviceMenu());
      return true;
    }
    return false;
  }

private:
  DeviceChainView& view_;
  std::string hint_ = "Add Device";
};

class ChainContent final : public ui::Widget {
public:
  explicit ChainContent(DeviceChainView::Impl& impl) : Widget("chain"), impl_(impl) { setLayout(ui::LayoutKind::Custom); }

  // Device px the chain needs (frames, gaps, the add slot).
  int32_t totalWidthPx(float scale, float hLogical) const {
    float x = kChainPad;
    for (const FrameBase* f : impl_.frames) x += f->logicalWidthFor(hLogical - 2.0f * kChainPad) + kFrameGap;
    x += kAddW + kChainPad;
    return static_cast<int32_t>(std::lround(x * scale));
  }
  // BR.I: every panel at 1:1 — the chain is as tall as its tallest frame (whole device px rounded up), else the view.
  ui::ISize contentExtent(ui::ISize viewport) const override {
    const float s = tree() ? tree()->scale() : 1.0f;
    const int32_t h = std::max(viewport.h, static_cast<int32_t>(std::ceil(impl_.view.neededChainHeight() * s - 1e-3f)));
    return {std::max(viewport.w, totalWidthPx(s, static_cast<float>(h) / s)), h};
  }
  void arrange(ui::LayoutPass& pass) override {
    const ui::IRect r = rect();
    const float hLogical = static_cast<float>(r.h) / pass.scale();
    const int32_t pad = pass.px(kChainPad), gap = pass.px(kFrameGap);
    int32_t x = r.x + pad;
    const int32_t h = std::max(0, r.h - 2 * pad);
    for (FrameBase* f : impl_.frames) {
      const int32_t w = pass.px(f->logicalWidthFor(hLogical - 2.0f * kChainPad));
      pass.place(*f, {x, r.y + pad, w, std::min(h, pass.px(f->logicalHeight(hLogical - 2.0f * kChainPad)))});
      x += w + gap;
    }
    if (impl_.view.addSlot()) pass.place(*impl_.view.addSlot(), {x, r.y + pad, pass.px(kAddW), h});
    // BR.I: the height the chain needs changed (a device added, folded, another track): the auto height follows (right
    // after this layout pass).
    if (impl_.view.neededChainHeight() != impl_.fitNeed) impl_.fitPending = true;
    if (impl_.mapOverlay != nullptr) pass.place(*impl_.mapOverlay, r);  // T4.8: over everything while it is shown
    if (impl_.midiOverlay != nullptr) pass.place(*impl_.midiOverlay, r);  // VP.9
    if (impl_.frozenVeil != nullptr) pass.place(*impl_.frozenVeil, r);  // FZ.3: over the map overlay too
  }
  void paintOver(ui::PaintContext& ctx) override {
    const DropTarget& d = impl_.drop;
    if (d.kind == DropTarget::Kind::None || d.refused != nullptr || !ctx.res.theme) return;
    // The drop marker: a 2-px accent line in the gap where the dragged device lands, or an outlined chain row.
    if (d.row) paint::box(ctx.dl, d.marker, 0.0f, 0, ctx.res.theme->accent.primary);
    else ctx.dl.addRectFilled(d.marker.toRect(), ctx.res.theme->accent.primary);
  }

private:
  DeviceChainView::Impl& impl_;
};

}  // namespace

// ---- FrozenVeil (FZ.3) --------------------------------------------------------------------------------------------

FrozenVeil::FrozenVeil(DeviceChainView::Impl& impl, bool rack)
    : Widget(rack ? "frozen-veil-rack" : "frozen-veil"), impl_(impl), rack_(rack) {
  setHittable(true);
}

void FrozenVeil::set(doc::TrackId track, std::vector<doc::DeviceId> kept, uint32_t keptFree) {
  std::sort(kept.begin(), kept.end());
  if (track == track_ && kept == kept_ && keptFree == keptFree_) return;
  track_ = track;
  kept_ = std::move(kept);
  keptFree_ = keptFree;
  markDirty();
}

bool FrozenVeil::kept(doc::DeviceId d) const noexcept { return std::binary_search(kept_.begin(), kept_.end(), d); }

void FrozenVeil::paint(ui::PaintContext& ctx) {
  const ui::Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  ui::DrawList& dl = ctx.dl;
  const ui::Rgba grey = ui::withAlpha(th->surface.background, 150), frost = ui::withAlpha(th->track.frozen, 40);
  const float edge = static_cast<float>(std::max(1, ctx.scale.px(2.0f)));
  auto veil = [&](const ui::IRect& r, bool running) {
    const ui::IRect v = ui::intersect(r, rect());
    if (v.empty()) return;
    const ui::Rect f = v.toRect();
    if (!running) dl.addRectFilled(f, grey);
    dl.addRectFilled(f, frost);
    dl.addRectFilled({f.x0, f.y0, f.x1, std::min(f.y1, f.y0 + edge)}, th->track.frozen);
  };
  // A kept block's mark: a "running" pill at its title's right end.
  auto runningMark = [&](const ui::IRect& r) {
    if (ctx.res.uiFonts == nullptr || ctx.res.text == nullptr) return;
    const ui::FontId font = ctx.res.uiFonts->small;
    constexpr std::string_view kText = "running";
    const int32_t pad = ctx.scale.px(5.0f), h = ctx.scale.px(14.0f);
    const int32_t w = ctx.res.text->shape(font, kText).advance + 2 * pad;
    const ui::IRect pill{r.right() - w - ctx.scale.px(4.0f), r.y + ctx.scale.px(3.0f), w, h};
    if (pill.x < r.x) return;
    dl.addRoundedRectFilled(pill.toRect(), 0.5f * static_cast<float>(h), th->track.frozen);
    paint::text(ctx, font, pill, kText, th->surface.background, ui::TextAlign::Center);
  };
  const auto snow = [&](const ui::IRect& r) {  // the snowflake at a veiled area's bottom-left corner
    const float rad = static_cast<float>(ctx.scale.px(5.0f));
    paint::snowflake(dl, {static_cast<float>(r.x) + rad + static_cast<float>(ctx.scale.px(4.0f)),
                          static_cast<float>(r.bottom()) - rad - static_cast<float>(ctx.scale.px(4.0f))},
                     rad, std::max(1.0f, static_cast<float>(ctx.scale.px(1.0f))), th->track.frozen);
  };
  if (rack_) {
    veil(rect(), false);
    snow(rect());
    if (ctx.res.uiFonts != nullptr) {
      std::string caption(doc::kFrozenRefusal);
      if (keptFree_ > 0)
        caption += "  \xC2\xB7  " + std::to_string(keptFree_) + (keptFree_ == 1 ? " block keeps running" : " blocks keep running");
      const ui::IRect cap{rect().x + ctx.scale.px(22.0f), rect().bottom() - ctx.scale.px(18.0f), std::max(0, rect().w - ctx.scale.px(26.0f)),
                          ctx.scale.px(16.0f)};
      paint::text(ctx, ctx.res.uiFonts->small, cap, caption, th->track.frozen, ui::TextAlign::Left);
    }
    return;
  }
  for (const FrameBase* f : impl_.frames) {
    const bool running = kept(f->id());
    veil(f->rect(), running);
    if (running) runningMark(f->rect());
    else snow(f->rect());
  }
  // Kept blocks inside a rack's or a group's frame: their own mark.
  for (const auto& [id, f] : impl_.all)
    if (impl_.frameIndex(doc::DeviceId{id}) < 0 && kept(doc::DeviceId{id})) runningMark(f->rect());
  if (const ui::Widget* add = impl_.view.addSlot(); add != nullptr && add->visible()) veil(add->rect(), false);
}

bool FrozenVeil::onPointer(const ui::PointerEvent& e) {
  if (e.type == ui::PointerType::Wheel) return false;  // the chain (or the rack's canvas) scrolls
  if (e.type == ui::PointerType::Down) {
    if (ui::UiTree* t = tree()) t->setFocus(&impl_.view);
    impl_.ctx().refuseFrozen(track_);
  }
  return true;
}

std::string_view FrozenVeil::tooltip() const {
  return "Frozen: this track plays its render. Unfreeze it to edit (the status line's Unfreeze, or the track menu).";
}

ui::InfoText FrozenVeil::info() const {
  return {"Frozen Track", "The track plays a render of its blocks: they are not edited here. Blocks marked \"running\" "
                          "still play (their output reaches another track). Unfreeze Track (track menu) to edit."};
}

// ---- FrameBase ---------------------------------------------------------------------------------------------------

static ui::IRect editorButtonRect(const FrameBase& f, const ViewContext& ctx, doc::DeviceId id);  // VP.6 (below)
static ui::IRect exposeButtonRect(const FrameBase& f, const ViewContext& ctx, doc::DeviceId id);  // VP.7 (below)

bool FrameBase::inTitle(ui::Vec2 p) const {
  const ui::IRect r = rect();
  const int32_t th = tree() ? tree()->uiScale().px(kTitleH) : 20;
  return rect().contains(p) && p.y < static_cast<float>(r.y + th);
}

void FrameBase::setSelected(bool s) {
  if (selected_ == s) return;
  selected_ = s;
  markDirty();
}

void FrameBase::paintOver(ui::PaintContext& ctx) {
  if (!ctx.res.theme) return;
  // T4.18: an automated param's control carries Live's LED in its corner (grey while overridden by hand). GU.13: on any of
  // the frame's panels (a leaf's, a group's: a member's control).
  if (!automated_.empty()) {
    const auto& at = ctx.res.theme->automation;
    const float size = static_cast<float>(std::max(2, ctx.scale.px(4.0f)));
    const std::vector<std::optional<ui::IRect>> rects = automatedRects();
    for (size_t i = 0; i < automated_.size(); ++i) {
      const Mark& mk = automated_[i];
      const std::optional<ui::IRect>& cr = rects[i];
      if (!cr) continue;
      const ui::IRect r = ui::intersect(*cr, rect());
      if (r.w < 2 * static_cast<int32_t>(size) || r.h < 2 * static_cast<int32_t>(size)) continue;
      // Left of the control (clear of its centred label) where the frame has room, else inside its corner.
      const int32_t outside = r.x - static_cast<int32_t>(size) - 1;
      const float x = static_cast<float>(outside >= rect().x + 1 ? outside : r.x + 1), y = static_cast<float>(r.y + 1);
      ctx.dl.addRectFilled({x, y, x + size, y + size}, mk.overridden ? at.ledOverridden : at.led);
    }
  }
  if (const ui::IRect eb = editorButtonRect(*this, ctx_, id_); eb.w > 0) {  // VP.6: the editor button (lit when open)
    const ui::Theme* th = ctx.res.theme;
    const doc::PluginEditorMode m = ctx_.store().view().editorMode(id_.value);
    const bool on = m != doc::PluginEditorMode::Off;
    paint::box(ctx.dl, eb, ctx.scale.exact(2.0f), on ? th->device.activatorOn : th->surface.sunken, th->device.border);
    // VP.13b (L23): a glyph, not letters — a small window (its title bar filled); in Window mode with the pop-out arrow.
    const ui::Rgba ink = on ? th->text.onAccent : th->text.secondary;
    const float u = ctx.scale.factor, lw = std::max(1.0f, u);
    const float cx = static_cast<float>(eb.x) + 0.5f * static_cast<float>(eb.w), cy = static_cast<float>(eb.y) + 0.5f * static_cast<float>(eb.h);
    const bool win = m == doc::PluginEditorMode::Window;
    const ui::Rect w{std::round(cx - (win ? 6.0f : 5.0f) * u), std::round(cy - 4.0f * u), std::round(cx + (win ? 3.0f : 5.0f) * u),
                     std::round(cy + 4.0f * u)};
    ctx.dl.addRectStroke(w, ink, lw);
    ctx.dl.addRectFilled({w.x0, w.y0, w.x1, w.y0 + std::round(2.0f * u)}, ink);
    if (win) {  // ↗ out of the window's corner
      const float ax = std::round(cx + 6.0f * u), ay = std::round(cy - 5.0f * u);
      ctx.dl.addHLine(ax - 3.0f * u, ax, ay, ink, lw);
      ctx.dl.addVLine(ax, ay, ay + 3.0f * u, ink, lw);
      for (int i = 0; i < 4; ++i)  // the diagonal, as short steps
        ctx.dl.addRectFilled({ax - (1.0f + float(i)) * 1.25f * u, ay + float(i) * 1.25f * u, ax - float(i) * 1.25f * u,
                              ay + (1.0f + float(i)) * 1.25f * u}, ink);
    }
  }
  if (const ui::IRect xb = exposeButtonRect(*this, ctx_, id_); xb.w > 0) {  // VP.7: the exposed-params picker
    const ui::Theme* th = ctx.res.theme;
    paint::box(ctx.dl, xb, ctx.scale.exact(2.0f), th->surface.sunken, th->device.border);
    // VP.13b (L22b): a sliders glyph (which params the panel shows), not "+" (which read as "add a device").
    const float u = ctx.scale.factor, lw = std::max(1.0f, u);
    const float cx = static_cast<float>(xb.x) + 0.5f * static_cast<float>(xb.w), cy = static_cast<float>(xb.y) + 0.5f * static_cast<float>(xb.h);
    const float knob[3] = {-2.0f, 2.0f, -0.5f};
    for (int i = 0; i < 3; ++i) {
      const float y = std::round(cy + (static_cast<float>(i) - 1.0f) * 3.0f * u);
      ctx.dl.addHLine(cx - 5.0f * u, cx + 5.0f * u, y, th->text.secondary, lw);
      const float kx = std::round(cx + knob[i] * u);
      ctx.dl.addRectFilled({kx - 1.0f * u, y - 1.5f * u, kx + 1.0f * u, y + 1.5f * u}, th->text.primary);
    }
  }
  if (!selected_) return;
  // The selected device: an outline in the focus colour (Live highlights the selected device).
  paint::box(ctx.dl, rect(), 0.0f, 0, ctx.res.theme->accent.focus);
}

void FrameBase::hosts(std::vector<panel::PanelHost*>& out) const {
  if (panel::BlockFrame* b = panel(); b != nullptr && !b->folded()) out.push_back(&b->host());
}

std::optional<std::pair<doc::DeviceId, std::string>> FrameBase::controlAt(ui::Vec2 p) const {
  std::vector<panel::PanelHost*> hs;
  hosts(hs);
  for (const panel::PanelHost* h : hs)
    if (const doc::Binding* b = h->controlAt(p); b != nullptr && b->meta.empty()) return std::make_pair(b->device, b->name);
  return std::nullopt;
}

std::vector<std::optional<ui::IRect>> FrameBase::automatedRects() const {
  std::vector<doc::Binding> want;
  want.reserve(automated_.size());
  for (const Mark& mk : automated_) want.push_back(doc::controlBinding(mk.device, mk.param));
  std::vector<std::optional<ui::IRect>> out(want.size());
  std::vector<panel::PanelHost*> hs;
  hosts(hs);
  for (const panel::PanelHost* h : hs)
    h->visitControls([&](const doc::Binding& b, const ui::IRect& r) {
      for (size_t i = 0; i < want.size(); ++i)
        if (!out[i] && want[i] == b) out[i] = r;
    });
  return out;
}

void FrameBase::setAutomated(std::vector<Mark> marks) {
  if (marks == automated_) return;
  automated_ = std::move(marks);
  markDirty();
}

void device_chain::forEachPanelControl(const FrameBase& f, const std::function<bool(const PanelControl&)>& fn) {
  std::vector<panel::PanelHost*> hs;
  f.hosts(hs);
  for (panel::PanelHost* h : hs) {
    bool stop = false;
    h->visitControls([&](const doc::Binding& b, const ui::IRect& r) {
      if (stop || !b.meta.empty()) return;
      stop = fn(PanelControl{b.device, b.name, r, h, &b});
    });
    if (stop) return;
  }
}

ui::Cursor FrameBase::cursorAt(ui::Vec2 p) const {
  // A reorder drag in progress (this frame holds the pointer): Move, or NotAllowed where nothing would land.
  if (impl_.dragging == id_ && impl_.drag.active && impl_.drag.moved)
    return impl_.drop.kind == DropTarget::Kind::None || impl_.drop.refused != nullptr ? ui::Cursor::NotAllowed : ui::Cursor::Move;
  return inTitle(p) ? ui::Cursor::Move : ui::Cursor::Inherit;
}

// VP.6: a plugin device's editor button in its title bar (left of the preset slot): Off → In Node → Window → Off.
static ui::IRect editorButtonRect(const FrameBase& f, const ViewContext& ctx, doc::DeviceId id) {
  panel::BlockFrame* b = f.panel();
  if (b == nullptr || ctx.pluginEditors() == nullptr) return {};
  const doc::Device* d = ctx.doc() != nullptr ? ctx.findDevice(id).device : nullptr;
  if (d == nullptr || !doc::isPluginDevice(*d)) return {};
  const ui::IRect t = b->titleRect(), p = b->presetSlotRect();
  const float us = f.tree() ? f.tree()->scale() : 1.0f;
  const int32_t w = static_cast<int32_t>(std::lround(22.0f * us)), h = static_cast<int32_t>(std::lround(14.0f * us));
  const int32_t right = (p.w > 0 ? p.x : t.right()) - static_cast<int32_t>(std::lround(4.0f * us));
  if (right - w < t.x + static_cast<int32_t>(std::lround(48.0f * us))) return {};
  return {right - w, t.y + (t.h - h) / 2, w, h};
}

// VP.7: a plugin device's "+" (left of the editor button, else of the preset slot): opens the exposed-params picker.
static ui::IRect exposeButtonRect(const FrameBase& f, const ViewContext& ctx, doc::DeviceId id) {
  panel::BlockFrame* b = f.panel();
  if (b == nullptr || b->folded()) return {};
  const doc::Device* d = ctx.doc() != nullptr ? ctx.findDevice(id).device : nullptr;
  if (d == nullptr || !doc::isPluginDevice(*d) || !d->plugin) return {};
  const ui::IRect t = b->titleRect(), p = b->presetSlotRect(), eb = editorButtonRect(f, ctx, id);
  const float us = f.tree() ? f.tree()->scale() : 1.0f;
  const int32_t w = static_cast<int32_t>(std::lround(18.0f * us)), h = static_cast<int32_t>(std::lround(14.0f * us));
  const int32_t right = (eb.w > 0 ? eb.x : p.w > 0 ? p.x : t.right()) - static_cast<int32_t>(std::lround(4.0f * us));
  if (right - w < t.x + static_cast<int32_t>(std::lround(48.0f * us))) return {};
  return {right - w, t.y + (t.h - h) / 2, w, h};
}

ui::IRect FrameBase::exposeButton() const { return exposeButtonRect(*this, ctx_, id_); }

bool FrameBase::onPointer(const ui::PointerEvent& e) {
  DeviceChainView& view = impl_.view;
  if (e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left)
    if (const ui::IRect xb = exposeButtonRect(*this, ctx_, id_); xb.w > 0 && xb.contains(e.pos)) {  // VP.7
      (void)openPluginParamPicker(*this, xb, ctx_, id_);
      return true;
    }
  if (e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left)
    if (const ui::IRect eb = editorButtonRect(*this, ctx_, id_); eb.w > 0 && eb.contains(e.pos)) {
      if (PluginEditors* pe = ctx_.pluginEditors(); pe != nullptr && pe->hasEditor(id_))
        pe->setMode(id_, nextEditorMode(ctx_.store().view().editorMode(id_.value)));
      markDirty();
      return true;
    }
  if (e.type == ui::PointerType::Down) {
    if (tree()) tree()->setFocus(&view);
    if (e.button == ui::PointerButton::Right) {
      if (std::find(view.selection().begin(), view.selection().end(), id_) == view.selection().end()) {
        const doc::DeviceId one[1] = {id_};
        view.select(one);
      }
      DeviceChainView* v = &view;
      const doc::DeviceLoc loc = ctx_.findDevice(id_);
      const bool on = loc.device != nullptr && loc.device->active;
      std::vector<ui::MenuItem> items;
      // T4.4-fix1 (SPEC §15 2026-10-26): the circuit editor on this device; a user device back to the stock patch.
      // T4.8: a rack opens its lowered subcircuit (read-only) instead.
      const doc::DeviceId id = id_;
      contextItems(e.pos, items);  // T4.16c (a macro's Rename Macro first)
      // T4.18: over a control (a knob, a box, a toggle, a macro; GU.13: on any of the frame's panels — a leaf's, a
      // group's member, a rack's macro block): its automation lane in the arrangement. A macro-mapped param plays its
      // macro: no lane of its own unless it already has one (the arrangement's chooser).
      if (const std::optional<std::pair<doc::DeviceId, std::string>> ctl = controlAt(e.pos)) {
        const doc::DeviceId cd = ctl->first;
        const std::string param = ctl->second;
        const doc::DeviceLoc cl = ctx_.findDevice(cd);
        appendControlDepthItems(items, ctx_, cd, param);  // MD.5: its Depth cables' items (a submenu per cable)
        bool any = false;
        if (cl.track != nullptr && (!macroMappingOf(*ctx_.doc(), cd, param) ||
                                    findAutomationLane(*ctx_.doc(), doc::ParamRef::device(cd, param)).lane != nullptr)) {
          ViewContext* c = &ctx_;
          const doc::TrackId t = cl.track->id;
          items.push_back(ui::MenuItem::item("Show Automation", [c, t, cd, param] {
            c->showAutomation(t, doc::ParamRef::device(cd, param));
          }));
          any = true;
        }
        const size_t before = items.size();
        appendMidiLearnItems(items, ctx_, doc::ParamRef::device(cd, param), param);  // MM.1
        any |= items.size() != before;
        if (std::optional<ui::MenuItem> curve = knobCurveMenu(ctx_, cd, param)) {  // TX.knob-curves (a mapped knob too)
          items.push_back(std::move(*curve));
          any = true;
        }
        if (any) items.push_back(ui::MenuItem::sep());
      }
      // T5.x-circuit-chain: Open in Circuit View shows the whole track's chain as one circuit focused on this device.
      items.push_back(ui::MenuItem::item("Open in Circuit View", [v, id] { v->openInCircuitView(id); }));
      // TX.all-free: off the main path (its neighbours joined; it keeps its other cables: the free rack shows it).
      if (loc.device != nullptr && !isRack() && !chainPlaceOf(*ctx_.doc(), id).inChain())
        items.push_back(ui::MenuItem::item("Take Off Path", [v, id] { (void)v->takeIntoRack(id); }));
      // T5.11: the user library.
      items.push_back(ui::MenuItem::sep());
      appendPresetItems(items, ctx_, id);
      items.push_back(ui::MenuItem::sep());
      // AP.7: a note device (the Arpeggiator): its notes into the track's clips, the device off (one undo step).
      if (loc.device != nullptr && loc.track != nullptr && doc::isNoteDevice(*loc.device) && loc.device->active) {
        ViewContext* c = &ctx_;
        const doc::TrackId t = loc.track->id;
        items.push_back(ui::MenuItem::item("Flatten to Clip", [c, t] { (void)flattenTrackNoteDevices(*c, t); }));
      }
      // VP.6: a plugin's editor — off, in its own window, or projected into its block in the circuit.
      if (loc.device != nullptr && doc::isPluginDevice(*loc.device)) items.push_back(pluginEditorMenu(ctx_, id));
      if (std::optional<ui::MenuItem> merge = mergeEqItem(ctx_, id, [im = &impl_](const doc::ops::EditResult& e) { (void)im->run(e, true); })) items.push_back(std::move(*merge));  // VS.46
      // RD.1: a module's values back to a freshly placed one's (ops::resetModule; absent where no definition holds it).
      if (loc.device != nullptr && doc::ops::canResetModule(*ctx_.doc(), id)) {
        DeviceChainView::Impl* im = &impl_;
        ViewContext* c = &ctx_;
        items.push_back(ui::MenuItem::item("Reset to Default", [im, c, id] {
          (void)im->run(doc::ops::resetModule(*c->doc(), c->store().ids(), id), false);
        }));
      }
      // VS.45: the bands of the selected EQs folded away, or shown.
      if (std::optional<ui::MenuItem> strip = foldItemsItem(ctx_, {view.selection().begin(), view.selection().end()},
                                                            [im = &impl_](const doc::ops::EditResult& r) { (void)im->run(r, false); }))
        items.push_back(std::move(*strip));
      items.push_back(ui::MenuItem::item(on ? "Deactivate" : "Activate", [v] { v->toggleSelectedActive(); }, "0"));
      items.push_back(ui::MenuItem::sep());
      items.push_back(ui::MenuItem::item("Cut", [v] { v->cutSelected(); }, "Ctrl+X"));
      items.push_back(ui::MenuItem::item("Copy", [v] { v->copySelected(); }, "Ctrl+C"));
      items.push_back(ui::MenuItem::item("Paste", [v] { v->paste(); }, "Ctrl+V"));
      items.push_back(ui::MenuItem::item("Duplicate", [v] { v->duplicateSelected(); }, "Ctrl+D"));
      items.push_back(ui::MenuItem::item("Delete", [v] { v->deleteSelected(); }, "Delete"));
      items.push_back(ui::MenuItem::sep());
      items.push_back(ui::MenuItem::item("Rename", [v] { v->renameSelected(); }, "Ctrl+R"));  // T4.17
      items.push_back(ui::MenuItem::sep());
      items.push_back(ui::MenuItem::item("Group", [v] { v->groupSelected(); }, "Ctrl+G"));  // T4.8
      if (isRack())
        items.push_back(ui::MenuItem::item("Ungroup", [v] { v->ungroupSelected(); }, "Ctrl+Shift+G"));  // T4.17
      items.push_back(ui::MenuItem::sep());
      items.push_back(ui::MenuItem::sub("Add Device", view.deviceMenu()));
      ui::openContextMenu(*this, e.pos, std::move(items));
      return true;
    }
    if (e.button != ui::PointerButton::Left) return false;
    // A click selects (Ctrl: toggles in the selection); a press on the title bar may start a reorder drag.
    std::vector<doc::DeviceId> sel(view.selection().begin(), view.selection().end());
    const auto it = std::find(sel.begin(), sel.end(), id_);
    if ((e.mods & ui::mod::kCtrl) != 0) {
      if (it != sel.end()) sel.erase(it);
      else sel.push_back(id_);
    } else if (it == sel.end() || !inTitle(e.pos)) {  // (AU.8: on a title of one of several: at the release, if nothing was dragged)
      sel.assign(1, id_);
    }
    view.select(sel);
    if (inTitle(e.pos)) impl_.startDrag(id_, e);
    return true;
  }
  if (impl_.dragging == id_) {
    if (e.type == ui::PointerType::Move && impl_.drag.active) {
      impl_.moveDrag(e);
      return true;
    }
    if (e.type == ui::PointerType::Up) {
      impl_.endDrag(true);
      return true;
    }
  }
  return e.type == ui::PointerType::Up;
}

bool FrameBase::onKey(const ui::KeyEvent& e) {
  if (e.down && e.key == ui::key::kEscape && impl_.dragging == id_ && impl_.drag.active) {
    impl_.endDrag(false);
    return true;
  }
  return Widget::onKey(e);
}

void FrameBase::onCaptureLost() {
  if (impl_.dragging == id_ && impl_.drag.active) impl_.endDrag(false);
}

void FrameBase::onInteractionCancelled() {
  if (impl_.dragging == id_ && impl_.drag.active) impl_.endDrag(false);
}

std::vector<doc::DevicePtr> device_chain::shownDevices(const std::vector<doc::DevicePtr>& list) { return list; }

std::vector<doc::DevicePtr> device_chain::pathDevices(const doc::Project& p, const doc::Track& t, const doc::MainPath& path) {
  std::vector<doc::DevicePtr> out = doc::flowOrder(t, path);
  out.resize(path.blocks.size());
  // TX.all-free: a meta block's kind means nothing on a track (model.h); its form — and so its face's socket — is what
  // reaches its main input along the path (meta.h trackStages: the note source makes it play the notes). The frame is
  // made from a copy of the block with that kind (the template key carries it), the document keeps the block as it is.
  bool meta = false;
  for (const doc::DevicePtr& d : out) meta = meta || doc::isMetaDevice(*d);
  if (!meta) return out;
  for (const doc::ChainStage& st : doc::trackStages(p, t)) {
    if (st.offPath || !doc::isMetaDevice(*st.device)) continue;
    const doc::DeviceKind k = st.in == doc::ChainSignal::Notes ? doc::DeviceKind::Instrument : doc::DeviceKind::AudioEffect;
    if (st.device->kind == k) continue;
    for (doc::DevicePtr& d : out)
      if (d.get() == st.device) {
        auto copy = std::make_shared<doc::Device>(*d);
        copy->kind = k;
        d = std::move(copy);
      }
  }
  return out;
}

std::unique_ptr<FrameBase> device_chain::makeFrame(DeviceChainView::Impl& impl, ViewContext& ctx, const doc::Device& d) {
  // GU.9: a chain of a rack (a set of parallel groups) stands for the rack: its frame.
  if (doc::isGroupDevice(d))
    if (ctx.rackOfChain(d.id) != nullptr) return makeRackFrame(impl, ctx, d);
  if (doc::isGroupDevice(d)) return makeGroupFrame(impl, ctx, d);  // TX.groups
  return std::make_unique<DeviceFrame>(impl, ctx, d, impl.templateFor(d),
                                       DeviceChainView::Impl::templateKey(ctx.deviceLibrary(), d));
}

// ---- DeviceChainView -------------------------------------------------------------------------------------------

DeviceChainView::DeviceChainView(ViewContext& ctx) : Widget("chain-view"), ctx_(ctx), impl_(std::make_unique<Impl>(*this)) {
  setLayout(ui::LayoutKind::Column);
  setFocusable(true);
  setKeyScope(ctx.scope("devices"));
  impl_->freeRack = &add<FreeRackPanel>(*impl_, ctx);  // TX.free-rack: over the chain
  // BR.I: the chain scrolls both ways (panels at 1:1); its vertical bar at the right edge (unnamed row: not in paths).
  auto& row = add<ui::Widget>();
  row.setLayout(ui::LayoutKind::Row);
  row.setGap(0);
  auto& scroll = row.add<ui::ScrollView>("scroll", true, true);
  impl_->scroll = &scroll;
  auto& content = scroll.add<ChainContent>(*impl_);
  impl_->content = &content;
  addSlot_ = &content.add<AddSlot>(*this);
  auto& vbar = row.add<ui::Scrollbar>("vscroll", scroll, ui::Scrollbar::Axis::Vertical);
  vbar.setWidth(ui::Length::fixed(10.0f));
  auto& bar = add<ui::Scrollbar>("hscroll", scroll, ui::Scrollbar::Axis::Horizontal);
  bar.setHeight(ui::Length::fixed(10.0f));
  sub_ = ctx.subscribe([this](const doc::StoreEvent& e) { onStore(e); });
  if (ctx.midiMapMode()) impl_->syncMidiMap();  // VP.9: opened while MIDI Map mode is on
  observer_ = ctx.observe([this](uint32_t bits) {
    if (bits & view_change::kDevices) {
      impl_->templates.clear();  // another library: other signatures
      impl_->sigs.clear();
      sync(true);
    }
    else if (bits & (view_change::kSelection | view_change::kDetailClip)) follow();
    if (bits & view_change::kLibrary)  // T5.11: preset names in the title bars
      for (auto& [id, f] : impl_->all)
        if (panel::BlockFrame* panel = f->panel(); panel != nullptr && !f->isRack())
          panel->setPresetName(ctx_.library().presetName(doc::DeviceId{id}));
    if (bits & view_change::kMidiMap) impl_->syncMidiMap();  // VP.9
    if (bits & view_change::kModulation) refreshRings();
    if (bits & view_change::kWaveforms) markDirty();  // WF.1: a panel that draws a sample (a Sampler): its waveform arrived
    if (bits & view_change::kAnalysis)  // TX.spectrum: a device's analysis tap appeared: its displays and face look again
      wakeFaces();
    if (bits & view_change::kSignal) {  // KB.3: the engine is active again: the panels and the modulation rings poll
      wakeFaces();
      if (!ringsPolling()) pollRings();
    }
    if (bits & (view_change::kResponses | view_change::kLaneTab | view_change::kModFocus)) {  // EQ.4b: a new structure's
      // compile arrived: the response displays draw it; FD.10: a lane tab was selected: the panels show that lane;
      // MD.1: the modulation focus moved: the knobs' depth arcs
      std::vector<panel::PanelHost*> hs;
      for (const auto& [id, f] : impl_->all) f->hosts(hs);
      for (panel::PanelHost* h : hs) h->notifyChanged();
    }
    if (bits & view_change::kLayout) requestFit(true);  // BR.I: the Device view may have been opened
    if (bits & view_change::kPanelFolds) {  // AP.6: a panel's section folded: its frame takes the panel's new height
      std::vector<panel::PanelHost*> hs;
      for (const auto& [id, f] : impl_->all) f->hosts(hs);
      for (panel::PanelHost* h : hs)
        if (panel::GroupPanelFace* g = h->panelFace()) (void)g->sync();
      impl_->content->invalidateLayout();
      requestFit(false);  // the view follows the tallest panel (unless its height was set by hand)
    }
    if (bits & view_change::kAutomation) refreshAutomation();  // T4.18: overridden / re-enabled
    else if ((bits & view_change::kTransport) && (!impl_->autoShown.empty() || impl_->chainAuto)) applyAutomation();
    if (bits & view_change::kTransport) {  // DT.1: tempo sliders follow the playhead's tempo while it plays
      std::vector<panel::PanelHost*> hs;
      for (const auto& [id, f] : impl_->all) f->hosts(hs);
      for (panel::PanelHost* h : hs) h->transportChanged();
    }
  });
  sync(true);
}

DeviceChainView::~DeviceChainView() {
  if (impl_->fitTree != nullptr) impl_->fitTree->removeObserver(&impl_->fitObserver);
  impl_->retiredFrames.clear();  // before the rest of Impl (templates, maps) a frame may still reach
  for (std::string_view id : ViewContext::kDeviceChainActions) ctx_.clearViewAction(id);
  ctx_.setFreeBlockShower({});
}

doc::TrackId DeviceChainView::wantedTrack() const {
  const doc::Project& p = *ctx_.doc();
  if (ctx_.selectedTrack().valid() && doc::findTrackPtr(p, ctx_.selectedTrack())) return ctx_.selectedTrack();
  if (ctx_.detailClip().track.valid() && doc::findTrackPtr(p, ctx_.detailClip().track)) return ctx_.detailClip().track;
  return {};
}

void DeviceChainView::follow() {
  if (wantedTrack() != track_) sync(false);
}

void DeviceChainView::rebuild() {
  if (impl_->freeRack != nullptr) {  // TX.free-rack: the rack's faces read the same voice taps as the chain's
    impl_->freeRack->view().faceVoices = faceVoices;
    impl_->freeRack->view().rebindFaces();
  }
  sync(true);
}

void DeviceChainView::sync(bool force) {
  Impl& m = *impl_;
  const doc::TrackId want = wantedTrack();
  const doc::Track* t = want.valid() ? doc::findTrackPtr(*ctx_.doc(), want) : nullptr;
  // TX.all-free: the list is the track's main path (a group's members are inside its panel; blocks off the path are in
  // the free rack).
  doc::MainPath path = t != nullptr ? doc::mainPath(*ctx_.doc(), *t) : doc::MainPath{};
  const std::vector<doc::DevicePtr> chain = t != nullptr ? pathDevices(*ctx_.doc(), *t, path) : std::vector<doc::DevicePtr>{};
  bool sameIds = !force && want == track_ && chain.size() == m.shown.size();
  for (size_t i = 0; sameIds && i < chain.size(); ++i)
    sameIds = chain[i]->id == m.shown[i]->id && m.frames[i]->keeps(*chain[i]);
  if (sameIds) {
    for (size_t i = 0; i < chain.size(); ++i)
      if (chain[i] != m.shown[i] || m.frames[i]->derived()) m.frames[i]->update(*chain[i]);
  } else {
    if (m.drag.active) m.endDrag(false);
    for (FrameBase* f : m.frames) m.retiredFrames.push_back(m.content->removeChild(*f));  // H1: not destroyed here
    m.frames.clear();
    if (!m.retiredFrames.empty()) requestFrame();
    for (const doc::DevicePtr& d : chain) {
      auto f = makeFrame(m, ctx_, *d);
      FrameBase* raw = f.get();
      m.content->addChild(std::move(f));  // placed by ChainContent::arrange, left of the add slot
      m.frames.push_back(raw);
    }
    if (want != track_) m.scroll->scrollTo(0, 0);
    markDirty();
  }
  m.content->invalidateLayout();
  m.content->invalidateArrange();
  if (m.mapOverlay != nullptr) {  // keep the overlay the last child (on top of every frame)
    std::unique_ptr<ui::Widget> o = m.content->removeChild(*m.mapOverlay);
    m.mapOverlay = &m.content->addChild(std::move(o));
  }
  if (m.midiOverlay != nullptr) {  // VP.9: likewise, over the macro map overlay
    std::unique_ptr<ui::Widget> o = m.content->removeChild(*m.midiOverlay);
    m.midiOverlay = &m.content->addChild(std::move(o));
  }
  // FZ.3: a frozen track's blocks under the veil (the last child: over the map overlay too); its kept blocks marked.
  const bool frozen = t != nullptr && t->frozen;
  const std::vector<doc::DeviceId> kept = frozen ? doc::frozenKeep(*ctx_.doc(), *t).blocks : std::vector<doc::DeviceId>{};
  if (frozen) {
    if (m.frozenVeil == nullptr) {
      m.frozenVeil = &m.content->add<FrozenVeil>(m, false);
    } else {  // keep it the last child
      std::unique_ptr<ui::Widget> o = m.content->removeChild(*m.frozenVeil);
      m.frozenVeil = static_cast<FrozenVeil*>(&m.content->addChild(std::move(o)));
    }
    m.frozenVeil->set(want, kept, 0);
  } else if (m.frozenVeil != nullptr) {
    m.retiredFrames.push_back(m.content->removeChild(*m.frozenVeil));  // (a press on it may be dispatching)
    m.frozenVeil = nullptr;
    requestFrame();
  }
  track_ = want;
  m.shown = chain;
  m.shownFrom = ctx_.doc();
  m.mainPath = std::move(path);
  m.rackHeld.clear();  // GU.9: the track-level racks' blocks (inFreeRack)
  if (t != nullptr)
    for (const doc::RackInfo& r : ctx_.racks(t->id)) {
      if (r.parent.valid()) continue;
      for (const doc::RackChain& c : r.chains) m.rackHeld.insert(c.id.value);
      for (const doc::RackMacro& mc : r.macros)
        if (mc.block.valid()) m.rackHeld.insert(mc.block.value);
      if (r.selector.valid()) m.rackHeld.insert(r.selector.value);
    }
  // TX.free-rack: the rack shows the track's free devices (hidden with no track); the frames' ports for the cables.
  if (m.freeRack != nullptr) {
    m.freeRack->setVisible(t != nullptr);
    m.freeRack->follow(want);
    m.freeRack->setFrozen(want, frozen, kept);  // FZ.3
  }
  // The selection keeps only devices shown (any level).
  m.reindex();
  m.refreshPorts();
  std::erase_if(selection_, [&](doc::DeviceId id) { return m.frameOf(id) == nullptr; });
  for (auto& [id, f] : m.all)
    f->setSelected(std::find(selection_.begin(), selection_.end(), doc::DeviceId{id}) != selection_.end());
  if (m.mapRack.valid() && m.frameOf(m.mapRack) == nullptr) m.setMapMode({});
  if (auto* slot = static_cast<AddSlot*>(addSlot_)) {
    slot->setVisible(t != nullptr);
    slot->setHint(t == nullptr ? std::string() : chain.empty() ? "Add Device" : "Add");
  }
  refreshRings();  // T4.7
  refreshAutomation();  // T4.18
}

void DeviceChainView::onStore(const doc::StoreEvent& e) {
  Impl& m = *impl_;
  if (e.kind == doc::StoreEventKind::GestureCommit) return;  // already shown live
  const doc::ChangeSet& c = e.changes;
  // SW.6: clips and notes only (a roll drag frame, a clip trim): no device, wire, mapping or name changed — nothing
  // this view shows (it re-derived the shown chain, racks, ports and rings: ~1 ms per edit at 256 tracks).
  if (e.kind != doc::StoreEventKind::Reset && c.flags == doc::kChangeSequence && wantedTrack() == track_) return;
  // BR.V: track mixer values only (a fader drag: a Param event per frame): no device, panel, port or ring of the chain
  // shows one. It ran the whole sync — the content laid out again, the free rack and the scrollbars repainted.
  if (e.kind != doc::StoreEventKind::Reset && FrameBase::notInDevicePanels(c) && wantedTrack() == track_) return;
  if (m.midiOverlay != nullptr) m.midiOverlay->markDirty();  // VP.9: a mapping changed (its pill)
  // AQ.6: cables' depths (a drag: 60 steps a second) or automation points alone: no block of the chain, no panel, port or
  // free block is another; the rings follow the depths (a rack its macros' ranges), the marks the lanes. The panels
  // compare their own controls (their frames listen themselves). It ran the whole sync.
  const bool depthsOnly = c.flags == doc::kChangeParam && !c.params.empty() &&
                          std::all_of(c.params.begin(), c.params.end(), [](const doc::ParamRef& r) { return r.kind == doc::ParamKind::WireAmount; });
  if (e.kind != doc::StoreEventKind::Reset && (depthsOnly || c.flags == doc::kChangeAutomation) && wantedTrack() == track_) {
    for (size_t i = 0; i < m.frames.size(); ++i)
      if (m.frames[i]->derived()) m.frames[i]->update(*m.shown[i]);
    m.shownFrom = e.after;  // (the same devices)
    if (depthsOnly) refreshRings();
    else refreshAutomation();
    return;
  }
  const bool deviceParamsOnly =
      e.kind != doc::StoreEventKind::Reset && c.paramOnly() && !c.params.empty() &&
      std::all_of(c.params.begin(), c.params.end(), [](const doc::ParamRef& r) { return r.kind == doc::ParamKind::DeviceParam; });
  if (deviceParamsOnly && wantedTrack() == track_) {
    // Only those controls repaint (T4.6's acceptance: a param change damages only its control).
    const doc::Track* t = m.track();
    doc::MainPath path = t != nullptr ? doc::mainPath(*e.after, *t) : doc::MainPath{};
    const std::vector<doc::DevicePtr> now = t != nullptr ? pathDevices(*e.after, *t, path) : std::vector<doc::DevicePtr>{};
    if (t == nullptr || now.size() != m.shown.size()) return sync(false);
    for (size_t i = 0; i < now.size(); ++i) {
      if (now[i] == m.shown[i] && !m.frames[i]->derived()) continue;  // GU.9: a rack's blocks are not its device
      m.frames[i]->paramsChanged(*now[i], c.params);
      m.shown[i] = now[i];
    }
    m.shownFrom = e.after;
    m.mainPath = std::move(path);
    // A modulated knob's ring follows it; T4.8: a macro moves its mapped knobs' rings.
    // (TX.all-free: a main link drives no knob.)
    const doc::WireList& ws = doc::wiresOf(*e.after);
    if (std::any_of(ws.begin(), ws.end(), [](const doc::Wire& w) { return !w.mainLink(); }) ||
        std::any_of(m.all.begin(), m.all.end(), [](const auto& f) { return f.second->isRack(); }))
      applyRings();  // SW.6: a device param edit moves no wire: the targets stay, the positions move
    if (!m.autoShown.empty()) refreshAutomation();  // T4.18: an automated knob shows its envelope, not the new value
    return;
  }
  sync(e.kind == doc::StoreEventKind::Reset);
}

void DeviceChainView::select(std::span<const doc::DeviceId> devices) {
  const size_t before = selection_.size();
  selection_.assign(devices.begin(), devices.end());
  for (auto& [id, f] : impl_->all)
    f->setSelected(std::find(selection_.begin(), selection_.end(), doc::DeviceId{id}) != selection_.end());
  // T4.16c (discoverability): a selection of several devices of one list names what Ctrl+G does with it.
  if (selection_.size() >= 2 && selection_.size() != before) {
    const doc::Project& p = *ctx_.doc();
    const doc::DeviceLoc first = doc::findDevice(p, selection_.front());
    bool oneList = first.device != nullptr;
    for (const doc::DeviceId id : selection_) {
      const doc::DeviceLoc l = doc::findDevice(p, id);
      oneList = oneList && l.device != nullptr && l.track == first.track && l.device->group == first.device->group;
    }
    if (oneList)
      ctx_.setStatus(std::to_string(selection_.size()) + " devices selected: Ctrl+G (or right-click > Group) groups them into a rack");
  }
}

// ---- T4.16c: keyboard navigation (Live's Device view) ------------------------------------------------------------------

std::vector<doc::DeviceId> DeviceChainView::shownOrder() const {
  std::vector<FrameBase*> frames;
  for (FrameBase* f : impl_->frames) f->appendShown(frames);
  std::vector<doc::DeviceId> ids;
  ids.reserve(frames.size());
  for (const FrameBase* f : frames) ids.push_back(f->id());
  return ids;
}

void DeviceChainView::revealDevice(doc::DeviceId device) {
  if (tree() != nullptr) tree()->layoutNow();  // a structural edit re-laid the chain out
  const FrameBase* f = impl_->frameOf(device);
  if (f == nullptr) return;
  const ui::IRect vp = chainViewport(), r = f->rect();
  const int32_t pad = tree() != nullptr ? tree()->uiScale().px(kChainPad) : 4;
  int32_t dx = 0;
  if (r.x < vp.x + pad) dx = r.x - vp.x - pad;
  else if (r.right() > vp.right() - pad) dx = std::min(r.right() - vp.right() + pad, r.x - vp.x - pad);  // its left edge stays
  if (dx != 0) scrollChainBy(dx);
}

bool DeviceChainView::selectNeighbour(int32_t dir, bool extend) {
  const std::vector<doc::DeviceId> order = shownOrder();
  if (order.empty()) return false;
  const doc::DeviceId lead = selection_.empty() ? doc::DeviceId{} : selection_.back();
  if (extend && lead.valid()) {
    // Shift: grow (or shrink back) the selection along the lead device's own list — the devices Ctrl+G can group.
    const doc::DeviceLoc l = ctx_.findDevice(lead);
    if (l.device == nullptr) return false;
    const auto& list = l.list();
    const int64_t at = static_cast<int64_t>(l.index) + dir;
    if (at < 0 || at >= static_cast<int64_t>(list.size())) return true;  // at the list's end: nothing to add
    const doc::DeviceId next = list[static_cast<size_t>(at)]->id;
    std::vector<doc::DeviceId> sel = selection_;
    if (std::find(sel.begin(), sel.end(), next) != sel.end()) {
      sel.pop_back();  // stepping back over the selection: the lead leaves it
      std::erase(sel, next);
      sel.push_back(next);  // … and its neighbour leads
    } else {
      sel.push_back(next);
    }
    select(sel);
    revealDevice(next);
    return true;
  }
  const auto it = lead.valid() ? std::find(order.begin(), order.end(), lead) : order.end();
  size_t to = 0;
  if (it == order.end()) to = dir > 0 ? 0 : order.size() - 1;
  else {
    const auto i = static_cast<int64_t>(it - order.begin()) + dir;
    to = static_cast<size_t>(std::clamp<int64_t>(i, 0, static_cast<int64_t>(order.size()) - 1));
  }
  const doc::DeviceId one[1] = {order[to]};
  select(one);
  revealDevice(order[to]);
  return true;
}

bool DeviceChainView::selectEnd(bool last) {
  // Within the list of the selected device (a rack chain is its own list), else the track's chain.
  const doc::Track* t = impl_->track();
  if (t == nullptr) return false;
  const std::vector<doc::DevicePtr>* list = &impl_->shown;  // TX.all-free: the main path
  if (!selection_.empty())
    if (const ChainPlace at = chainPlaceOf(*ctx_.doc(), selection_.back()); at.inChain()) {
      if (at.list.empty()) return false;
      const doc::DeviceId one[1] = {last ? at.list.back()->id : at.list.front()->id};
      select(one);
      revealDevice(one[0]);
      return true;
    }
  if (list->empty()) return false;
  const doc::DeviceId one[1] = {last ? list->back()->id : list->front()->id};
  select(one);
  revealDevice(one[0]);
  return true;
}

bool DeviceChainView::moveSelected(int32_t dir) {
  if (selection_.size() != 1) {
    if (!selection_.empty()) ctx_.setStatus("Move: select one device (Ctrl+Left / Right move it along its chain)");
    return false;
  }
  const doc::DeviceId id = selection_.front();
  const doc::DeviceLoc l = ctx_.findDevice(id);
  if (l.device == nullptr) return false;
  // A rack chain is a series; the track's list is its main path (TX.all-free: the move rewires either).
  const ChainPlace at0 = chainPlaceOf(*ctx_.doc(), id);
  const std::vector<doc::DevicePtr>& list = at0.inChain() ? at0.list : impl_->shown;
  int64_t at = -1;
  for (size_t i = 0; i < list.size(); ++i)
    if (list[i]->id == id) at = static_cast<int64_t>(i);
  if (at < 0) return false;
  const int64_t to = at + dir;
  if (to < 0 || to >= static_cast<int64_t>(list.size())) return false;
  // An Instrument Rack's chain keeps its instrument first: neither it nor an effect passes it (TMM.10-fix1: a chain meta
  // device first is a stage like any other). TX.all-free: the track's main path has no such rule.
  if (at0.inChain() && at0.rack->instrument && list.front()->kind == doc::DeviceKind::Instrument && !doc::isMetaDevice(*list.front()) &&
      (at == 0 || to == 0)) {
    ctx_.setStatus("The instrument stays first in the chain");
    return false;
  }
  const bool r = at0.inChain()
                     ? impl_->run(doc::ops::moveIntoChain(*ctx_.doc(), ctx_.store().ids(), id, static_cast<uint32_t>(to), at0.chain))
                     : impl_->run(doc::ops::moveOnPath(*ctx_.doc(), ctx_.store().ids(), ctx_.deviceLibrary(), id, track_,
                                                       static_cast<uint32_t>(dir > 0 ? to + 1 : to)));
  if (r) revealDevice(id);
  return r;
}

bool DeviceChainView::showNeighbourChain(int32_t dir) {
  // The selected rack, or the rack whose shown chain holds the selected device: Up / Down step through its chains (Live's
  // chain list); a device inside the old chain hands the selection to the first device of the new one.
  if (selection_.size() != 1) return false;
  const doc::Project& p = *ctx_.doc();
  const doc::DeviceId sel = selection_.front();
  // The rack: the selected rack frame's, else the one whose chain holds the selected device.
  doc::DeviceId frame;
  if (FrameBase* f = impl_->frameOf(sel); f != nullptr && f->isRack()) frame = sel;
  const ChainPlace place = chainPlaceOf(p, sel);
  std::optional<doc::RackInfo> rk = frame.valid() ? doc::rackOf(p, frame) : place.rack;
  if (!rk || rk->chains.empty()) return false;
  if (!frame.valid())
    for (const doc::RackChain& c : rk->chains)
      if (impl_->frameOf(c.id) != nullptr && impl_->frameOf(c.id)->isRack()) frame = c.id;
  if (!frame.valid()) return false;
  const auto& chains = rk->chains;
  const doc::ChainId cur = shownChain(frame);
  int64_t at = 0;
  for (size_t i = 0; i < chains.size(); ++i)
    if (chains[i].id == cur) at = static_cast<int64_t>(i);
  const int64_t to = std::clamp<int64_t>(at + dir, 0, static_cast<int64_t>(chains.size()) - 1);
  if (to == at) return true;
  const doc::RackChain& next = chains[static_cast<size_t>(to)];
  showChain(frame, next.id);
  if (frame != sel) {
    const doc::DeviceId one[1] = {next.devices.empty() ? frame : next.devices.front()->id};
    select(one);
  }
  revealDevice(selection_.front());
  return true;
}

std::vector<ui::MenuItem> DeviceChainView::deviceMenu() {
  const doc::Track* t = impl_->track();
  if (t == nullptr) return impl_->deviceMenu({}, {}, doc::kAppend, false);
  uint32_t index = doc::kAppend;
  index = slotAfterSelection(index);  // TX.all-free: on the main path
  return impl_->deviceMenu(track_, {}, index, t->kind == doc::TrackKind::Midi);
}

void DeviceChainView::wakeFaces() {
  std::vector<panel::PanelHost*> hs;
  for (const auto& [id, f] : impl_->all) f->hosts(hs);
  for (panel::PanelHost* h : hs) h->wake();
}

void DeviceChainView::wakeVoices() {  // OP.2
  std::vector<panel::PanelHost*> hs;
  for (const auto& [id, f] : impl_->all) f->hosts(hs);
  for (panel::PanelHost* h : hs) h->wakeVoices();
}

bool DeviceChainView::addDevice(const doc::DeviceInfo& info) {
  const doc::Track* t = impl_->track();
  if (t == nullptr) return false;
  uint32_t index = doc::kAppend;
  index = slotAfterSelection(index);  // TX.all-free: on the main path
  // T5.11: with its default preset when the User Library has one.
  std::vector<doc::DeviceId> beside;
  auto r = addCatalogDevice(ctx_, info.patch, info.kind, DeviceSlot{track_, index, {}, &beside});
  if (!r) {
    ctx_.setStatus("Add Device: " + r.error().message);
    return false;
  }
  const doc::DeviceId one[1] = {*r};
  if (!showBeside(ctx_, beside)) select(one);
  return true;
}

// ---- T5.11: the user library ------------------------------------------------------------------------------------------

bool DeviceChainView::savePreset(doc::DeviceId device, bool asDefault) { return savePresetWithStatus(ctx_, device, asDefault); }

bool DeviceChainView::hotSwap(doc::DeviceId device) { return hotSwapPresets(ctx_, device); }

ui::DropFeedback DeviceChainView::dragOver(const ui::DragPayload& p, ui::Vec2, ui::Mods) {
  if ((p.kind != ui::DragKind::BrowserItems && p.kind != ui::DragKind::Files) || p.paths.empty() || !track_.valid())
    return {};
  for (const std::string& s : p.paths) {
    const LibraryItem k = libraryItemOf(s);
    if (k != LibraryItem::CatalogDevice && k != LibraryItem::Preset) return {};
  }
  return {ui::DropEffect::Copy, ui::Cursor::Arrow};
}

ui::DropEffect DeviceChainView::drop(const ui::DragPayload& p, ui::Vec2, ui::Mods) {
  if (dragOver(p, {}, ui::mod::kNone).effect == ui::DropEffect::None) return ui::DropEffect::None;
  // After the selected device of the shown chain, else at the end (one undo step per item).
  uint32_t index = doc::kAppend;
  if (const doc::Track* t = impl_->track())
    index = slotAfterSelection(index);  // TX.all-free: on the main path
  std::vector<doc::DeviceId> made, beside;
  for (const std::string& s : p.paths) {
    const size_t before = beside.size();
    auto r = loadDeviceItem(ctx_, s, DeviceSlot{track_, index, {}, &beside});
    if (!r) {
      ctx_.setStatus("Could not load " + s + ": " + r.error().message);
      continue;
    }
    made.push_back(*r);
    if (index != doc::kAppend && beside.size() == before) ++index;
  }
  if (made.empty()) return ui::DropEffect::None;
  if (showBeside(ctx_, beside)) std::erase_if(made, [&](doc::DeviceId d) { return impl_->frameOf(d) == nullptr; });  // BR25.E
  if (!made.empty()) select(made);
  return ui::DropEffect::Copy;
}

uint32_t DeviceChainView::slotAfterSelection(uint32_t otherwise) const {
  if (selection_.empty()) return otherwise;
  for (size_t i = 0; i < impl_->shown.size(); ++i)
    if (impl_->shown[i]->id == selection_.back()) return static_cast<uint32_t>(i + 1);
  return otherwise;
}

bool DeviceChainView::deleteSelected() {
  if (selection_.empty()) return false;
  const std::vector<doc::DeviceId> sel = selection_;
  // T4.16c (Live): the device after the deleted ones takes the selection (else the one before), so Delete and the
  // arrow keys go on from there.
  const std::vector<doc::DeviceId> order = shownOrder();
  doc::DeviceId next, prev;
  bool seen = false;
  for (const doc::DeviceId id : order) {
    const bool gone = std::find(sel.begin(), sel.end(), id) != sel.end() ||
                      [&] {  // inside a deleted rack (GU.9: inside one of its chain groups)
                        for (const doc::DeviceId s : sel)
                          if (const std::optional<doc::RackInfo> rk = doc::rackOf(*ctx_.doc(), s); rk && rk->holds(*ctx_.doc(), id)) return true;
                        return false;
                      }();
    if (gone) seen = true;
    else if (!seen) prev = id;
    else if (!next.valid()) next = id;
  }
  // TX.all-free: Delete DISSOLVES (the main path through them stays connected; their other cables go with them).
  // GU.9: a rack's frame deletes the rack — every chain group (the last one joins its feed to its sum), its macros.
  std::vector<doc::DeviceId> plain, chains;
  for (const doc::DeviceId id : sel) {
    const FrameBase* f = impl_->frameOf(id);
    const std::optional<doc::RackInfo> rk = f != nullptr && f->isRack() ? doc::rackOf(*ctx_.doc(), id) : std::nullopt;
    if (rk)
      for (const doc::RackChain& c : rk->chains) chains.push_back(c.id);
    else
      plain.push_back(id);
  }
  {
    // (AQ.7: a rack and a device together are one step too; only the device went.)
    doc::DocumentStore& store = ctx_.store();
    const bool own = !chains.empty() && !plain.empty() && !store.inGesture() && store.beginGesture("Delete Devices").ok();
    bool gone = chains.empty() || impl_->run(doc::ops::deleteChains(*ctx_.doc(), store.ids(), chains));
    if (gone && !plain.empty())
      gone = impl_->run(doc::ops::dissolveDevices(*ctx_.doc(), store.ids(), ctx_.deviceLibrary(), plain));
    if (own) {
      if (gone) (void)store.commitGesture();
      else (void)store.cancelGesture();
    }
    if (!gone) return false;
  }
  selection_.clear();
  if (const doc::DeviceId keep = next.valid() ? next : prev; keep.valid() && impl_->frameOf(keep) != nullptr) {
    const doc::DeviceId one[1] = {keep};
    select(one);
  }
  return true;
}

std::vector<doc::DeviceId> DeviceChainView::selectedBlocks() const {
  std::vector<doc::DeviceId> out;
  for (const doc::DeviceId id : shownOrder()) {
    if (std::find(selection_.begin(), selection_.end(), id) == selection_.end()) continue;
    const FrameBase* f = impl_->frameOf(id);
    if (const std::optional<doc::RackInfo> rk = f != nullptr && f->isRack() ? doc::rackOf(*ctx_.doc(), id) : std::nullopt) {
      const std::vector<doc::DeviceId> all = doc::ops::rackBlocks(*rk);
      out.insert(out.end(), all.begin(), all.end());
    } else {
      out.push_back(id);
    }
  }
  return out;
}

bool DeviceChainView::copySelected() {
  const std::vector<doc::DeviceId> blocks = selectedBlocks();
  if (blocks.empty()) return false;
  Result<doc::DeviceSet> set = doc::ops::copyDevices(*ctx_.doc(), blocks);
  if (!set) {
    ctx_.setStatus(set.error().message);
    return false;
  }
  ctx_.setBlockClipboard(std::move(*set));
  return true;
}

bool DeviceChainView::cutSelected() { return copySelected() && deleteSelected(); }

bool DeviceChainView::paste() {
  const doc::Track* t = impl_->track();
  if (t == nullptr || ctx_.deviceClipboard().empty()) return false;
  // Into the series of the last selected device (its rack chain, else the main path), right after it; else at the path's end.
  uint32_t index = slotAfterSelection(doc::kAppend);
  doc::DeviceId chain;
  if (!selection_.empty())
    if (const ChainPlace at = chainPlaceOf(*ctx_.doc(), selection_.back()); at.inChain()) {
      chain = at.chain;
      index = static_cast<uint32_t>(at.index + 1);
    }
  std::string note;
  const doc::ops::EditResult e = ctx_.pasteBlockClipboard(
      [&](const doc::Project& p, const doc::DeviceSet& set) { return doc::ops::pasteDevices(p, ctx_.store().ids(), track_, set, index, chain); }, &note);
  if (!impl_->run(e)) return false;
  (void)showBeside(ctx_, e->beside);
  if (!note.empty()) ctx_.setStatus("Pasted: " + note);
  return true;
}

bool DeviceChainView::duplicateSelected() {
  const std::vector<doc::DeviceId> blocks = selectedBlocks();
  if (blocks.empty()) return false;
  const doc::ops::EditResult e = doc::ops::duplicateDevices(*ctx_.doc(), ctx_.store().ids(), blocks);
  if (e) ctx_.seedPluginCopies(*e);
  if (!impl_->run(e)) return false;
  (void)showBeside(ctx_, e->beside);
  return true;
}

bool DeviceChainView::toggleSelectedActive() {
  if (selection_.empty()) return false;
  const std::vector<doc::DeviceId> keep = selection_;
  const bool r = impl_->run(doc::ops::toggleDevicesActive(*ctx_.doc(), keep));
  select(keep);
  return r;
}

bool DeviceChainView::moveDevice(doc::DeviceId device, uint32_t index) {
  // TX.all-free: `index` is the slot on the main path, counted with the device in its old place (the frames' order).
  return impl_->run(doc::ops::moveOnPath(*ctx_.doc(), ctx_.store().ids(), ctx_.deviceLibrary(), device, track_, index));
}

// ---- CI.1: a device's circuit open in its frame -------------------------------------------------------------------------

bool DeviceChainView::circuitOpen(doc::DeviceId device) const noexcept { return impl_->circuits.count(device.value) != 0; }

bool DeviceChainView::circuitShown() const noexcept {
  return std::any_of(impl_->circuits.begin(), impl_->circuits.end(), [&](const auto& c) { return impl_->all.count(c.first) != 0; });
}

project_patch::ProjectPatchView* DeviceChainView::circuitOf(doc::DeviceId device) const noexcept {
  const FrameBase* f = impl_->frameOf(device);
  return f != nullptr ? f->circuitView() : nullptr;
}

bool DeviceChainView::setCircuitOpen(doc::DeviceId device, bool open) {
  if (circuitOpen(device) == open) return true;
  FrameBase* f = impl_->frameOf(device);
  if (open) {
    if (f == nullptr || !f->showCircuit(true)) return false;
  } else {
    impl_->circuits.erase(device.value);
    if (f != nullptr) (void)f->showCircuit(false);
  }
  impl_->content->invalidateLayout();
  requestFit(true);
  return true;
}

void DeviceChainView::closeCircuits() {
  std::vector<uint32_t> ids;
  for (const auto& [id, o] : impl_->circuits) ids.push_back(id);
  for (const uint32_t id : ids) (void)setCircuitOpen(doc::DeviceId{id}, false);
}

bool DeviceChainView::openInCircuitView(doc::DeviceId device) {
  return ctx_.openProjectCircuit({}, device);  // T5.x-one-circuit: the project patch view, framed on it
}

bool DeviceChainView::groupSelected() {
  if (selection_.empty()) return false;
  const std::vector<doc::DeviceId> sel = selection_;
  return impl_->run(doc::ops::groupDevices(*ctx_.doc(), ctx_.store().ids(), sel));
}

bool DeviceChainView::addRack(bool instrument) {
  const doc::Track* t = track_.valid() ? doc::findTrackPtr(*ctx_.doc(), track_) : nullptr;
  if (t == nullptr) return false;
  uint32_t index = doc::kAppend;
  if (selection_.size() == 1) index = slotAfterSelection(index);  // TX.all-free: on the main path
  return impl_->run(doc::ops::addDevice(*ctx_.doc(), ctx_.store().ids(), track_,
                                        std::string(instrument ? doc::kInstrumentRack : doc::kAudioEffectRack),
                                        instrument ? doc::DeviceKind::Instrument : doc::DeviceKind::AudioEffect, index));
}

bool DeviceChainView::addNoteDevice(std::string_view type) {  // AP.2
  const doc::Track* t = track_.valid() ? doc::findTrackPtr(*ctx_.doc(), track_) : nullptr;
  if (t == nullptr) return false;
  auto r = addCatalogDevice(ctx_, doc::noteDevicePatch(type), doc::DeviceKind::AudioEffect, DeviceSlot{track_, doc::kAppend, {}});
  if (!r) {
    ctx_.setStatus("Add Note Effect: " + r.error().message);
    return false;
  }
  const doc::DeviceId one[1] = {*r};
  select(one);
  return true;
}

bool DeviceChainView::ungroupSelected() {
  if (selection_.size() != 1) {
    if (!selection_.empty()) ctx_.setStatus("Ungroup: select one rack");
    return false;
  }
  const std::optional<doc::RackInfo> rk = doc::rackOf(*ctx_.doc(), selection_.front());
  if (!rk) {
    ctx_.setStatus("Ungroup: the selected device is not a rack");
    return false;
  }
  if (rk->chains.size() != 1) {
    ctx_.setStatus("Ungroup: a rack with one chain (this one has " + std::to_string(rk->chains.size()) + ")");
    return false;
  }
  const auto r = doc::ops::ungroupDevices(*ctx_.doc(), ctx_.store().ids(), rk->id);
  if (!r || !impl_->run(r)) return false;
  select(r->devices);  // the rack's devices take its place; they become the selection (Live)
  return true;
}

bool DeviceChainView::renameSelected() {
  if (selection_.size() != 1) return false;
  const doc::DeviceId id = selection_.front();
  FrameBase* f = impl_->frameOf(id);
  panel::BlockFrame* p = f != nullptr ? f->panel() : nullptr;
  if (p == nullptr) return false;
  if (p->folded()) p->setFolded(false);
  ViewContext* c = &ctx_;
  Impl* im = impl_.get();
  p->beginRename([c, im, id](const std::string& name) { im->run(doc::ops::renameDevice(*c->doc(), id, name)); });
  return true;
}

ui::Widget* DeviceChainView::frameOf(doc::DeviceId device) const noexcept { return impl_->frameOf(device); }

panel::BlockFrame* DeviceChainView::panelOf(doc::DeviceId device) const noexcept {
  FrameBase* f = impl_->frameOf(device);
  return f != nullptr ? f->panel() : nullptr;
}

ui::IRect DeviceChainView::exposeButtonOf(doc::DeviceId device) const noexcept {
  FrameBase* f = impl_->frameOf(device);
  return f != nullptr ? f->exposeButton() : ui::IRect{};
}

std::optional<ui::IRect> DeviceChainView::controlRect(doc::DeviceId device, std::string_view param) const {
  if (FrameBase* f = impl_->frameOf(device); f != nullptr && f->isRack()) {  // a rack's macro ("macro<k>")
    std::optional<ui::IRect> out;
    forEachPanelControl(*f, [&](const PanelControl& c) {
      if (c.device == device && c.param == param) out = c.rect;
      return out.has_value();
    });
    return out;
  }
  doc::Binding b;
  const panel::PanelHost* h = impl_->hostOf(device, param, &b);
  return h != nullptr ? h->controlRect(b) : std::nullopt;
}

panel::PanelHost* DeviceChainView::controlHost(doc::DeviceId device, std::string_view param) const {
  if (FrameBase* f = impl_->frameOf(device); f != nullptr && f->isRack()) {
    panel::PanelHost* out = nullptr;
    forEachPanelControl(*f, [&](const PanelControl& c) {
      if (c.device == device && c.param == param) out = c.host;
      return out != nullptr;
    });
    return out;
  }
  return impl_->hostOf(device, param);
}

void DeviceChainView::paint(ui::PaintContext& ctx) {
  // AQ.6: shown again, or panels laid out since (Impl::panelsLate).
  if (impl_->ringTimer == 0 && ringsWanted()) impl_->ringTimer = requestReadoutTimer();
  if (impl_->panelsLate == 1) {
    impl_->panelsLate = 2;
    requestFrame();
  }
  const ui::Theme* t = ctx.res.theme;
  if (!t) return;
  paint::box(ctx.dl, rect(), 0.0f, t->surface.panel, 0);
  if (!track_.valid() && ctx.res.uiFonts)
    paint::text(ctx, ctx.res.uiFonts->small, rect(), "No track selected", t->text.secondary, ui::TextAlign::Center);
}

bool DeviceChainView::onPointer(const ui::PointerEvent& e) {
  // Empty space: focus the view (its keys), clear the selection; a right-click offers the device menu and paste.
  if (e.type != ui::PointerType::Down) return false;
  if (tree()) tree()->setFocus(this);
  select({});
  if (e.button == ui::PointerButton::Right && track_.valid()) {
    std::vector<ui::MenuItem> items = deviceMenu();
    items.push_back(ui::MenuItem::sep());
    ui::MenuItem p = ui::MenuItem::item("Paste", [this] { paste(); }, "Ctrl+V");
    p.enabled = !ctx_.deviceClipboard().empty();
    items.push_back(std::move(p));
    ui::openContextMenu(*this, e.pos, std::move(items));
  }
  return true;
}

bool DeviceChainView::onKey(const ui::KeyEvent& e) {
  // T4.8: Esc leaves macro map mode.
  if (e.down && e.key == ui::key::kEscape && impl_->mapRack.valid()) {
    impl_->setMapMode({});
    return true;
  }
  return Widget::onKey(e);
}

DeviceChainView& installDeviceChain(Shell& shell) {
  ViewContext& ctx = shell.context();
  auto& v = shell.slot(ShellSlot::DeviceDetail).add<DeviceChainView>(ctx);
  DeviceChainView* p = &v;
  auto has = [p] { return !p->selection().empty(); };
  // VP.9: in MIDI Map mode Delete removes the picked control's mapping (never a block).
  ctx.setViewAction(
      "device.delete",
      [p, c = &ctx] {
        if (c->midiMapMode()) (void)c->removePickedMapping();
        else p->deleteSelected();
      },
      [p, c = &ctx] { return c->midiMapMode() ? c->midiMapTarget().has_value() : !p->selection().empty(); });
  ctx.setViewAction("device.copy", [p] { p->copySelected(); }, has);
  ctx.setViewAction("device.cut", [p] { p->cutSelected(); }, has);
  ctx.setViewAction("device.paste", [p] { p->paste(); }, [p] { return p->track().valid(); });
  ctx.setFreeBlockShower([p](doc::DeviceId d) { return p->showFreeBlock(d); });  // BR25.E
  ctx.setViewAction("device.duplicate", [p] { p->duplicateSelected(); }, has);
  ctx.setViewAction("device.toggleActive", [p] { p->toggleSelectedActive(); }, has);
  ctx.setViewAction("device.group", [p] { p->groupSelected(); }, has);  // T4.8
  ctx.setViewAction("device.ungroup", [p] { p->ungroupSelected(); }, has);  // T4.17
  ctx.setViewAction("device.rename", [p] { p->renameSelected(); }, has);    // T4.17
  // M4 review UI item 6: Create > Instrument Rack / Audio Effect Rack (after the selected device, else at the end).
  ctx.setViewAction("device.addInstrumentRack", [p] { p->addRack(true); }, [p] { return p->track().valid(); });
  ctx.setViewAction("device.addAudioEffectRack", [p] { p->addRack(false); }, [p] { return p->track().valid(); });
  // AP.2: Create > Insert Arpeggiator (onto the selected MIDI track's notes link).
  ctx.setViewAction("device.addArpeggiator", [p] { p->addNoteDevice("arpeggiator"); }, [p, c = &ctx] {
    const doc::Track* t = p->track().valid() && c->doc() ? doc::findTrackPtr(*c->doc(), p->track()) : nullptr;
    return t != nullptr && t->kind == doc::TrackKind::Midi;
  });
  // T4.16c: Live's arrow keys in the Device view.
  auto chain = [p] { return p->track().valid(); };
  ctx.setViewAction("device.selectPrev", [p] { p->selectNeighbour(-1, false); }, chain);
  ctx.setViewAction("device.selectNext", [p] { p->selectNeighbour(1, false); }, chain);
  ctx.setViewAction("device.extendPrev", [p] { p->selectNeighbour(-1, true); }, chain);
  ctx.setViewAction("device.extendNext", [p] { p->selectNeighbour(1, true); }, chain);
  ctx.setViewAction("device.selectFirst", [p] { p->selectEnd(false); }, chain);
  ctx.setViewAction("device.selectLast", [p] { p->selectEnd(true); }, chain);
  ctx.setViewAction("device.moveLeft", [p] { p->moveSelected(-1); }, has);
  ctx.setViewAction("device.moveRight", [p] { p->moveSelected(1); }, has);
  ctx.setViewAction("device.chainUp", [p] { p->showNeighbourChain(-1); }, has);
  ctx.setViewAction("device.chainDown", [p] { p->showNeighbourChain(1); }, has);
  // TX.free-rack: the expanded rack grows the detail area (the body splitter's lower pane): the arrangement moves up,
  // the chain keeps its height.
  // BR.I: the user's detail height (the splitter dragged) is kept in the view prefs; without one the Device view's height
  // follows its tallest panel (onFitHeight), within kDetailHeight … half the body's height, both plus the open rack's.
  if (auto* body = dynamic_cast<ui::Splitter*>(shell.tree().find("main/body"))) {
    auto rackExtra = [p] { return p->freeRackOpen() ? p->freeRackHeight() + DeviceChainView::kRackHandleH : 0.0f; };
    auto keepUser = [&ctx, body] {
      ViewPrefs prefs = ctx.viewPrefs();
      prefs.deviceViewHeight = body->position();
      ctx.setViewPrefs(prefs);
    };
    p->onRackHeight = [&ctx, body, keepUser, p](float dy) {  // (TX.free-rack: the chain keeps its height)
      body->setPosition(body->position() + dy);
      if (!(ctx.viewPrefs().deviceViewHeight > 0.0f)) return;
      if (!p->circuitShown()) return keepUser();
      ViewPrefs prefs = ctx.viewPrefs();  // CI.1: raised for a circuit: the user's own height moves by as much
      prefs.deviceViewHeight = std::max(1.0f, prefs.deviceViewHeight + dy);
      ctx.setViewPrefs(prefs);
    };
    p->onRestoreHeight = [&ctx, body] {
      if (const float user = ctx.viewPrefs().deviceViewHeight; user > 0.0f) body->setPosition(user);
    };
    p->onFitHeight = [&ctx, body, rackExtra, p](float dy) {
      const float user = ctx.viewPrefs().deviceViewHeight;
      const float lo = user > 0.0f ? user : kDetailHeight + rackExtra();
      const float s = body->tree() != nullptr ? body->tree()->scale() : 1.0f;
      const float part = p->circuitShown() ? 0.7f : 0.5f;  // CI.1: more of the window while a circuit is open
      const float hi = std::max(lo, part * static_cast<float>(body->rect().h) / s + rackExtra());  // (the rack on top)
      body->setPosition(std::clamp(body->position() + dy, lo, hi));
    };
    body->onUserMoved = [p, keepUser] {
      if (!p->circuitShown()) keepUser();  // CI.1: a height dragged for an open circuit is not the usual one
    };
    body->onDoubleClick = [&ctx, body, p, rackExtra] {
      ViewPrefs prefs = ctx.viewPrefs();
      prefs.deviceViewHeight = 0.0f;
      ctx.setViewPrefs(prefs);
      body->setPosition(kDetailHeight + rackExtra());
      p->requestFit(true);
    };
    if (const float user = ctx.viewPrefs().deviceViewHeight; user > 0.0f) body->setPosition(user);
    else if (p->freeRackOpen()) body->setPosition(body->position() + rackExtra());
    p->requestFit(true);
  }
  return v;
}

// ---- TX.free-rack: the rack, and the ends of the cables of the signal path --------------------------------------------

namespace {
bool shownNow(const ui::Widget& w) noexcept;  // below (the T4.7 hooks)
}

bool DeviceChainView::freeRackOpen() const noexcept { return impl_->freeRack != nullptr && impl_->freeRack->open(); }
void DeviceChainView::setFreeRackOpen(bool open) {
  if (impl_->freeRack != nullptr) impl_->freeRack->setOpen(open);
}
float DeviceChainView::freeRackHeight() const noexcept { return impl_->freeRack != nullptr ? impl_->freeRack->bodyHeight() : 0.0f; }
project_patch::ProjectPatchView* DeviceChainView::freeRackView() const noexcept {
  return impl_->freeRack != nullptr && impl_->freeRack->visible() ? &impl_->freeRack->view() : nullptr;
}
ui::IRect DeviceChainView::freeRackRect() const noexcept {
  return impl_->freeRack != nullptr && impl_->freeRack->visible() ? impl_->freeRack->rect() : ui::IRect{};
}

bool DeviceChainView::addFreeDevice(const std::string& patch) {
  if (!track_.valid() || impl_->freeRack == nullptr) return false;
  setFreeRackOpen(true);  // the new device is shown where it went
  return impl_->freeRack->view().addFreeDevice(track_, patch);
}

bool DeviceChainView::showFreeBlock(doc::DeviceId device) {
  if (!inFreeRack(device) || !shownNow(*this)) return false;  // (hidden behind a clip, the rack would only make the clip's editor taller)
  setFreeRackOpen(true);
  tree()->layoutNow();
  project_patch::ProjectPatchView& v = impl_->freeRack->view();
  v.sync();
  const uint32_t n = v.patch().nodeOf(device), s = n < v.scene().sceneNode.size() ? v.scene().sceneNode[n] : project_patch::kNone;
  if (s == project_patch::kNone) return false;
  const uint32_t one[1] = {s};
  v.canvas().select(one, {});
  return true;
}

bool DeviceChainView::takeIntoRack(doc::DeviceId device) {
  // TX.all-free: off the main path (its neighbours joined), so into the free rack. One step.
  const doc::DeviceId one[1] = {device};
  if (!impl_->run(doc::ops::takeOffPath(*ctx_.doc(), ctx_.store().ids(), ctx_.deviceLibrary(), one), false)) return false;
  selection_.clear();
  return true;
}

bool DeviceChainView::putIntoChainAt(doc::DeviceId device, uint32_t slot) {
  if (impl_->track() == nullptr) return false;
  // TX.all-free: spliced into the main path at the slot (the frames are the path). One step. BR25.E: what does not pass the sound
  // on stays in the rack, with a cable from the path when it listens to one.
  const doc::ops::EditResult e = doc::ops::dropOnPath(*ctx_.doc(), ctx_.store().ids(), ctx_.deviceLibrary(), device, slot);
  const doc::DeviceId one[1] = {device};
  const bool done = impl_->run(e, false);
  if (e && !e->beside.empty()) {
    (void)showFreeBlock(device);
    ctx_.setStatus(besideNote(ctx_, device));
    return done;
  }
  if (!done) return false;
  select(one);
  return true;
}

std::optional<uint32_t> DeviceChainView::chainSlotAt(ui::Vec2 pos) const {
  if (!track_.valid() || !chainViewport().contains(pos)) return std::nullopt;
  return impl_->trackSlot(pos, {}).index;
}

void DeviceChainView::Impl::refreshPorts() {
  ports.clear();
  const doc::DeviceLibrary* lib = view.ctx_.deviceLibrary();
  const doc::Project& p = doc();
  for (const auto& [id, f] : all) {
    const doc::Device* d = doc::findDevice(p, doc::DeviceId{id}).device;
    if (d == nullptr) continue;
    Ports& out = ports[id];
    const graph::Patch* patch = lib != nullptr && !f->isRack() ? lib->patchOf(*d) : nullptr;
    if (patch == nullptr) {  // a rack, a missing patch: its chain's ports
      if (d->kind != doc::DeviceKind::Instrument) out.inputs.push_back("in");
      out.outputs.push_back("out");
      continue;
    }
    std::vector<std::string_view> params;
    for (graph::NodeIndex k = 0; k < patch->nodeCount(); ++k)
      if (patch->node(k).kind == graph::NodeKind::Param) params.push_back(patch->nodeName(k));
    auto isParam = [&](std::string_view n) { return std::find(params.begin(), params.end(), n) != params.end(); };
    const graph::SubcircuitRef sig = graph::subcircuitSignature(*patch);
    const bool group = doc::isGroupDevice(*d);
    for (const graph::SubcircuitPort& sp : sig.inputs) {
      if (sp.type.rate == graph::Rate::Const || isParam(sp.name)) continue;
      if (sp.name.size() > 4 && sp.name.ends_with("_add") && isParam(std::string_view(sp.name).substr(0, sp.name.size() - 4))) continue;
      if (group && sp.name == doc::kGroupOutPort) continue;  // TX.groups: the Out terminal is inside the panel
      out.inputs.push_back(sp.name);
    }
    for (const graph::SubcircuitPort& sp : sig.outputs) {
      if (group && sp.name == doc::kGroupInPort) continue;
      out.outputs.push_back(sp.name);
    }
    if (out.outputs.empty()) out.outputs.push_back("out");
  }
}

namespace {
constexpr float kSocketRow = 12.0f, kSocketPitch = 14.0f, kSocketR = 5.0f;  // logical px
ui::Vec2 clampInto(ui::Vec2 p, const ui::IRect& r, bool& inside);  // below (the T4.7 hooks)
}  // namespace

bool DeviceChainView::isInput(doc::DeviceId device, std::string_view port) const {
  const Impl::Ports* ps = impl_->portsOf(device);
  return ps != nullptr && std::find(ps->inputs.begin(), ps->inputs.end(), port) != ps->inputs.end();
}

namespace {
// A socket on a frame's edge (left: inputs, right: outputs), `row` rows up from its bottom (never above its title bar).
// BR.I: the signal row runs along the bottom of the frame's visible part (a chain taller than the view scrolls; its sockets
// and links stay in view).
ui::Vec2 socketAt(const ui::IRect& r, const ui::IRect& vp, bool right, size_t row, float us) {
  const float x = right ? static_cast<float>(r.right()) : static_cast<float>(r.x);
  const float y = std::max(static_cast<float>(r.y) + 10.0f * us,
                           static_cast<float>(std::min(r.bottom(), vp.bottom())) - (kSocketRow + kSocketPitch * static_cast<float>(row)) * us);
  return {x, std::round(y)};
}
}  // namespace

bool DeviceChainView::heldByRack(doc::DeviceId device) const { return impl_->rackHeld.count(device.value) != 0; }
const doc::Snapshot& DeviceChainView::syncedFrom() const noexcept { return impl_->shownFrom; }

bool DeviceChainView::inFreeRack(doc::DeviceId device) const {
  if (impl_->freeRack == nullptr || !impl_->freeRack->visible()) return false;
  const Impl::DevIx* e = impl_->devIx(device);
  if (e == nullptr) return false;
  // TX.all-free: off the main path; a member is in the rack with its group when the group is off the path.
  // (GU.2: a member at any depth is shown with its outermost group.)
  const doc::DeviceId shownAs = e->outer.valid() ? e->outer : device;
  // GU.9: a rack's other chains, its macros and its selector are the rack frame's (not the free rack's).
  return !impl_->mainPath.contains(shownAs) && impl_->rackHeld.count(shownAs.value) == 0;
}

ui::Vec2 DeviceChainView::tabPoint(doc::DeviceId device) const {
  const float us = tree() ? tree()->scale() : 1.0f;
  const ui::IRect r = impl_->freeRack != nullptr ? impl_->freeRack->rect() : ui::IRect{};
  uint32_t k = 0;
  if (const doc::Track* t = impl_->track())
    for (const doc::DevicePtr& d : t->devices) {
      if (d->id == device) break;
      k += impl_->mainPath.contains(d->id) ? 0u : 1u;  // TX.all-free: the blocks off the main path, in list order
    }
  const float x = std::min(static_cast<float>(r.x) + (36.0f + 10.0f * static_cast<float>(k % 12)) * us, static_cast<float>(r.right()) - 4.0f);
  return {std::round(x), static_cast<float>(r.y) + kRackTabH * us};
}

std::optional<DeviceChainView::CableEnd> DeviceChainView::sourceEnd(doc::DeviceId device, std::string_view port) const {
  if (impl_->devIx(device) == nullptr && ctx_.findDevice(device).device == nullptr) return std::nullopt;
  const float us = tree() ? tree()->scale() : 1.0f;
  // A free device of the shown track: its pin in the rack (collapsed: the rack's tab).
  if (inFreeRack(device)) {
    if (impl_->freeRack->open())
      if (bool docked = false; auto q = impl_->freeRack->view().outputPoint(device, port, &docked))
        return CableEnd{*q, docked, EndDir::Right};
    return CableEnd{tabPoint(device), false, EndDir::Down};
  }
  const panel::BlockFrame* panel = panelOf(device);
  if (panel != nullptr)
    for (const panel::BlockFrame::Jack& j : panel->jacks())
      if (j.name == port) {  // an export's jack on the panel's top strip
        bool docked = false;
        const auto q = jackPoint(device, port, &docked);
        return CableEnd{*q, docked, EndDir::Up};
      }
  if (const FrameBase* f = impl_->frameOf(device); f != nullptr && shownNow(*f)) {
    const Impl::Ports* ps = impl_->portsOf(device);
    size_t row = 0;
    if (ps != nullptr)
      for (size_t i = 0; i < ps->outputs.size(); ++i)
        if (ps->outputs[i] == port) row = i;
    bool inside = false;
    const ui::Vec2 q = clampInto(socketAt(f->rect(), chainViewport(), true, row, us), chainViewport(), inside);
    return CableEnd{q, inside, EndDir::Right};
  }
  bool docked = false;
  if (auto q = groupPoint(device, true, &docked)) return CableEnd{*q, docked, EndDir::Up};
  return std::nullopt;
}

std::optional<DeviceChainView::CableEnd> DeviceChainView::targetEnd(doc::DeviceId device, std::string_view port) const {
  if (impl_->devIx(device) == nullptr && ctx_.findDevice(device).device == nullptr) return std::nullopt;
  const float us = tree() ? tree()->scale() : 1.0f;
  if (inFreeRack(device)) {
    if (impl_->freeRack->open()) {
      bool docked = false;
      if (auto q = impl_->freeRack->view().inputPoint(device, port, &docked)) return CableEnd{*q, docked, EndDir::Left};
    }
    return CableEnd{tabPoint(device), false, EndDir::Down};
  }
  if (isInput(device, port))
    if (const FrameBase* f = impl_->frameOf(device); f != nullptr && shownNow(*f)) {
      const Impl::Ports* ps = impl_->portsOf(device);
      size_t row = 0;
      for (size_t i = 0; i < ps->inputs.size(); ++i)
        if (ps->inputs[i] == port) row = i;
      bool inside = false;
      const ui::Vec2 q = clampInto(socketAt(f->rect(), chainViewport(), false, row, us), chainViewport(), inside);
      return CableEnd{q, inside, EndDir::Left};
    }
  bool docked = false;
  if (auto q = paramPoint(device, port, &docked)) return CableEnd{*q, docked, EndDir::Up};
  return std::nullopt;
}

std::optional<DeviceChainView::CableEnd> DeviceChainView::notesEnd() const {
  const doc::Track* t = impl_->track();
  if (t == nullptr || t->kind == doc::TrackKind::Master || t->kind == doc::TrackKind::Return) return std::nullopt;
  const float us = tree() ? tree()->scale() : 1.0f;
  const ui::IRect vp = chainViewport();
  const float y = static_cast<float>(vp.bottom()) - (kChainPad + kSocketRow) * us;
  return CableEnd{{static_cast<float>(vp.x) + 1.0f, std::round(y)}, true, EndDir::Right};
}

std::vector<DeviceChainView::ChainLink> DeviceChainView::chainLinks() const {
  std::vector<ChainLink> out;
  const doc::Track* t = impl_->track();
  if (t == nullptr) return out;
  // TX.all-free: along the main path (SW.P1: once per document and track; the stages point into the kept snapshot).
  if (impl_->stagesFrom != ctx_.doc() || impl_->stagesTrack != t->id) {
    impl_->stagesFrom = ctx_.doc();
    impl_->stagesTrack = t->id;
    impl_->stages = doc::trackStages(*impl_->stagesFrom, *t);
  }
  const std::vector<doc::ChainStage>& stages = impl_->stages;
  const doc::Device* prev = nullptr;
  bool fromSource = t->kind == doc::TrackKind::Midi || t->kind == doc::TrackKind::Audio;  // the clips reach the first one
  for (const doc::ChainStage& s : stages) {
    if (s.offPath || s.device == nullptr || s.device->group.valid()) continue;  // (IG.1-2: a group's series: its own)
    if (impl_->frameOf(s.device->id) == nullptr) continue;
    if (s.in == doc::ChainSignal::None) {  // unplugged: nothing goes in; the next stage hears it
      prev = s.device;
      fromSource = false;
      continue;
    }
    ChainLink k;
    k.to = s.device->id;
    k.rate = s.in == doc::ChainSignal::Audio ? 1 : 2;
    if (doc::isMetaDevice(*s.device) && s.input >= 0)
      if (const meta::Type* type = meta::findType(doc::metaDeviceType(*s.device)); type != nullptr && static_cast<size_t>(s.input) < type->inputs.size())
        k.input = std::string(type->inputs[static_cast<size_t>(s.input)].name);
    const Impl::Ports* ps = impl_->portsOf(k.to);
    if (k.input.empty()) k.input = ps != nullptr && !ps->inputs.empty() ? ps->inputs.front() : std::string("notes");
    std::optional<CableEnd> a, b;
    if (prev != nullptr) {
      k.from = prev->id;
      const Impl::Ports* pp = impl_->portsOf(prev->id);
      a = sourceEnd(prev->id, pp != nullptr && !pp->outputs.empty() ? pp->outputs.front() : std::string("out"));
    } else if (fromSource) {
      a = notesEnd();
    }
    if (const FrameBase* f = impl_->frameOf(k.to); f != nullptr && shownNow(*f)) {
      size_t row = 0;
      if (ps != nullptr)
        for (size_t i = 0; i < ps->inputs.size(); ++i)
          if (ps->inputs[i] == k.input) row = i;
      bool inside = false;
      const float us = tree() ? tree()->scale() : 1.0f;
      b = CableEnd{clampInto(socketAt(f->rect(), chainViewport(), false, row, us), chainViewport(), inside), inside, EndDir::Left};
      b->docked = inside;
    }
    prev = s.device;
    fromSource = false;
    if (!a || !b) continue;
    k.a = *a;
    k.b = *b;
    out.push_back(std::move(k));
  }
  return out;
}

std::vector<DeviceChainView::InputSocket> DeviceChainView::inputSockets() const {
  std::vector<InputSocket> out;
  const ui::IRect vp = chainViewport();
  const float us = tree() ? tree()->scale() : 1.0f;
  const auto half = static_cast<int32_t>(std::lround(kSocketR * us)) + 1;
  for (const auto& [id, f] : impl_->all) {
    if (!shownNow(*f)) continue;
    const Impl::Ports* ps = impl_->portsOf(doc::DeviceId{id});
    if (ps == nullptr) continue;
    for (size_t i = 0; i < ps->inputs.size(); ++i) {
      const ui::Vec2 c = socketAt(f->rect(), vp, false, i, us);
      const ui::IRect r{static_cast<int32_t>(std::lround(c.x)) - half, static_cast<int32_t>(std::lround(c.y)) - half, 2 * half, 2 * half};
      if (ui::intersect(r, vp).empty()) continue;
      out.push_back({doc::DeviceId{id}, ps->inputs[i], r});
    }
  }
  return out;
}

// ---- T4.7: wiring hooks and the modulation rings ---------------------------------------------------------------------

ui::IRect DeviceChainView::chainViewport() const noexcept { return impl_->scroll->rect(); }
ui::ScrollView& DeviceChainView::chainScroll() const noexcept { return *impl_->scroll; }

void DeviceChainView::scrollChainBy(int32_t dx) {
  impl_->scroll->scrollTo(impl_->scroll->scrollX() + dx, impl_->scroll->scrollY());
}

namespace {
bool shownNow(const ui::Widget& w) noexcept {
  for (const ui::Widget* p = &w; p != nullptr; p = p->parent())
    if (!p->visible()) return false;
  return w.tree() != nullptr;
}
ui::Vec2 clampInto(ui::Vec2 p, const ui::IRect& r, bool& inside) {
  const float x = std::clamp(p.x, static_cast<float>(r.x), static_cast<float>(r.right()));
  const float y = std::clamp(p.y, static_cast<float>(r.y), static_cast<float>(r.bottom()));
  inside = x == p.x && y == p.y;
  return {x, y};
}
}  // namespace

std::vector<DeviceChainView::ParamControl> DeviceChainView::paramControls() const {
  std::vector<ParamControl> out;
  const ui::IRect vp = chainViewport();
  // GU.11 / GU.13: the controls of every frame's panels — a leaf's (its knobs, its face's controls), a group's (each bound
  // to a block of the group: a value block's `value`, a native engine's param) — but not a switch, nor a rack's macros.
  for (const auto& [id, f] : impl_->all)
    device_chain::forEachPanelControl(*f, [&](const device_chain::PanelControl& c) {
      if (f->isRack() && c.device == f->id()) return false;
      if (c.host->panelFace()->target().info(*c.binding).isSwitch) return false;
      const ui::IRect r = ui::intersect(c.rect, vp);
      if (!r.empty()) out.push_back({c.device, std::string(c.param), r});
      return false;
    });
  return out;
}

// TX.groups: a group member has no frame of its own: its cables end on its group's panel (the title bar's left end for
// an output, its right end for a param), not docked.
std::optional<ui::Vec2> DeviceChainView::groupPoint(doc::DeviceId device, bool output, bool* docked) const {
  doc::DeviceId outer;
  if (const Impl::DevIx* e = impl_->devIx(device)) {  // SW.P1: the shown track's (indexed)
    if (!e->device->group.valid()) return std::nullopt;
    outer = e->outer;
  } else {
    const doc::DeviceLoc l = ctx_.findDevice(device);
    if (l.device == nullptr || !l.device->group.valid() || l.track == nullptr) return std::nullopt;
    outer = doc::outermostGroup(l.track->devices, device);
  }
  // GU.2: a member at any depth: its outermost group's frame (nested groups have no frame of their own).
  const device_chain::FrameBase* f = impl_->frameOf(outer);
  if (f == nullptr) return std::nullopt;
  const ui::IRect r = f->rect();
  const ui::Vec2 p{output ? static_cast<float>(r.x) + 8.0f : static_cast<float>(r.right()) - 6.0f, static_cast<float>(r.y) + 10.0f};
  bool inside = false;
  const ui::Vec2 q = clampInto(p, chainViewport(), inside);
  if (docked != nullptr) *docked = false;
  return q;
}

std::optional<ui::Vec2> DeviceChainView::jackPoint(doc::DeviceId device, std::string_view port, bool* docked) const {
  const panel::BlockFrame* panel = panelOf(device);
  if (panel == nullptr) return groupPoint(device, true, docked);
  ui::Vec2 p{static_cast<float>(panel->rect().x) + 8.0f, static_cast<float>(panel->rect().y)};
  for (const panel::BlockFrame::Jack& j : panel->jacks())
    if (j.name == port) p = {static_cast<float>(j.rect.x) + 0.5f * static_cast<float>(j.rect.w),
                             static_cast<float>(j.rect.y) + 0.5f * static_cast<float>(j.rect.h)};
  bool inside = false;
  const ui::Vec2 q = clampInto(p, chainViewport(), inside);
  if (docked != nullptr) *docked = inside;
  return q;
}

std::optional<ui::Vec2> DeviceChainView::paramPoint(doc::DeviceId device, std::string_view param, bool* docked) const {
  // GU.13: the control on whichever panel shows it (a leaf's, its group's): docked on it while it is in view.
  doc::Binding b;
  if (const panel::PanelHost* h = impl_->hostOf(device, param, &b))
    if (const std::optional<ui::Vec2> p = h->controlPoint(b)) {
      bool inside = false;
      const ui::Vec2 q = clampInto(*p, chainViewport(), inside);
      if (docked != nullptr) *docked = inside;
      return q;
    }
  const panel::BlockFrame* panel = panelOf(device);
  if (panel == nullptr) return groupPoint(device, false, docked);
  const ui::IRect r = panel->rect();  // not shown now (folded, another tab): the title bar's right end
  bool inside = false;
  const ui::Vec2 q = clampInto({static_cast<float>(r.right()) - 6.0f, static_cast<float>(r.y) + 14.0f}, chainViewport(), inside);
  if (docked != nullptr) *docked = false;
  return q;
}

bool DeviceChainView::ringsPolling() const noexcept { return impl_->ringTimer != 0; }

namespace {
// What a site's tap is in (lower.h "Modulation wires": the last stage's): 0 knob position (Depth wires), 1 a Raw wire's
// (GU.1: position on a curved control, the curve's units on a linear one).
// MX.5: 2 a Depth wire on a number curve (lower.h depthInUnits: in its units).
uint8_t ringLaw(const doc::Project& p, const doc::Wire& w) { return !w.depth() ? 1 : doc::depthInUnits(p, w) ? 2 : 0; }
doc::ModulationTap::Domain ringDomain(uint8_t law, const devices::ParamInfo& info) noexcept {
  using D = doc::ModulationTap::Domain;
  return law == 2 || (law == 1 && doc::addsInUnits(info.curve)) ? D::Curve : D::Position;
}
}  // namespace

void DeviceChainView::refreshRings() {
  Impl& m = *impl_;
  const doc::Project& p = *ctx_.doc();
  m.ringTargets.clear();
  m.ringSpan.clear();
  m.ringUnits.clear();
  m.ringByDevice.clear();
  m.mappedByDevice.clear();
  // SW.6 (SW-A-19): only a wire into one of the shown track's devices can reach a frame. The index of that track's
  // devices (Impl::devIx; a group's members are in its list) replaces a project-wide findDevice per wire and per group
  // level, and the other tracks' wires are skipped at a lookup each (was O(wires × devices) per sync and drag step).
  const bool shownTrack = m.track() != nullptr;
  if (shownTrack) (void)m.devIx({});  // (made for this document)
  auto localDevice = [&](doc::DeviceId id) -> const doc::Device* {
    const auto it = m.ix.find(id.value);
    return it != m.ix.end() ? it->second.device : nullptr;
  };
  auto frameFor = [&](doc::DeviceId id) -> device_chain::FrameBase* {  // Impl::frameFor over the index
    if (device_chain::FrameBase* f = m.frameOf(id)) return f;
    const doc::Device* d = localDevice(id);
    for (uint32_t depth = 0; d != nullptr && d->group.valid() && depth < 64; ++depth) {
      if (device_chain::FrameBase* f = m.frameOf(d->group)) return f->isRack() ? nullptr : f;
      d = localDevice(d->group);
    }
    return nullptr;
  };
  // GU.9: a Depth wire from a macro's value block (usually on this track; else found in the project).
  auto fromMacro = [&](const doc::Wire& w) {
    if (!w.depth() || w.fromNoteSource()) return false;
    const doc::Device* src = localDevice(w.from);
    if (src == nullptr) src = ctx_.findDevice(w.from).device;
    return src != nullptr && doc::isValueDevice(*src) && src->setting(doc::kMacroSetting) != nullptr;
  };
  const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
  if (shownTrack)
    for (const doc::Wire& w : doc::wiresOf(p)) {
      const doc::Device* to = localDevice(w.to);
      if (to == nullptr) continue;  // another track's (or the mixer's)
      // AQ.6: a cable into a module's input drives no control: no ring, no tap. (A stock Reverb is 700 of them: the poll
      // looked each up 60 times a second to find nothing.)
      if (!drivesControl(lib, to, w.param)) continue;
      const bool macro = fromMacro(w);
      // T4.8: the controls a macro drives (resolved in applyRings).
      if (macro && !w.toMixer() && !w.param.empty()) m.mappedByDevice[w.to.value].push_back(w.param);
      if (frameFor(w.to) == nullptr) continue;  // GU.13: a group member's control is on its group's panel
      if (macro) continue;  // GU.9: a macro mapping is drawn as the mapping's range, not a ring
      // A Raw wire has no depth: no static span (its reach is its signal's), only the live sweep. MD.1: a Depth wire's
      // span is its depth (the selected cable's arc is drawn on top: PanelTarget::depthArcs).
      const float span = w.depth() ? std::fabs(static_cast<float>(w.amount)) : 0.0f;
      std::vector<uint32_t>& same = m.ringByDevice[w.to.value];
      bool found = false;
      for (const uint32_t i : same)
        if (m.ringTargets[i].param == w.param) {
          m.ringSpan[i] += span;
          m.ringUnits[i] = std::max(m.ringUnits[i], ringLaw(p, w));
          found = true;
        }
      if (!found) {
        same.push_back(static_cast<uint32_t>(m.ringTargets.size()));
        m.ringTargets.push_back({w.to, w.param});
        m.ringSpan.push_back(span);
        m.ringUnits.push_back(ringLaw(p, w));
      }
    }
  m.ringSweeps.resize(m.ringTargets.size());
  applyRings();
  if (!shownNow(*this)) m.panelsLate = 1;
  std::vector<panel::PanelHost*> hs;
  for (const auto& [id, f] : m.all) f->hosts(hs);
  for (panel::PanelHost* h : hs) {
    if (h->rect().empty()) m.panelsLate = 1;
    if (!h->onControls)
      h->onControls = [this] {  // VS.45: a section unfolded, another band's column: its controls have no ring yet
        if (impl_->ringByDevice.empty() && impl_->mappedByDevice.empty()) return;
        impl_->panelsLate = 2;
        requestFrame();
      };
  }
}

void DeviceChainView::applyRings() {
  Impl& m = *impl_;
  const doc::Project& p = *ctx_.doc();
  const std::vector<uint32_t> kNoTargets;
  const std::vector<std::string> kNoParams;
  // GU.13: every control of every frame's panels (a leaf's, a group's members') — one ring law for all.
  std::vector<panel::PanelHost*> moved;  // the panels whose rings changed (each repaints those controls only)
  for (auto& [id, f] : m.all) {
    device_chain::forEachPanelControl(*f, [&](const device_chain::PanelControl& c) {
      if (f->isRack() && c.device == f->id()) return false;  // a rack's macros: no ring
      panel::PanelTarget& t = c.host->panelFace()->target();
      ui::ModulationRing ring;
      bool modulated = false, isMapped = false;
      const auto rt = m.ringByDevice.find(c.device.value);
      const std::vector<uint32_t>& targets = rt != m.ringByDevice.end() ? rt->second : kNoTargets;
      for (const uint32_t i : targets) modulated = modulated || m.ringTargets[i].param == c.param;
      const auto mt = m.mappedByDevice.find(c.device.value);
      for (const std::string& prm : mt != m.mappedByDevice.end() ? mt->second : kNoParams) isMapped = isMapped || prm == c.param;
      if (modulated || isMapped) {
        const devices::ParamInfo* infoP = m.paramInfo(c.device, c.param);
        if (infoP == nullptr) return false;
        const devices::ParamInfo info = *infoP;
        // The position shown (T4.8: a macro-mapped control where its macro puts it: the centre the wires add to).
        const float pk = static_cast<float>(std::clamp(t.position(*c.binding), 0.0, 1.0));
        bool mapped = false;
        if (const auto ml = isMapped ? macroMappingOf(p, c.device, c.param) : std::nullopt) {
          const doc::RackMapping& mm = ml->second;
          mapped = true;
          ring.active = true;
          ring.lo = static_cast<float>(std::min(mm.min, mm.max));
          ring.hi = static_cast<float>(std::max(mm.min, mm.max));
          ring.current = pk;
        }
        for (const uint32_t i : targets) {
          if (m.ringTargets[i].param != c.param) continue;
          if (mapped && m.ringSpan[i] <= 0.0f && m.ringUnits[i] == 0) continue;  // (only its mapping: shown above)
          ring.active = true;
          ring.lo = std::clamp(pk - m.ringSpan[i], 0.0f, 1.0f);
          ring.hi = std::clamp(pk + m.ringSpan[i], 0.0f, 1.0f);
          if (m.ringUnits[i] == 2) {  // MX.5: the depth in the curve's units
            using D = doc::ModulationTap::Domain;
            ring.lo = std::clamp(static_cast<float>(devices::sweptPosition(info, pk, -m.ringSpan[i], D::Curve)), 0.0f, 1.0f);
            ring.hi = std::clamp(static_cast<float>(devices::sweptPosition(info, pk, m.ringSpan[i], D::Curve)), 0.0f, 1.0f);
          }
          ring.current = -1.0f;
          const ModSweep& sw = m.ringSweeps[i];
          if (sw.known && (sw.up > 0.0f || sw.down > 0.0f)) {
            if (m.ringUnits[i] != 0) {  // TX.patching / GU.1: an added wire's sweep in its tap's domain (sweptPosition)
              const doc::ModulationTap::Domain dom = ringDomain(m.ringUnits[i], info);
              ring.liveLo = std::clamp(static_cast<float>(devices::sweptPosition(info, pk, -sw.down, dom)), 0.0f, 1.0f);
              ring.liveHi = std::clamp(static_cast<float>(devices::sweptPosition(info, pk, sw.up, dom)), 0.0f, 1.0f);
            } else {
              ring.liveLo = std::clamp(pk - sw.down, 0.0f, 1.0f);
              ring.liveHi = std::clamp(pk + sw.up, 0.0f, 1.0f);
            }
          }
          // bug-mod-ghost: where the modulation has it now (the tap's latest value, not the middle of the sweep).
          if (sw.known && sw.now != 0.0f) {
            const double at = m.ringUnits[i] != 0 ? devices::sweptPosition(info, pk, sw.now, ringDomain(m.ringUnits[i], info))
                                                  : static_cast<double>(pk + sw.now);
            ring.current = static_cast<float>(std::clamp(at, 0.0, 1.0));
          }
        }
      }
      if (t.setModulation(*c.binding, ring) && std::find(moved.begin(), moved.end(), c.host) == moved.end()) moved.push_back(c.host);
      return false;
    });
  }
  for (panel::PanelHost* h : moved) h->notifyModulated();
  const bool want = ringsWanted();
  if (want && m.ringTimer == 0) m.ringTimer = requestReadoutTimer();
  if (!want && m.ringTimer != 0) {
    cancelTimer(m.ringTimer);
    m.ringTimer = 0;
  }
}

// Poll while a modulated knob is shown and the source runs (and once after it stops: the rings fall still). AQ.6: not
// while the view is hidden (the clip view in its place, the detail pane closed): the next paint looks again.
bool DeviceChainView::ringsWanted() const {
  ModulationSource* src = ctx_.modulationSource();
  return src != nullptr && !impl_->ringTargets.empty() && shownNow(*this) && (src->modulationLive() || impl_->ringsLit);
}

void DeviceChainView::onFrame(double) {
  impl_->retiredFrames.clear();  // no handler of a retired frame runs now
  if (impl_->panelsLate != 2) return;
  impl_->panelsLate = 0;
  applyRings();
  applyAutomation();
}

// ---- BR.I: the Device view's height -----------------------------------------------------------------------------------

float DeviceChainView::neededChainHeight() const {
  float h = 0.0f;
  for (const FrameBase* f : impl_->frames) h = std::max(h, f->naturalHeight());
  return h > 0.0f ? h + 2.0f * kChainPad : 0.0f;
}

void DeviceChainView::requestFit(bool force) {
  if (impl_->fitTree == nullptr && tree() != nullptr) {  // in a tree: fits after its layout passes
    impl_->fitObserver.view = this;
    impl_->fitTree = tree();
    impl_->fitTree->addObserver(&impl_->fitObserver);
  }
  impl_->fitPending = true;
  impl_->fitForced = impl_->fitForced || force;
  invalidateLayout();  // the fit runs right after that layout (Impl::FitObserver)
}

// Called after a layout pass (the rects are current); a fit changes the splitter, which the tree places at once.
void DeviceChainView::fitHeight() {
  Impl& m = *impl_;
  if (!m.fitPending || !onFitHeight || tree() == nullptr || !shownNow(*this)) return;  // hidden: when it is shown
  m.fitPending = false;
  const bool forced = std::exchange(m.fitForced, false);
  const float need = neededChainHeight();
  const bool user = ctx_.viewPrefs().deviceViewHeight > 0.0f, circuit = circuitShown();
  if (user && !circuit) {
    m.fitNeed = need;
    if (std::exchange(m.heightRaised, false) && onRestoreHeight) onRestoreHeight();  // CI.1
    return;
  }
  if (need == m.fitNeed && !forced) return;
  m.heightRaised = user;
  m.fitNeed = need;
  const float have = static_cast<float>(chainViewport().h) / tree()->scale();
  if (std::abs(need - have) >= 0.5f) onFitHeight(need - have);
}

void DeviceChainView::onTimer(uint32_t id) {
  if (impl_->follow.fired(id)) {  // T4.18
    applyAutomation();
    return;
  }
  if (id != impl_->ringTimer) return;
  impl_->ringTimer = 0;
  pollRings();
}

// ---- T4.18: automated knobs ----------------------------------------------------------------------------------------

bool DeviceChainView::automationPolling() const noexcept { return impl_->follow.polling(); }

std::vector<std::pair<std::string, bool>> DeviceChainView::automationMarks(doc::DeviceId device) const {
  std::vector<std::pair<std::string, bool>> out;
  const std::vector<AutomationFollow::Target>& ts = impl_->follow.targets();
  for (const uint32_t i : impl_->autoShown)
    if (ts[i].param.owner == device.value) out.emplace_back(ts[i].name, !ts[i].follows());
  return out;
}

void DeviceChainView::refreshAutomation() {
  Impl& m = *impl_;
  // The positions shown for the old targets go (applyAutomation shows the envelopes, and has the panels look once for both).
  for (size_t k = 0; k < m.autoShown.size(); ++k) (void)m.showAutomated(k, std::nullopt);
  m.follow.clear();
  m.autoShown.clear();
  m.autoControls.clear();
  m.chainAuto = false;
  std::map<FrameBase*, std::vector<FrameBase::Mark>> marks;
  if (const doc::Track* t = m.track()) m.follow.collect(ctx_, *t, false);  // a device's lanes live on its track (the shown one)
  const std::vector<AutomationFollow::Target>& ts = m.follow.targets();
  for (uint32_t i = 0; i < ts.size(); ++i) {
    const AutomationFollow::Target& a = ts[i];
    const doc::DeviceId owner{a.param.owner};
    // GU.9: a chain's volume / pan lane is its Mixer value block's (no frame of its own: the rack's rows show it).
    if (m.frameOf(owner) == nullptr)
      if (const doc::Device* vb = ctx_.findDevice(owner).device; vb != nullptr && doc::isValueDevice(*vb))
        m.chainAuto = true;
    FrameBase* f = m.frameFor(owner);  // GU.13: a group member's control is on its group's panel
    if (f == nullptr) continue;
    // A macro-mapped param plays its macro, not its lane (lower.h): its knob is left to the macro, its LED grey.
    marks[f].push_back({owner, a.name, !a.follows()});
    m.autoShown.push_back(i);
    m.autoControls.push_back(doc::controlBinding(owner, a.name));
  }
  for (auto& [id, f] : m.all) {
    auto it = marks.find(f);
    f->setAutomated(it != marks.end() ? std::move(it->second) : std::vector<FrameBase::Mark>{});
    if (f->isRack()) f->automationChanged();
  }
  applyAutomation();
}

void DeviceChainView::applyAutomation() {
  Impl& m = *impl_;
  const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
  bool live = false;
  for (size_t k = 0; k < m.autoShown.size(); ++k) {
    const AutomationFollow::Target& a = m.follow.targets()[m.autoShown[k]];
    if (a.mapped) continue;  // left to the macro
    // The envelope at the playhead (Live: an automated knob follows its automation, moving while it plays). GU.1: a device
    // param's lane holds knob positions, and one that is followed has points. Overridden by hand: the knob shows (and plays)
    // its own value until re-enabled.
    if (a.overridden) (void)m.showAutomated(k, std::nullopt);
    else live = m.showAutomated(k, AutomationFollow::valueAt(a, static_cast<double>(ph.tick), 0.0)) || live;
  }
  // Each panel once: it looks at all of its elements, and repaints those whose shown values moved.
  const std::vector<panel::PanelHost*> moved = std::exchange(m.autoMoved, {});
  for (panel::PanelHost* h : moved) h->notifyChanged();
  if (m.chainAuto || live)  // racks: their chains' volume / pan (refreshAutomation also clears them)
    for (auto& [id, f] : m.all)
      if (f->isRack()) f->automationChanged();
  m.follow.poll(*this, (live || m.chainAuto) && ph.playing);
}

void DeviceChainView::pollRings() {
  Impl& m = *impl_;
  ModulationSource* src = ctx_.modulationSource();
  if (src == nullptr || m.ringTargets.empty() || !shownNow(*this)) return;
  src->readModulation(m.ringTargets, m.ringSweeps);
  m.ringsLit = false;
  for (const ModSweep& s : m.ringSweeps) m.ringsLit = m.ringsLit || s.up > 0.0f || s.down > 0.0f;
  applyRings();  // repaints only the knobs whose ring moved; re-arms the timer while live (SW.6: the targets stay)
}

DeviceChainView* findDeviceChain(Shell& shell) noexcept {
  return dynamic_cast<DeviceChainView*>(shell.slot(ShellSlot::DeviceDetail).find("chain-view"));
}

}  // namespace pq::views
