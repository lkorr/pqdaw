// GU.3: group panels — the edit builders (pq/document/edit_ops.h "group panels"; pq/document/panel.h).
#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "edit_common.h"
#include "pq/document/edit_panels.h"
#include "pq/document/item_strip.h"
#include "pq/document/modules_eq.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

Result<const Device*> findGroup(const Project& p, DeviceId group) {
  const DeviceLoc l = findDevice(p, group);
  if (l.device == nullptr) return notFound("Edit Panel: group not found");
  if (!isGroupDevice(*l.device)) return invalid("Edit Panel: only a group has a panel");
  return l.device;
}

// One SetGroupPanel step, checked as the command checks it (so a refused edit says why before it is dispatched).
EditResult panelEdit(const Project& p, DeviceId group, Panel panel, std::string label = "Edit Panel") {
  const DeviceLoc l = findDevice(p, group);
  Edit e = makeEdit(std::move(label));
  PanelPtr next;
  if (!panel.empty()) {
    PQ_DOC_TRY(checkPanel(panel));
    if (std::string why = bindingsProblem(l.track->devices, group, panel); !why.empty()) return invalid("Edit Panel: " + why);
    next = std::make_shared<const Panel>(std::move(panel));
  }
  const PanelPtr& now = l.device->panel;
  if ((next == nullptr && now == nullptr) || (next && now && *next == *now)) return e;
  batchOf(e).commands.push_back(SetGroupPanel{group, std::move(next)});
  e.devices.push_back(group);
  return e;
}

}  // namespace

EditResult setGroupPanel(const Project& p, DeviceId group, PanelPtr panel) {
  Result<const Device*> g = findGroup(p, group);
  if (!g) return std::move(g).error();
  return panelEdit(p, group, panel ? *panel : Panel{});
}

EditResult addPanelElements(const Project& p, DeviceId group, std::vector<PanelElement> elements, std::vector<uint32_t>* added) {
  Result<const Device*> g = findGroup(p, group);
  if (!g) return std::move(g).error();
  Panel panel = (*g)->panel ? *(*g)->panel : Panel{};
  uint32_t next = panel.nextId();
  std::unordered_set<uint32_t> taken;
  for (const PanelElement& e : panel.elements) taken.insert(e.id);
  for (const PanelElement& e : elements)
    if (e.id != 0) next = std::max(next, e.id + 1);
  float w = panel.empty() ? 0.0f : panel.width, h = panel.empty() ? 0.0f : panel.height;
  for (PanelElement& e : elements) {
    if (e.id == 0) e.id = next++;
    if (!taken.insert(e.id).second) return invalid("Edit Panel: element id " + std::to_string(e.id) + " is taken");
    if (added != nullptr) added->push_back(e.id);
    if (std::isfinite(e.x + e.w) && std::isfinite(e.y + e.h)) {
      w = std::max(w, std::ceil(e.x + e.w + kPanelMargin));
      h = std::max(h, std::ceil(e.y + e.h + kPanelMargin));
    }
    panel.elements.push_back(std::move(e));
  }
  panel.width = std::min(w, kMaxPanelSize);
  panel.height = std::min(h, kMaxPanelSize);
  return panelEdit(p, group, std::move(panel));
}

EditResult setPanelElement(const Project& p, DeviceId group, PanelElement element) {
  Result<const Device*> g = findGroup(p, group);
  if (!g) return std::move(g).error();
  if (!(*g)->panel) return notFound("Edit Panel: the group has no panel");
  Panel panel = *(*g)->panel;
  const int32_t i = panel.indexOf(element.id);
  if (i < 0) return notFound("Edit Panel: no element " + std::to_string(element.id));
  panel.elements[static_cast<size_t>(i)] = std::move(element);
  return panelEdit(p, group, std::move(panel));
}

EditResult setPanelFold(const Project& p, DeviceId group, uint32_t fold, bool open) {
  Result<const Device*> g = findGroup(p, group);
  if (!g) return std::move(g).error();
  const int32_t i = (*g)->panel ? (*g)->panel->indexOf(fold) : -1;
  if (i < 0) return notFound("Edit Panel: no element " + std::to_string(fold));
  Panel panel = *(*g)->panel;
  PanelElement& e = panel.elements[static_cast<size_t>(i)];
  e.setField(styleNumber(std::string(kFoldChosenField), open ? 1.0 : 0.0));
  std::string label = (open ? "Show " : "Fold ") + std::string(e.text("title", "Section"));
  return panelEdit(p, group, std::move(panel), std::move(label));
}

