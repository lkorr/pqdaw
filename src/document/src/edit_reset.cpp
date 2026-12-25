// RD.1: Reset to default — a module group back to its definition's values; AQ.7: the same with a preset in the
// definition's place (pq/document/edit_panels.h resetModule, swapModule).
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

// Children per group of one device list (list order); key 0: the list's top level.
using Children = std::unordered_map<uint32_t, std::vector<const Device*>>;
Children childrenOf(const std::vector<DevicePtr>& list) {
  Children out;
  for (const DevicePtr& d : list) out[d->group.value].push_back(d.get());
  return out;
}

// Pairs the definition's blocks under definition group `t` with the blocks under current group `c` (and so on down):
// first by patch, name and definition key in list order, then what is left by patch and definition key in list order
// (a renamed block). A band an EQ brush painted is nobody's: its lanes would play the band it was taken for. map: definition id → current id.
void match(const Children& tk, const Children& ck, uint32_t t, uint32_t c, std::unordered_map<uint32_t, uint32_t>& map) {
  const auto ti = tk.find(t);
  if (ti == tk.end()) return;
  static const std::vector<const Device*> kNone;
  const auto ci = ck.find(c);
  const std::vector<const Device*>& cur = ci != ck.end() ? ci->second : kNone;
  std::vector<bool> taken(cur.size(), false);
  std::vector<std::pair<const Device*, const Device*>> pairs;
  std::vector<const Device*> left;
  for (const bool byName : {true, false}) {
    const std::vector<const Device*>& from = byName ? ti->second : left;
    std::vector<const Device*> still;
    for (const Device* d : from) {
      bool found = false;
      for (size_t i = 0; i < cur.size() && !found; ++i) {
        const Device& x = *cur[i];
        if (taken[i] || x.setting(kBandStrokesSetting) != nullptr || x.patch != d->patch || x.module != d->module || (byName && x.name != d->name)) continue;
        taken[i] = found = true;
        pairs.emplace_back(d, &x);
      }
      if (!found) still.push_back(d);
    }
    left = std::move(still);
  }
  for (const auto& [d, x] : pairs) {
    map.emplace(d->id.value, x->id.value);
    if (isGroupDevice(*d)) match(tk, ck, d->id.value, x->id.value, map);
  }
}

// The devices of `list` inside `root` at any depth, `root` first (definition order: by `kids`).
void subtree(const Children& kids, const Device* root, std::vector<const Device*>& out) {
  out.push_back(root);
  if (const auto it = kids.find(root->id.value); it != kids.end())
    for (const Device* d : it->second) subtree(kids, d, out);
}

// What resetting `group` rebuilds: the definition's blocks for it (`set`: its group first, then what is inside, each
// group before its members), the definition id → current id map of the blocks found, and where it lives.
struct Plan {
  BlockSet def;                                // the definition it was found in (owns the devices below)
  std::vector<const Device*> blocks;           // the definition's blocks for the group, the group first
  std::unordered_map<uint32_t, uint32_t> map;  // definition id → current id (the group's subtree only)
  DeviceLoc loc;
};

std::optional<Plan> planReset(const Project& p, DeviceId group) {
  Plan plan;
  plan.loc = findDevice(p, group);
  if (plan.loc.device == nullptr || !isGroupDevice(*plan.loc.device)) return std::nullopt;
  const std::vector<DevicePtr>& list = plan.loc.track->devices;
  const DeviceIndex index(list);
  // The groups around it with a definition, outermost first (itself last).
  std::vector<const Device*> around;
  for (const Device* at = plan.loc.device; at != nullptr && around.size() <= kMaxGroupDepth;
       at = at->group.valid() ? index.find(at->group) : nullptr)
    if (!at->module.empty()) around.push_back(at);
  std::reverse(around.begin(), around.end());
  if (around.empty()) return std::nullopt;
  const Children ck = childrenOf(list);
  for (const Device* a : around) {
    std::optional<BlockSet> def = moduleDefinition(a->module);
    if (!def || def->devices.empty()) continue;
    const Children tk = childrenOf(def->devices);
    std::unordered_map<uint32_t, uint32_t> all{{def->devices.front()->id.value, a->id.value}};
    match(tk, ck, def->devices.front()->id.value, a->id.value, all);
    const Device* t = nullptr;  // the definition's block for `group`
    for (const auto& [ti, ci] : all)
      if (ci == group.value)
        for (const DevicePtr& d : def->devices)
          if (d->id.value == ti) t = d.get();
    if (t == nullptr || !isGroupDevice(*t)) continue;
    subtree(tk, t, plan.blocks);
    for (const Device* d : plan.blocks)
      if (const auto it = all.find(d->id.value); it != all.end()) plan.map.emplace(it->first, it->second);
    plan.def = std::move(*def);
    return plan;
  }
  return std::nullopt;
}

