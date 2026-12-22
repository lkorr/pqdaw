// MX.19 (docs/plans/MX.md "MX.19"; pq/engine/project_program.h "State reset"): Reset — a block's running state back
// to what a fresh compile starts with, without the compile. The document side names WHAT: the block, every block
// inside it at any depth (a group's members: a Math module's inner modules, its letters' sides) and every cable ending
// at one of them (a cable's own nodes: a z^-1 that closes a loop, a modulated param's smoother), as document entity
// ids. The compile side names WHERE: each node of a unit's scheduled patch whose call path leaves the block's track
// patch through a node made from one of those entities (a device's call `d<id>`, a cable's nodes; lower.h nodeIdFor /
// nodeEntity; a lane copy of a replicated group counts as the block it copies) gives its state key. DOWNSTREAM keys: every
// node those reach in the same unit, and in every unit reading a bus the block's units (or one already downstream)
// write — group returns, sends, the master — every node its root `in bus<k>` of such a bus reaches; a unit resets them
// only while its own output is non-finite. The program resets the keys' entries in the image each unit runs, at its
// next block, inside the unit's own task.
// Threads: the request is made on the UI thread (it reads current_); the keys are found and handed over under
// compileMutex_ (the compiler's units must be the program's: never while compile results wait to be published), at
// once when the compile path is free, else by the next drainDeferred.

#include <algorithm>
#include <iterator>
#include <string>
#include <unordered_map>

#include "pq/app/project_link.h"
#include "pq/engine/project_compile.h"
#include "pq/engine/project_program.h"