namespace {

// `group`'s panel with its strip of items: as it is, or an EQ's from before its bands were one (a saved song's), laid out as the
// next edit of a band would lay it out. nullopt: no strip, or nothing to choose from on it.
std::optional<Panel> panelWithStrip(const Project& p, DeviceId group) {
  const Device* d = findDevice(p, group).device;
  if (d == nullptr || !d->hasPanel()) return std::nullopt;
  Panel q = *d->panel;
  if (!itemStrip(q).any())
    if (const std::optional<EqInfo> e = eqInfo(p, group)) q = layEqStrip(q, e->bands);
  if (const ItemStrip s = itemStrip(q); !s.any() || s.items.size() < 2) return std::nullopt;
  return q;
}

}  // namespace

std::optional<ItemsFold> itemsFold(const Project& p, DeviceId group) {
  const std::optional<Panel> q = panelWithStrip(p, group);
  if (!q) return std::nullopt;
  const PanelElement& f = q->elements[static_cast<size_t>(itemStrip(*q).fold)];
  const Panel& now = *findDevice(p, group).device->panel;
  return ItemsFold{std::string(f.text("title", "Items")), !itemStrip(now).any() || foldOpenByDefault(f)};
}

EditResult foldItems(const Project& p, std::span<const DeviceId> groups, bool open) {
  std::string title = "Items";
  Edit out = makeEdit({});
  for (const DeviceId g : groups) {
    std::optional<Panel> q = panelWithStrip(p, g);
    if (!q) continue;
    PanelElement& f = q->elements[static_cast<size_t>(itemStrip(*q).fold)];
    f.setField(styleNumber(std::string(kFoldChosenField), open ? 1.0 : 0.0));
    if (out.devices.empty()) title = std::string(f.text("title", "Items"));
    EditResult one = panelEdit(p, g, std::move(*q));
    if (!one) return one;
    if (one->empty()) continue;
    for (Command& c : batchOf(*one).commands) batchOf(out).commands.push_back(std::move(c));
    out.devices.push_back(g);
  }
  batchOf(out).label = (open ? "Show " : "Fold ") + title;
  return out;
}

EditResult removePanelElements(const Project& p, DeviceId group, std::span<const uint32_t> elements) {
  Result<const Device*> g = findGroup(p, group);
  if (!g) return std::move(g).error();
  if (!(*g)->panel) return makeEdit("Edit Panel");
  Panel panel = *(*g)->panel;
  const std::unordered_set<uint32_t> gone(elements.begin(), elements.end());
  std::erase_if(panel.elements, [&](const PanelElement& e) { return gone.count(e.id) != 0; });
  for (PanelElement& e : panel.elements)
    if (e.when && !remapVisibility(*e.when, [&](uint32_t id) { return gone.count(id) != 0 ? 0u : id; })) e.when.reset();
  return panelEdit(p, group, std::move(panel));
}