// The plan for module `loc` becoming `with` (its first device: the group).
Plan planSwap(const DeviceLoc& loc, BlockSet with) {
  Plan plan;
  plan.loc = loc;
  const Children tk = childrenOf(with.devices), ck = childrenOf(loc.track->devices);
  const Device* root = with.devices.front().get();
  plan.map.emplace(root->id.value, loc.device->id.value);
  match(tk, ck, root->id.value, loc.device->id.value, plan.map);
  subtree(tk, root, plan.blocks);
  plan.def = std::move(with);
  return plan;
}

// A wire's content without its id and its view-only route (CB.1) and tap.
bool sameWire(Wire a, Wire b) {
  a.id = b.id;
  a.route = b.route;
  a.tap = b.tap;
  return a == b;
}

// The edit that makes `group` what `plan` says, called `label`.
EditResult carryOut(const Project& p, IdSource& ids, DeviceId group, const Plan& plan, const char* label);

}  // namespace

bool canResetModule(const Project& p, DeviceId group) noexcept {
  const DeviceLoc l = findDevice(p, group);
  if (l.device == nullptr || !isGroupDevice(*l.device)) return false;
  if (hasModuleDefinition(l.device->module)) return true;  // (its own definition holds it)
  try {
    return planReset(p, group).has_value();
  } catch (...) {
    return false;
  }
}

EditResult resetModule(const Project& p, IdSource& ids, DeviceId group) {
  std::optional<Plan> plan = planReset(p, group);
  if (!plan) {
    const DeviceLoc l = findDevice(p, group);
    if (l.device == nullptr) return notFound("Reset to Default: device not found");
    return invalid(isGroupDevice(*l.device) ? "Reset to Default: no module definition holds this group"
                                            : "Reset to Default: only a module (a group) has a default");
  }
  return carryOut(p, ids, group, *plan, "Reset to Default");
}

EditResult swapModule(const Project& p, IdSource& ids, DeviceId group, BlockSet with, std::string* also) {
  const DeviceLoc l = findDevice(p, group);
  if (l.device == nullptr) return notFound("Hot-Swap: device not found");
  if (!isGroupDevice(*l.device) || l.device->module.empty()) return invalid("Hot-Swap: only a module takes a module's preset");
  if (with.empty() || !isGroupDevice(*with.devices.front()) || with.devices.front()->module != l.device->module)
    return invalid("Hot-Swap: this is another device's preset");
  return healed(p, ids, group, withStrokes(p, ids, group, carryOut(p, ids, group, planSwap(l, std::move(with)), "Hot-Swap Preset"), also));
}

