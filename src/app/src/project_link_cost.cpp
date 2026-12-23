// Per-device CPU cost for the project patch view (T4.13; QUESTIONS Q134 item 8): one engine::CostMeter per unit
// schedule, bound to every image of that schedule (the interpreter's and the JIT's) when it is published, and the
// T4.5 region → node attribution (views::circuit::attributeCost) run per member track, so each device call `d<id>`
// of a track gets its whole instance's ns per sample. See pq/app/project_link.h.
// Lifetime (M4 review H2): every image bound to a meter holds it (UnitImage::keepAlive, released by the program's epoch
// reclaimer once the audio thread can no longer run that image), so a meter is never freed while an image may write
// it, however long an edit is held for its JIT image (interpretBudget). The link's map drops its own reference, and the
// schedule with it, at the first compile after no image holds the meter any more (AQ.17: that used to happen only while
// the cost labels were read, so every edit kept its old schedules and 64 KB meters for the rest of the session).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

#include "pq/app/project_link.h"
#include "pq/app/steady_cost.h"
#include "pq/engine/inspect.h"
#include "pq/views/circuit/patch_editor.h"
#include "pq/views/circuit/probes.h"

namespace pq::app {

namespace {
uint64_t tagOf(const graph::Schedule* s) noexcept { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(s)); }
}  // namespace

struct ProjectLink::CostState {
  // Meters outlive every image bound to them (an image reads its meter's flag each block, also while retired and
  // fading): each image holds its meter (bindCost's return value goes to UnitImage::keepAlive). The map keeps one
  // reference so a later image of the same schedule gets the same meter and setCostMetering reaches every live one.
  struct Meter {
    std::shared_ptr<const graph::Schedule> schedule;  // keeps the key's address from being reused
    std::shared_ptr<engine::CostMeter> meter;
  };
  std::unordered_map<const graph::Schedule*, Meter> meters;  // compileMutex_
  bool on = false;                                           // compileMutex_
  // Attribution of a unit schedule (UI thread, under compileMutex_).
  struct Attribution {
    std::shared_ptr<const graph::Schedule> schedule;
    views::circuit::PatchEditor::PlayedProgram played;
    std::vector<uint32_t> tracks;  // member track ids (the root's instances)
  };
  std::unordered_map<const graph::Schedule*, Attribution> attribution;
  std::unordered_map<uint32_t, float> deviceNs;  // device id → the last reading (UI thread)
  // AF.1 (UI thread): readTrackCosts.
  std::vector<TrackCost> tracks;
  std::unordered_map<uint32_t, SteadyCost> steady;  // by track id
  engine::ProjectProgram::Costs read;
  uint64_t blocks = 0;
  std::chrono::steady_clock::time_point at{};
};

void ProjectLink::CostStateDeleter::operator()(CostState* s) const noexcept { delete s; }
ProjectLink::CostState* ProjectLink::newCostState() { return new CostState; }

// Compile path / JIT delivery, compileMutex_ held: before `image` is published.
std::shared_ptr<const void> ProjectLink::bindCost(engine::ProgramImage& image,
                                                  const std::shared_ptr<const graph::Schedule>& schedule) {
  if (!schedule) return nullptr;
  // The meters only this map holds: their images are gone (every image is bound here, under compileMutex_).
  std::erase_if(cost_->meters, [&](const auto& e) { return e.first != schedule.get() && e.second.meter.use_count() == 1; });
  CostState::Meter& m = cost_->meters[schedule.get()];
  if (!m.meter) {
    m.meter = std::make_shared<engine::CostMeter>();
    m.schedule = schedule;
    m.meter->setEnabled(cost_->on);
  }
  m.meter->setTag(tagOf(schedule.get()));
  (void)image.bindInspect(engine::InspectBinding{{}, m.meter.get()});
  return m.meter;  // held by the image (UnitImage::keepAlive) for as long as it can run
}

void ProjectLink::setCostMetering(bool on) {
  std::lock_guard lock(compileMutex_);
  cost_->on = on;
  for (auto& [s, m] : cost_->meters) m.meter->setEnabled(on);
  if (on) return;
  cost_->deviceNs.clear();
  cost_->attribution.clear();  // (each holds its schedule)
}

size_t ProjectLink::costMeters() {
  std::lock_guard lock(compileMutex_);
  return cost_->meters.size();
}

