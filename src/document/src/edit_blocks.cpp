// GU.2: block sets — copy / paste of a subgraph, group presets (pq/document/edit_ops.h "block sets").
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/main_path.h"
#include "pq/document/edit_devices.h"
#include "pq/document/modules_eq.h"

namespace pq::doc {

bool operator==(const BlockSet& a, const BlockSet& b) noexcept {
  if (a.devices.size() != b.devices.size() || a.wires != b.wires) return false;
  for (size_t i = 0; i < a.devices.size(); ++i)
    if (!(*a.devices[i] == *b.devices[i])) return false;
  return std::equal(a.lanes.begin(), a.lanes.end(), b.lanes.begin(), b.lanes.end(), [](const LanePtr& x, const LanePtr& y) { return *x == *y; });
}

}  // namespace pq::doc

namespace pq::doc::ops {

using namespace detail;

namespace {

// The depth of `d` inside the groups of `list` (0: a top-level block of it). Bounded by kMaxGroupDepth.
// (FD.8: `index` is the list's — a walk of the list per level and block was a million steps for a Reverb.)
uint32_t depthIn(const DeviceIndex& index, const Device& d) {
  uint32_t depth = 0;
  const Device* at = &d;
  while (at->group.valid() && depth < kMaxGroupDepth) {
    const Device* g = index.find(at->group);
    if (g == nullptr) break;
    at = g;
    ++depth;
  }
  return depth;
}

}  // namespace

std::vector<size_t> detail::groupsFirst(const std::vector<DevicePtr>& devices, std::vector<uint32_t>* depthOut) {
  std::vector<uint32_t> depth(devices.size());
  const DeviceIndex index(devices);
  for (size_t i = 0; i < devices.size(); ++i) depth[i] = depthIn(index, *devices[i]);
  std::vector<size_t> order(devices.size());
  for (size_t i = 0; i < order.size(); ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return depth[a] < depth[b]; });
  if (depthOut != nullptr) *depthOut = std::move(depth);
  return order;
}

Result<BlockSet> copyBlocks(const Project& p, std::span<const DeviceId> devices) {
  BlockSet out;
  if (devices.empty()) return out;
  const Track* track = nullptr;
  std::unordered_set<uint32_t> picked;
  for (const DeviceId id : devices) {
    const DeviceLoc l = findDevice(p, id);
    if (l.device == nullptr) return notFound("Copy: device not found");
    if (track != nullptr && l.track != track) return invalid("Copy: the blocks are on different tracks");
    track = l.track;
    picked.insert(id.value);
    if (isGroupDevice(*l.device))
      for (const Device* m : groupMembersDeep(track->devices, id)) picked.insert(m->id.value);
  }
  // The set's top-level blocks first, then what is inside them, each in list order; a block whose group is not in the
  // set is a top-level block of the set (its tag cleared).
  std::unordered_set<uint32_t> inside;  // every device id of the set
  for (const bool top : {true, false})
    for (const DevicePtr& d : track->devices) {
      if (picked.count(d->id.value) == 0) continue;
      const bool isTop = !d->group.valid() || picked.count(d->group.value) == 0;
      if (isTop != top) continue;
      if (d->group.valid() && isTop) {
        auto c = std::make_shared<Device>(*d);
        c->group = {};
        out.devices.push_back(std::move(c));
      } else {
        out.devices.push_back(d);
      }
      inside.insert(d->id.value);
    }
  for (const Wire& w : wiresOf(p)) {
    if (w.fromNoteSource() || w.toMixer()) continue;  // (a track's own ends: not part of a block set)
    if (inside.count(w.from.value) == 0 || inside.count(w.to.value) == 0) continue;
    out.wires.push_back(w);
    if (w.chain) {  // AQ.4: a link between two members of a group that is not in the set is an ordinary cable of the set
      const auto terminal = [](const Device& d, std::string_view port, std::string_view own) { return isGroupDevice(d) && port == own; };
      const Device& a = *track->devices[static_cast<size_t>(track->deviceIndex(w.from))];
      const Device& b = *track->devices[static_cast<size_t>(track->deviceIndex(w.to))];
      if (!terminal(a, w.port, kGroupInPort) && !terminal(b, w.param, kGroupOutPort) && picked.count(a.group.value) == 0)
        out.wires.back().chain = false;
    }
  }
  // The lanes in a band of the EQ brush's: its strokes.
  std::unordered_set<uint32_t> painted;
  for (const DevicePtr& d : out.devices)
    if (d->setting(kBandStrokesSetting) != nullptr) {
      painted.insert(d->id.value);
      for (const Device* m : groupMembersDeep(track->devices, d->id)) painted.insert(m->id.value);
    }
  if (!painted.empty())
    for (const LanePtr& l : track->lanes) {
      const bool cable = l->param.kind == ParamKind::WireAmount;
      const auto in = [&](const Wire& w) { return w.id.value == l->param.owner && !w.mainLink() && painted.count(w.to.value) != 0; };
      if (cable ? std::any_of(out.wires.begin(), out.wires.end(), in) : isDeviceParamKind(l->param.kind) && painted.count(l->param.owner) != 0)
        out.lanes.push_back(l);
    }
  return out;
}