namespace {

EditResult carryOut(const Project& p, IdSource& ids, DeviceId group, const Plan& plan, const char* label) {
  const Track& track = *plan.loc.track;
  const Device& g = *plan.loc.device;
  // The current blocks (the group and everything inside it).
  std::vector<const Device*> cur;
  subtree(childrenOf(track.devices), &g, cur);
  std::unordered_set<uint32_t> inCur;
  for (const Device* d : cur) inCur.insert(d->id.value);
  // Definition id → the id it gets: the matched block's, else a fresh one.
  std::unordered_map<uint32_t, DeviceId> to;
  std::vector<std::pair<DeviceId, DeviceId>> remap;
  for (const Device* d : plan.blocks) {
    const auto it = plan.map.find(d->id.value);
    const DeviceId id = it != plan.map.end() ? DeviceId{it->second} : ids.device();
    to.emplace(d->id.value, id);
    remap.emplace_back(d->id, id);
  }
  const auto mapped = [&](DeviceId id) {
    const auto it = to.find(id.value);
    return it != to.end() ? it->second : DeviceId{};
  };
  // The reset blocks: the definition's whole, ids mapped; the group keeps its own id, name, activation, kind, outer
  // group and definition key (its place in the circuit and what the user called it are not values).
  std::vector<DevicePtr> made;
  made.reserve(plan.blocks.size());
  for (const Device* d : plan.blocks) {
    auto x = std::make_shared<Device>(*d);
    x->id = mapped(d->id);
    if (d == plan.blocks.front()) {
      x->name = g.name;
      x->active = g.active;
      x->kind = g.kind;
      x->group = g.group;
      x->module = g.module;
      // (x->preset: the definition's, none, or the mark of the preset it becomes: PS.1)
    } else {
      x->group = mapped(d->group);
    }
    if (x->panel) x->panel = std::make_shared<const Panel>(remapPanel(*x->panel, remap));
    made.push_back(std::move(x));
  }
  // The cables inside: the definition's between its blocks, ids mapped (a cable the group already has, by its ends,
  // keeps its id and its route).
  const WireList& wires = wiresOf(p);
  const auto inside = [&](const Wire& w) {
    return inCur.count(w.from.value) != 0 && inCur.count(w.to.value) != 0 && !w.fromNoteSource() && !w.toMixer() &&
           !w.toRecordInput() && !w.fromMixerOut();
  };
  std::vector<const Wire*> had;
  for (const Wire& w : wires)
    if (inside(w)) had.push_back(&w);
  std::unordered_set<uint32_t> defIds;
  for (const Device* d : plan.blocks) defIds.insert(d->id.value);
  WireVec inner;
  size_t kept = 0;
  for (const Wire& w : plan.def.wires) {
    if (defIds.count(w.from.value) == 0 || defIds.count(w.to.value) == 0) continue;
    Wire c = w;
    c.from = mapped(w.from);
    c.to = mapped(w.to);
    c.id = {};
    for (const Wire* h : had)
      if (h->sameEnds(c)) {
        c.id = h->id;
        c.route = h->route;
        c.tap = h->tap;
        ++kept;
      }
    inner.push_back(std::move(c));
  }
  Edit e = makeEdit(label);
  e.devices.push_back(group);
  e.tracks.push_back(track.id);
  Batch& b = batchOf(e);
  // Only knobs moved (every block found, nothing else differs, the same cables): param writes, no compile.
  bool paramsOnly = made.size() == cur.size() && plan.map.size() == made.size() && kept == had.size() && kept == inner.size();
  if (paramsOnly) {
    std::unordered_map<uint32_t, const Device*> now;
    for (const Device* d : cur) now.emplace(d->id.value, d);
    for (const DevicePtr& x : made) {
      const Device& c = *now.at(x->id.value);
      Device same = *x;
      same.params = c.params;
      same.preset = c.preset;  // PS.1 (meta: written below)
      if (!(same == c)) paramsOnly = false;
    }
    for (const Wire& w : inner) {
      const auto it = std::find_if(had.begin(), had.end(), [&](const Wire* h) { return h->id == w.id; });
      if (it == had.end() || !sameWire(**it, w)) paramsOnly = false;
    }
    if (paramsOnly) {
      for (const DevicePtr& x : made) {
        const Device& c = *now.at(x->id.value);
        if (x->preset != c.preset) b.commands.push_back(SetDevicePreset{x->id, x->preset});
        if (x->params == c.params) continue;
        for (const DeviceValue& v : c.params)
          if (x->param(v.name) == nullptr) b.commands.push_back(SetDeviceParam{x->id, v.name, std::nullopt});
        for (const DeviceValue& v : x->params)
          if (const DeviceValue* o = c.param(v.name); o == nullptr || o->value != v.value)
            b.commands.push_back(SetDeviceParam{x->id, v.name, v.value});
      }
      return e;
    }
  }
  // Else one structural step: the group goes (with what is inside it and every cable touching them) and comes back
  // reset — the group at its place in the list, the blocks inside after it — with the cables inside and every cable
  // to the outside whose inside end is still there (same id, same everything).
  uint32_t before = 0;  // the blocks of the subtree listed before the group (its index once they are gone)
  for (uint32_t i = 0; i < plan.loc.index; ++i) before += inCur.count(track.devices[i]->id.value) != 0 ? 1u : 0u;
  b.commands.push_back(RemoveDevice{group});
  std::unordered_set<uint32_t> survive;
  for (const DevicePtr& x : made) survive.insert(x->id.value);
  for (size_t i = 0; i < made.size(); ++i)
    b.commands.push_back(AddDevice{track.id, made[i], i == 0 ? plan.loc.index - before : kAppend});
  for (Wire& w : inner) {
    if (!w.id.valid()) w.id = ids.wire();
    b.commands.push_back(AddWire{std::move(w)});
  }
  for (const Wire& w : wires) {
    if (inside(w)) continue;
    const bool fromIn = inCur.count(w.from.value) != 0, toIn = inCur.count(w.to.value) != 0;
    if (!fromIn && !toIn) continue;
    if ((fromIn && survive.count(w.from.value) == 0) || (toIn && survive.count(w.to.value) == 0)) continue;
    b.commands.push_back(AddWire{w});
  }
  return e;
}

}  // namespace

}  // namespace pq::doc::ops