std::span<const ProjectLink::TrackCost> ProjectLink::readTrackCosts() {
  CostState& cs = *cost_;
  std::unique_lock lock(compileMutex_, std::try_to_lock);
  const engine::ProjectProgram* program = engine_->program();
  if (!lock.owns_lock() || program == nullptr || !compiler_ || !lowered_ || !deferred_.empty()) return cs.tracks;
  program->readCosts(cs.read);
  const auto now = std::chrono::steady_clock::now();
  const graph::ProjectPartition& part = compiler_->partition();
  if (cs.read.blocks == cs.blocks || cs.read.units.size() != part.units.size()) {
    cs.at = now;  // nothing ran since: the last values stand
    return cs.tracks;
  }
  const double dt = std::min(std::chrono::duration<double>(now - cs.at).count(), 1.0);
  const auto mix = static_cast<float>(1.0 - std::exp(-dt / kTrackCostSeconds));
  cs.at = now;
  cs.blocks = cs.read.blocks;
  std::vector<TrackCost> next;
  for (size_t i = 0; i < lowered_->trackIds.size() && i < part.unitOf.size(); ++i) {
    const uint32_t u = part.unitOf[i];
    if (u >= part.units.size()) continue;
    const auto members = static_cast<uint32_t>(part.units[u].tracks.size());
    const float c = cs.read.units[u] / static_cast<float>(std::max(members, 1u));
    const doc::TrackId id = lowered_->trackIds[i];
    if (i >= lowered_->ownTracks && lowered_->ownTracks != 0)
      if (const auto it = std::find_if(next.begin(), next.end(), [&](const TrackCost& t) { return t.track == id; }); it != next.end()) {
        it->percent += c;
        continue;
      }
    next.push_back({id, c, members});
  }
  std::vector<float> raw;
  for (const TrackCost& t : next) raw.push_back(t.percent);
  for (TrackCost& t : next)
    if (const auto it = std::find_if(cs.tracks.begin(), cs.tracks.end(), [&](const TrackCost& o) { return o.track == t.track; }); it != cs.tracks.end())
      t.percent = it->percent + mix * (t.percent - it->percent);
  std::unordered_map<uint32_t, SteadyCost> steady;
  for (size_t i = 0; i < next.size(); ++i) {
    const auto it = cs.steady.find(next[i].track.value);
    SteadyCost s = it != cs.steady.end() ? it->second : SteadyCost{};
    s.add(raw[i], dt);
    next[i].steady = s.value();
    steady.emplace(next[i].track.value, s);
  }
  cs.steady = std::move(steady);
  cs.tracks = std::move(next);
  return cs.tracks;
}

bool ProjectLink::costLive() const noexcept { return signalLive(false); }  // KB.3: and just after activity