LanePtr detail::laneAgain(const AutomationLane& l, IdSource& ids, uint32_t owner) {
  auto c = std::make_shared<AutomationLane>(l);
  c->id = ids.lane();
  c->param.owner = owner;
  for (Breakpoint& b : c->points) b.id = ids.breakpoint();
  return c;
}

// GU.3: a panel's bindings (DeviceId) are rewritten here with the device ids — the one place a set's ids change.
BlockSet remapBlocks(const BlockSet& set, IdSource& ids, std::vector<std::pair<DeviceId, DeviceId>>* remapOut) {
  BlockSet out;
  std::vector<std::pair<DeviceId, DeviceId>> remap;
  for (const DevicePtr& d : set.devices) out.devices.push_back(cloneDevice(*d, ids, &remap));
  std::unordered_map<uint32_t, DeviceId> to;
  for (const auto& [a, b] : remap) to.emplace(a.value, b);
  auto mapped = [&](DeviceId id) {
    const auto it = to.find(id.value);
    return it != to.end() ? it->second : DeviceId{};
  };
  for (DevicePtr& d : out.devices)
    if (d->group.valid() || d->panel) {
      auto c = std::make_shared<Device>(*d);
      if (d->group.valid()) c->group = mapped(d->group);  // (a group outside the set: none — copyBlocks never leaves one)
      // GU.3: the panel's bindings follow the copies (a binding to a block outside the set keeps its id: apply's final
      // pass takes it off the pasted panel, which binds only what is inside its group).
      if (d->panel) c->panel = std::make_shared<const Panel>(remapPanel(*d->panel, remap));
      d = std::move(c);
    }
  std::unordered_map<uint32_t, WireId> cables;
  for (const Wire& w : set.wires) {
    const DeviceId a = mapped(w.from), b = mapped(w.to);
    if (!a.valid() || !b.valid()) continue;
    Wire c = w;
    c.id = ids.wire();
    c.from = a;
    c.to = b;
    if (!set.lanes.empty()) cables.emplace(w.id.value, c.id);
    out.wires.push_back(std::move(c));
  }
  for (const LanePtr& l : set.lanes) {
    const bool cable = l->param.kind == ParamKind::WireAmount;
    const auto it = cables.find(l->param.owner);
    const uint32_t owner = !cable ? mapped(DeviceId{l->param.owner}).value : it != cables.end() ? it->second.value : 0;
    if (owner != 0) out.lanes.push_back(laneAgain(*l, ids, owner));
  }
  if (remapOut != nullptr) remapOut->insert(remapOut->end(), remap.begin(), remap.end());
  return out;
}

EditResult pasteBlocks(const Project& p, IdSource& ids, TrackId track, const BlockSet& set, DeviceId intoGroup) {
  const Track* t = findTrackPtr(p, track);
  if (t == nullptr) return notFound("Paste: track not found");
  if (set.empty()) return invalid("Paste: nothing to paste");
  if (intoGroup.valid()) {
    const int32_t gi = t->deviceIndex(intoGroup);
    if (gi < 0 || !isGroupDevice(*t->devices[static_cast<size_t>(gi)]))
      return invalid("Paste: the capsule to paste into is not a group of this track");
  }
  std::vector<std::pair<DeviceId, DeviceId>> copies;
  BlockSet fresh = remapBlocks(set, ids, &copies);
  for (DevicePtr& d : fresh.devices) {
    if (!d->group.valid() && intoGroup.valid()) {
      auto c = std::make_shared<Device>(*d);
      c->group = intoGroup;
      d = std::move(c);
    }
  }
  std::vector<uint32_t> depth;
  const std::vector<size_t> order = groupsFirst(fresh.devices, &depth);
  Edit e = makeEdit(fresh.devices.size() == 1 ? "Paste Block" : "Paste Blocks");
  e.copies = std::move(copies);
  Batch& b = batchOf(e);
  for (const size_t i : order) {
    if (depth[i] == 0) e.devices.push_back(fresh.devices[i]->id);
    b.commands.push_back(AddDevice{track, fresh.devices[i], kAppend});
  }
  for (const size_t i : order)
    if (depth[i] != 0) e.devices.push_back(fresh.devices[i]->id);
  for (Wire& w : fresh.wires) {
    e.wires.push_back(w.id);
    b.commands.push_back(AddWire{std::move(w)});
  }
  for (LanePtr& l : fresh.lanes) b.commands.push_back(AddAutomationLane{track, std::move(l)});
  e.tracks.push_back(track);
  return e;
}

EditResult pasteBlocksAtNotes(const Project& p, IdSource& ids, TrackId track, const BlockSet& set) {
  EditResult pasted = pasteBlocks(p, ids, track, set);
  if (!pasted) return pasted;
  const Track* t = findTrackPtr(p, track);
  if (t->kind != TrackKind::Midi || !mainPath(p, *t).blocks.empty() || pasted->devices.empty()) return pasted;
  Steps k(p);
  PQ_DOC_TRY(k.add(pasted));
  PQ_DOC_TRY(splice(k, ids, track, pasted->devices.front(), 0));
  Edit e = std::move(*pasted);
  batchOf(e).commands = std::move(k.commands);
  return e;
}

}  // namespace pq::doc::ops