EditResult breakApartPanelElements(const Project& p, DeviceId group, std::span<const uint32_t> elements, std::vector<uint32_t>* added) {
  Result<const Device*> g = findGroup(p, group);
  if (!g) return std::move(g).error();
  if (!(*g)->panel) return makeEdit("Edit Panel");
  const Panel& base = *(*g)->panel;
  const DeviceLoc gl = findDevice(p, group);
  const std::unordered_set<uint32_t> want(elements.begin(), elements.end());
  Panel out;
  out.width = base.width;
  out.height = base.height;
  const uint32_t fresh = base.nextId();
  uint32_t next = fresh;
  bool any = false;
  // VS.45: the strips of items that came out and do not show all of their columns, as they lie on this panel.
  struct Came {
    size_t first, last;  // the elements it came with
    ItemStrip strip;
    float shown;
  };
  std::vector<Came> came;
  for (const PanelElement& e : base.elements) {
    const DeviceId child = embeddedGroup(e);
    if (!child.valid() || want.count(e.id) == 0) {
      out.elements.push_back(e);
      continue;
    }
    any = true;
    const Device* cd = nullptr;
    for (const DevicePtr& d : gl.track->devices)
      if (d->id == child) cd = d.get();
    if (cd == nullptr || !cd->hasPanel()) continue;
    const Panel& cp = *cd->panel;
    const EmbedFit f = embedFit(e.w, e.h, shownWidth(cp), cp.height);  // (VS.45: as large as it was; a strip's other columns to the right)
    std::vector<std::pair<uint32_t, uint32_t>> ids;  // child id → new id
    const size_t first = out.elements.size();
    for (const PanelElement& c : cp.elements) {
      PanelElement x = c;
      x.id = next++;
      x.x = e.x + f.x + c.x * f.k;
      x.y = e.y + f.y + c.y * f.k;
      x.w = c.w * f.k;
      x.h = c.h * f.k;
      ids.emplace_back(c.id, x.id);
      if (added != nullptr) added->push_back(x.id);
      out.height = std::max(out.height, std::ceil(x.y + x.h));
      out.elements.push_back(std::move(x));
    }
    for (size_t i = first; i < out.elements.size(); ++i) {
      PanelElement& x = out.elements[i];
      const auto now = [&](uint32_t id) {
        const auto it = std::find_if(ids.begin(), ids.end(), [&](const auto& m) { return m.first == id; });
        return it == ids.end() ? 0u : it->second;
      };
      // VS.45: … and so do the folds' sections (they are this panel's now, an item strip's kept choice too).
      for (const std::string_view field : {kFoldSectionField, kFoldParentField})
        if (const double id = x.number(field, 0.0); id >= 1.0) x.setField(styleNumber(std::string(field), now(static_cast<uint32_t>(id))));
      if (x.kind == kItemsKind) {
        x.setField(styleNumber(std::string(kItemsWidestField), x.number(kItemsWidestField, 0.0) * f.k));
        if (!x.bindings.empty() && x.bindings[0].kind == BindingKind::Data) x.bindings[0].device = group;
      }
      if (x.when && !remapVisibility(*x.when, now)) x.when.reset();
    }
    if (ItemStrip s = itemStrip(cp); s.any()) {
      const float shown = s.shown(foldOpenByDefault(cp.elements[static_cast<size_t>(s.fold)]));
      s.x = e.x + f.x + s.x * f.k;
      s.w *= f.k;
      if (shown * f.k < s.w) came.push_back({first, out.elements.size(), std::move(s), shown * f.k});
    }
  }
  if (!any) return makeEdit("Edit Panel");
  // VS.45: its other columns get their room: what stands beside it makes way by as much as a face takes off again (itemsPanel), so
  // that nothing of this panel's own moves on the screen.
  for (const Came& c : came) out.width += c.strip.w - c.shown;
  for (size_t i = 0; i < out.elements.size(); ++i) {
    PanelElement& x = out.elements[i];
    float dx = 0.0f, dw = 0.0f;
    for (const Came& c : came) {
      if (i >= c.first && i < c.last) continue;
      const ItemStrip::Span at = c.strip.aside(x.x, x.w, c.shown);
      dx += at.x - x.x;
      dw += at.w - x.w;
    }
    x.x += dx;
    x.w += dw;
    if (x.id >= fresh) out.width = std::max(out.width, std::ceil(x.x + x.w));  // (what came out of an embed)
  }
  // A condition naming a broken-apart embed is dropped (an embed has no selection: it never held).
  for (PanelElement& e : out.elements)
    if (e.when && !remapVisibility(*e.when, [&](uint32_t id) { return out.indexOf(id) < 0 ? 0u : id; })) e.when.reset();
  out.width = std::min(out.width, kMaxPanelSize);
  out.height = std::min(out.height, kMaxPanelSize);
  EditResult r = panelEdit(p, group, std::move(out));
  if (r && !r->empty()) batchOf(*r).label = "Break Apart";
  return r;
}

EditResult setPanelSize(const Project& p, DeviceId group, float width, float height) {
  Result<const Device*> g = findGroup(p, group);
  if (!g) return std::move(g).error();
  if (!(width > 0.0f) || !(height > 0.0f)) return invalid("Edit Panel: a panel's size is > 0");
  if (!(*g)->panel) return invalid("Edit Panel: an empty panel has no size (add an element)");
  Panel panel = *(*g)->panel;
  panel.width = width;
  panel.height = height;
  return panelEdit(p, group, std::move(panel));
}

}  // namespace pq::doc::ops