void ProjectLink::readDeviceCosts(std::span<const doc::DeviceId> devices, std::span<float> out) {
  for (float& f : out) f = -1.0f;
  std::unique_lock lock(compileMutex_, std::try_to_lock);  // a compile in progress: this poll shows the last readings
  if (lock.owns_lock() && cost_->on && compiler_ && lowered_) {
    CostState& cs = *cost_;
    // Patches whose nodes may be read: the current lowering's track patches and the device library's patches (a unit
    // patch and the composition's identity helper are gone once composed).
    std::unordered_map<const graph::Patch*, uint32_t> trackOf;
    for (size_t i = 0; i < lowered_->patches.size(); ++i) trackOf[&lowered_->patches[i]->patch] = lowered_->trackIds[i].value;
    std::unordered_set<const graph::Patch*> library;
    for (const graph::SubcircuitRef& r : devices_->signatures())
      if (const graph::Patch* p = devices_->library().find(r.patch)) library.insert(p);
    // TMM.3: the meta-module expansions and specialised device roots, held alive by the lowering.
    if (lowered_->metaPatches)
      for (const graph::Patch& p : lowered_->metaPatches->patches) library.insert(&p);
    auto alive = [&](const graph::Patch* p) { return p != nullptr && (trackOf.count(p) != 0 || library.count(p) != 0); };
    // Device ids by their call's NodeId, per track.
    std::unordered_map<uint64_t, uint32_t> deviceOf;  // (track id << 32 | call NodeId) → device id
    if (current_)
      doc::forEachDevice(*current_, [&](const doc::Device& d, const doc::Track& t) {  // T4.8: inside racks too
        deviceOf[(uint64_t{t.id.value} << 32) | doc::nodeIdFor(doc::NodeRole::Device, d.id.value, 0)] = d.id.value;
      });
    std::unordered_set<const graph::Schedule*> running;
    for (uint32_t u = 0; u < compiler_->numUnits(); ++u) {
      const engine::CompiledUnit& cu = compiler_->unit(u);
      if (!cu.schedule || !cu.typed) continue;
      running.insert(cu.schedule.get());
      const auto mit = cs.meters.find(cu.schedule.get());
      if (mit == cs.meters.end()) continue;
      engine::CostMeter::Reading r;
      if (!mit->second.meter->read(r) || r.tag != tagOf(cu.schedule.get())) continue;
      CostState::Attribution& a = cs.attribution[cu.schedule.get()];
      if (a.schedule != cu.schedule) {  // first reading of this schedule: what plays, in NodeIds
        a = {};
        a.schedule = cu.schedule;
        const graph::TypedPatch& scheduled = cu.schedule->rewritten ? *cu.schedule->rewritten : *cu.typed;
        views::circuit::PatchEditor::PlayedProgram& pp = a.played;
        pp.generation = tagOf(cu.schedule.get());
        pp.schedule = *cu.schedule;
        const std::vector<graph::InstanceInfo>& inst = scheduled.instances;
        for (size_t i = 0; i < inst.size(); ++i) {
          pp.instanceParent.push_back(inst[i].parent);
          graph::NodeId call{};
          if (inst[i].parent == 0) {  // a member track: its call's NodeId is its id (graph::composeUnit)
            if (const auto t = trackOf.find(inst[i].patch); t != trackOf.end()) {
              call = graph::NodeId{t->second};
              a.tracks.push_back(t->second);
            }
          } else if (inst[i].parent < inst.size() && alive(inst[inst[i].parent].patch) &&
                     inst[i].callNode < inst[inst[i].parent].patch->nodeCount()) {
            call = inst[inst[i].parent].patch->node(inst[i].callNode).id;
          }
          pp.instanceCall.push_back(call);
        }
        const size_t nn = scheduled.patch.nodeCount();
        pp.nodeInstance.assign(nn, graph::kNone);
        pp.nodeSource.assign(nn, graph::NodeId{});
        pp.nodeWhat.assign(nn, graph::NodeOrigin::What::Node);
        for (size_t n = 0; n < nn && n < scheduled.origin.size(); ++n) {
          const graph::NodeOrigin& o = scheduled.origin[n];
          pp.nodeInstance[n] = o.instance;
          pp.nodeWhat[n] = o.what;
          if (o.instance < inst.size() && alive(inst[o.instance].patch) && o.node < inst[o.instance].patch->nodeCount())
            pp.nodeSource[n] = inst[o.instance].patch->node(o.node).id;
        }
      }
      views::circuit::PatchPlayer::CostReading cr;
      cr.generation = a.played.generation;
      cr.totalNsPerFrame = r.totalNsPerFrame;
      cr.regionNsPerFrame = r.regionNsPerFrame;
      cr.units = r.units;
      for (const uint32_t track : a.tracks) {
        views::circuit::CostMap map;
        const graph::NodeId path[1] = {graph::NodeId{track}};
        if (!views::circuit::attributeCost(a.played, cr, path, map)) continue;
        for (const views::circuit::CostMap::Entry& e : map.nodes)
          if (const auto d = deviceOf.find((uint64_t{track} << 32) | e.node.value); d != deviceOf.end())
            cs.deviceNs[d->second] = static_cast<float>(e.ns);
      }
    }
    // Schedules that stopped running: their attribution goes now; the map's reference to their meter once no image
    // holds it any more (use_count 1: only the map; images are bound under compileMutex_, which this holds, and only
    // from the map, so the count cannot rise again). Dropping it earlier would be safe too (the images hold it), but
    // this way a held edit's old image, which still plays, keeps following setCostMetering.
    for (auto it = cs.attribution.begin(); it != cs.attribution.end();)
      it = running.count(it->first) ? std::next(it) : cs.attribution.erase(it);
    for (auto it = cs.meters.begin(); it != cs.meters.end();)
      it = running.count(it->first) == 0 && it->second.meter.use_count() == 1 ? cs.meters.erase(it) : std::next(it);
  }
  for (size_t i = 0; i < devices.size() && i < out.size(); ++i)
    if (const auto it = cost_->deviceNs.find(devices[i].value); it != cost_->deviceNs.end()) out[i] = it->second;
}

}  // namespace pq::app