namespace pq::app {

ProjectLink::ResetRequest ProjectLink::resetRequest(uint32_t deviceId) const {  // UI thread
  ResetRequest r;
  if (!current_) return r;
  const doc::Project& p = *current_;
  const doc::DeviceLoc loc = doc::findDevice(p, doc::DeviceId{deviceId});
  if (loc.device == nullptr || loc.track == nullptr) return r;
  r.track = loc.track->id.value;
  r.entities.push_back(deviceId);
  for (const doc::Device* d : doc::groupMembersDeep(loc.list(), loc.device->id)) r.entities.push_back(d->id.value);
  std::sort(r.entities.begin(), r.entities.end());
  std::vector<uint32_t> wires;
  for (const doc::Wire& w : doc::wiresOf(p))
    if (w.to.valid() && std::binary_search(r.entities.begin(), r.entities.end(), w.to.value)) wires.push_back(w.id.value);
  r.entities.insert(r.entities.end(), wires.begin(), wires.end());
  std::sort(r.entities.begin(), r.entities.end());
  return r;
}

std::vector<ProjectLink::ResetKeys> ProjectLink::resetKeysLocked(const ResetRequest& r) const {
  std::vector<ResetKeys> out;
  if (!compiler_ || !lowered_ || r.entities.empty()) return out;
  const doc::LoweredProject& lp = *lowered_;
  const graph::ProjectPartition& part = compiler_->partition();
  const uint32_t base = lp.replicaBase, helpers = lp.replicaHelperBase;
  auto wanted = [&](uint32_t nodeId) {
    uint32_t entity = 0, slot = 0;
    if (!doc::nodeEntity(nodeId, entity, slot)) return false;
    if (base != 0 && entity >= base && entity < helpers) entity %= base;  // a lane copy: the block it copies
    return std::binary_search(r.entities.begin(), r.entities.end(), entity);
  };
  constexpr uint32_t kOut = 0xFFFFFFFFu;
  // Per unit: its scheduled patch's nodes of the block (`seed`), found track by track.
  struct Found {
    uint32_t unit;
    const graph::TypedPatch* tp;
    std::vector<uint8_t> seed;
  };
  std::vector<Found> found;
  for (uint32_t t = 0; t < lp.trackIds.size() && t < lp.patches.size() && t < part.unitOf.size(); ++t) {
    if (lp.trackIds[t].value != r.track || !lp.patches[t]) continue;  // (Resampling shadows repeat the track: theirs too)
    const uint32_t u = part.unitOf[t];
    if (u >= compiler_->numUnits()) continue;
    const engine::CompiledUnit& cu = compiler_->unit(u);
    if (!cu.schedule || !cu.typed) continue;
    const graph::TypedPatch& tp = cu.schedule->rewritten ? *cu.schedule->rewritten : *cu.typed;
    const graph::Patch* trackPatch = &lp.patches[t]->patch;
    const std::vector<graph::InstanceInfo>& inst = tp.instances;
    // Per instance: the track-patch node its call path leaves the track patch by (a device's call; the track's own
    // instance: its nodes' own ids, below), kOut outside this track. Only the track patch is dereferenced (the lowering
    // holds it; library and unit patches may be gone, as in readDeviceCosts).
    uint32_t trackInst = kOut;
    for (uint32_t i = 1; i < inst.size(); ++i)
      if (inst[i].parent == 0 && inst[i].patch == trackPatch) trackInst = i;
    if (trackInst == kOut) continue;
    std::vector<uint32_t> callId(inst.size(), kOut);
    callId[trackInst] = 0;
    for (uint32_t i = 1; i < inst.size(); ++i) {
      uint32_t j = i, below = kOut;
      for (uint32_t depth = 0; j != 0 && j != trackInst && j < inst.size() && depth < 64; ++depth) {
        below = j;
        j = inst[j].parent;
      }
      if (j != trackInst || below == kOut) continue;
      const uint32_t call = inst[below].callNode;
      if (call < trackPatch->nodeCount()) callId[i] = trackPatch->node(call).id.value;
    }
    auto it = std::find_if(found.begin(), found.end(), [&](const Found& f) { return f.unit == u; });
    if (it == found.end()) it = found.insert(found.end(), Found{u, &tp, std::vector<uint8_t>(tp.patch.nodeCount(), 0)});
    const size_t nn = std::min({static_cast<size_t>(tp.patch.nodeCount()), tp.origin.size(), tp.stateKey.size()});
    for (size_t n = 0; n < nn; ++n) {
      const graph::NodeOrigin& o = tp.origin[n];
      if (o.instance >= inst.size() || callId[o.instance] == kOut) continue;
      uint32_t id = callId[o.instance];
      if (o.instance == trackInst) id = o.node < trackPatch->nodeCount() ? trackPatch->node(o.node).id.value : 0u;
      if (wanted(id)) it->seed[n] = 1;
    }
  }
  // One unit's keys: its seed nodes' (own) and every other node they reach (downstream) — along the unit's wires and
  // through a state two nodes share (a split z1 / delay line: write and read are two nodes of one key; a loop goes on
  // from the read).
  auto keysOf = [](uint32_t unit, const graph::TypedPatch& tp, const std::vector<uint8_t>& seed) {
    const size_t nn = std::min({static_cast<size_t>(tp.patch.nodeCount()), tp.origin.size(), tp.stateKey.size(), seed.size()});
    std::vector<std::vector<uint32_t>> next(nn);
    for (const graph::Wire& w : tp.patch.wires())
      if (w.from.node < nn && w.to.node < nn) next[w.from.node].push_back(w.to.node);
    std::unordered_map<uint64_t, std::vector<uint32_t>> byKey;
    for (uint32_t n = 0; n < nn; ++n) byKey[tp.stateKey[n]].push_back(n);
    std::vector<uint8_t> reached(nn, 0);
    std::vector<uint32_t> stack;
    for (uint32_t n = 0; n < nn; ++n)
      if (seed[n] != 0) reached[n] = 1, stack.push_back(n);
    while (!stack.empty()) {
      const uint32_t n = stack.back();
      stack.pop_back();
      auto visit = [&](uint32_t m) {
        if (reached[m] == 0) reached[m] = 1, stack.push_back(m);
      };
      for (const uint32_t m : next[n]) visit(m);
      for (const uint32_t m : byKey[tp.stateKey[n]]) visit(m);
    }
    ResetKeys k;
    k.unit = unit;
    return std::make_pair(std::move(k), std::move(reached));
  };
  auto finish = [](ResetKeys& k) {
    for (std::vector<uint64_t>* v : {&k.own, &k.downstream}) {
      std::sort(v->begin(), v->end());
      v->erase(std::unique(v->begin(), v->end()), v->end());
    }
  };
  // Buses the block's signal may have reached: whatever its units write, then (below) whatever the units reading them
  // write, and so on (group returns, sends, the master).
  std::vector<std::string> polluted;
  std::vector<uint8_t> handled(compiler_->numUnits(), 0);
  for (const Found& f : found) {
    const graph::TypedPatch& tp = *f.tp;
    auto [k, reached] = keysOf(f.unit, tp, f.seed);
    for (size_t n = 0; n < reached.size(); ++n)
      if (f.seed[n] != 0) k.own.push_back(tp.stateKey[n]);
    std::sort(k.own.begin(), k.own.end());
    for (size_t n = 0; n < reached.size(); ++n)
      if (reached[n] != 0 && f.seed[n] == 0 && !std::binary_search(k.own.begin(), k.own.end(), tp.stateKey[n]))
        k.downstream.push_back(tp.stateKey[n]);
    finish(k);
    handled[f.unit] = 1;
    const engine::CompiledUnit& cu = compiler_->unit(f.unit);
    polluted.insert(polluted.end(), cu.writeKeys.begin(), cu.writeKeys.end());
    if (!k.own.empty()) out.push_back(std::move(k));
  }
  // Downstream units: in each, every node its root `in bus<k>` of a polluted bus reaches — reset by the unit itself only
  // while its own output is non-finite (ProjectProgram "State reset"), so a healthy return or master keeps its state.
  for (bool more = !found.empty(); more;) {
    more = false;
    std::sort(polluted.begin(), polluted.end());
    polluted.erase(std::unique(polluted.begin(), polluted.end()), polluted.end());
    for (uint32_t v = 0; v < compiler_->numUnits(); ++v) {
      if (handled[v] != 0) continue;
      const engine::CompiledUnit& cu = compiler_->unit(v);
      if (!cu.schedule || !cu.typed) continue;
      std::vector<std::string> names;  // its root ins of a polluted bus ("bus<k>")
      for (const auto& [num, key] : cu.busNumbers)
        if (std::binary_search(polluted.begin(), polluted.end(), key)) names.push_back("bus" + std::to_string(num));
      if (names.empty()) continue;
      const graph::TypedPatch& tp = cu.schedule->rewritten ? *cu.schedule->rewritten : *cu.typed;
      std::vector<uint8_t> seed(tp.patch.nodeCount(), 0);
      bool any = false;
      for (uint32_t n = 0; n < tp.patch.nodeCount() && n < tp.origin.size(); ++n)
        if (tp.origin[n].instance == 0 && tp.patch.node(n).kind == graph::NodeKind::Input &&
            std::find(names.begin(), names.end(), tp.patch.nodeName(n)) != names.end())
          seed[n] = 1, any = true;
      if (!any) continue;
      handled[v] = 1;
      more = true;
      auto [k, reached] = keysOf(v, tp, seed);
      for (size_t n = 0; n < reached.size(); ++n)
        if (reached[n] != 0) k.downstream.push_back(tp.stateKey[n]);
      finish(k);
      polluted.insert(polluted.end(), cu.writeKeys.begin(), cu.writeKeys.end());
      if (!k.downstream.empty()) out.push_back(std::move(k));
    }
  }
  return out;
}

bool ProjectLink::drainResets() {  // compileMutex_ held
  std::vector<ResetRequest> queue;
  {
    std::lock_guard lock(mutex_);
    queue.swap(resetQueue_);
  }
  if (queue.empty()) return true;
  std::vector<ResetRequest> left;
  engine::ProjectProgram* program = engine_ ? engine_->program() : nullptr;
  for (ResetRequest& r : queue) {
    if (program == nullptr || continueNone_) continue;  // nothing runs, or (BR22.M) the next compile makes every unit new
    if (!deferred_.empty() || program->topologyPending()) {  // the compiler's units are not the program's yet
      left.push_back(std::move(r));
      continue;
    }
    bool retry = false;
    for (const ResetKeys& k : resetKeysLocked(r))
      if (auto st = program->resetState(k.unit, k.own, k.downstream); !st.ok()) retry = retry || st.error().code == ErrorCode::Overflow;
    if (retry) left.push_back(std::move(r));  // (a unit that took it already takes it again: the same fresh state)
  }
  if (left.empty()) return true;
  std::lock_guard lock(mutex_);
  resetQueue_.insert(resetQueue_.begin(), std::make_move_iterator(left.begin()), std::make_move_iterator(left.end()));
  return false;
}

bool ProjectLink::resetDeviceState(uint32_t deviceId) {  // UI thread
  ResetRequest r = resetRequest(deviceId);
  if (r.entities.empty() || !engine_ || engine_->program() == nullptr) return false;
  {
    std::lock_guard lock(mutex_);
    resetQueue_.push_back(std::move(r));
  }
  std::unique_lock compileLock(compileMutex_, std::try_to_lock);
  if (compileLock.owns_lock() && drainResets()) return true;
  anyDeferred_.store(true, std::memory_order_release);  // the next drain hands it over
  {
    std::lock_guard lock(mutex_);
    cv_.notify_all();
  }
  return true;
}

std::vector<ProjectLink::ResetKeys> ProjectLink::resetKeys(uint32_t deviceId) {  // UI thread (tests)
  const ResetRequest r = resetRequest(deviceId);
  std::lock_guard lock(compileMutex_);
  return resetKeysLocked(r);
}

}  // namespace pq::app
