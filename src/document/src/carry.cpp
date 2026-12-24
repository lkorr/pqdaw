// TB.9: copies that go into another project. See pq/document/carry.h.

#include "pq/document/carry.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <system_error>

#include "edit_common.h"
#include "pq/document/commands.h"
#include "pq/document/edit_notes.h"
#include "pq/document/pitch_resolve.h"
#include "pq/meta/registry.h"
#include "pq/meta/type.h"

namespace pq::doc {

namespace {

// The path as Windows compares it (either separator, any ASCII case).
std::string pathKeyOf(std::string_view path) {
  std::string k(path);
  for (char& c : k) c = c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  return k;
}

std::string_view nameOf(std::string_view key) {  // of a pathKeyOf
  const size_t at = key.rfind('/');
  return at == std::string_view::npos ? key : key.substr(at + 1);
}
std::filesystem::path pathOf(std::string_view utf8) { return std::filesystem::path(std::u8string(utf8.begin(), utf8.end())); }

const SampleResolution* resolutionOf(std::span<const SampleResolution> resolved, SampleId id) {
  const auto it = std::find_if(resolved.begin(), resolved.end(), [&](const SampleResolution& r) { return r.id == id; });
  return it != resolved.end() && !it->path.empty() ? &*it : nullptr;
}

// `name`, else "<name> (2)", "<name> (3)", …: the first that `taken` does not hold.
template <class Taken>
std::string freeName(const std::string& name, const Taken& taken) {
  std::string n = name;
  for (int k = 2; taken(n); ++k) n = name + " (" + std::to_string(k) + ")";
  return n;
}

template <class Mine>
std::vector<LanePtr> lanesWhere(const Project& p, const Mine& mine) {
  std::vector<LanePtr> out;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const LanePtr& l : t.lanes)
      if (mine(l->param) && !l->points.empty()) out.push_back(l);
  });
  std::sort(out.begin(), out.end(), [](const LanePtr& a, const LanePtr& b) { return a->param < b->param; });
  return out;
}

}  // namespace

std::vector<CarriedSample> carrySamples(const Project& p, std::span<const uint32_t> ids, std::span<const SampleResolution> resolved,
                                        std::string_view projectDir) {
  std::vector<CarriedSample> out;
  for (const uint32_t id : ids) {
    const SampleRef* r = findSample(p, SampleId{id});
    if (r == nullptr || std::any_of(out.begin(), out.end(), [&](const CarriedSample& c) { return c.ref.id == r->id; })) continue;
    CarriedSample c{*r, false};
    const SampleResolution* at = resolutionOf(resolved, r->id);
    c.ref.path = at != nullptr ? at->path : absoluteSamplePath(r->path, projectDir);
    out.push_back(std::move(c));
  }
  return out;
}

Result<AdoptedSamples> adoptSamples(const Project& target, IdSource& ids, std::span<const CarriedSample> carried,
                                    std::span<const SampleResolution> resolved, std::string_view projectDir,
                                    const std::function<Result<std::string>(const std::string& path)>& placeTake) {
  AdoptedSamples out;
  std::vector<std::pair<std::string, uint32_t>> adopted;  // the file → its entry here
  for (const CarriedSample& c : carried) {
    const std::string key = pathKeyOf(c.ref.path);
    if (const auto it = std::find_if(adopted.begin(), adopted.end(), [&](const auto& a) { return a.first == key; }); it != adopted.end()) {
      out.ids.emplace_back(c.ref.id.value, it->second);
      continue;
    }
    // The hash covers three windows of the file only: stems of one length that are silent there share it, so do takes. A
    // file must have the same name too (as in search(), samples.cpp); a take must be the very file (the paste before linked
    // it here): it is the only copy of a recording, never taken for another.
    const auto same = [&](const SampleRef& r) {
      const SampleResolution* at = resolutionOf(resolved, r.id);
      if (at == nullptr) return false;  // (missing here: the carried file is there, or no worse)
      const std::string here = pathKeyOf(at->path);
      if (here == key) return true;
      if (r.contentHash == 0 || r.contentHash != c.ref.contentHash || r.size != c.ref.size) return false;
      if (!c.take) return nameOf(here) == nameOf(key);
      std::error_code ec;
      return std::filesystem::equivalent(pathOf(at->path), pathOf(c.ref.path), ec) && !ec;
    };
    const SampleList& have = samplesOf(target);
    const auto it = std::find_if(have.begin(), have.end(), same);
    if (it != have.end()) {
      out.ids.emplace_back(c.ref.id.value, it->id.value);
      adopted.emplace_back(key, it->id.value);
      continue;
    }
    SampleRef r = c.ref;
    if (c.take) {
      Result<std::string> to = placeTake(c.ref.path);
      if (!to) return std::move(to).error();
      r.path = std::move(*to);
    }
    r.id = ids.sample();
    r.path = storedSamplePath(r.path, projectDir);
    out.ids.emplace_back(c.ref.id.value, r.id.value);
    adopted.emplace_back(key, r.id.value);
    out.added.push_back(std::move(r));
  }
  return out;
}

BlockSet rehomeBlocks(const BlockSet& set, const SampleMap& samples, uint32_t* unbound) {
  BlockSet out = set;
  for (DevicePtr& d : out.devices) {
    std::shared_ptr<Device> c;
    const auto change = [&]() -> Device& {
      if (!c) c = std::make_shared<Device>(*d);
      return *c;
    };
    if (d->meta) {
      std::shared_ptr<MetaMap> m;
      for (size_t i = 0; i < d->meta->size(); ++i) {
        const MetaInstance& in = (*d->meta)[i].instance;
        const meta::Type* t = meta::findType(in.type);
        if (t == nullptr || t->mapSamples == nullptr || t->sampleRefs == nullptr || in.data == nullptr) continue;
        SampleMap to;
        for (const uint32_t id : t->sampleRefs(*in.data)) {
          const auto it = std::find_if(samples.begin(), samples.end(), [&](const auto& s) { return s.first == id; });
          to.emplace_back(id, it != samples.end() ? it->second : 0u);  // (its table did not have it either: none)
        }
        meta::DataPtr data = t->mapSamples(*in.data, to);
        if (data == nullptr) continue;
        if (!m) m = std::make_shared<MetaMap>(*d->meta);
        (*m)[i].instance.data = std::move(data);
      }
      if (m) change().meta = std::move(m);
    }
    if (isBusDevice(*d) && busOf(*d).valid()) {
      std::erase_if(change().settings, [](const DeviceValue& s) { return s.name == kBusSetting; });
      if (unbound != nullptr) ++*unbound;
    }
    if (d->plugin && !d->plugin->state.empty()) {
      auto p = std::make_shared<PluginRef>(*d->plugin);
      p->state.clear();
      change().plugin = std::move(p);
    }
    if (c) d = std::move(c);
  }
  return out;
}

std::vector<LanePtr> curvesOf(const Project& p, GrooveId g) {
  return lanesWhere(p, [&](const ParamRef& r) { return isGrooveParamKind(r.kind) && r.owner == g.value; });
}

std::vector<LanePtr> curvesOf(const Project& p, TuningId t) {
  const TuningSlot* s = findTuning(p, t);
  if (s == nullptr || !hasTuningSignal(s->def)) return {};  // (AddAutomationLane refuses them too)
  return lanesWhere(p, [&](const ParamRef& r) { return isTuningParamKind(r.kind) && r.owner == t.value; });
}

bool equalCurves(std::span<const LanePtr> a, std::span<const LanePtr> b) noexcept {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const LanePtr& x, const LanePtr& y) {
    return x->param.kind == y->param.kind && x->param.target == y->param.target &&
           std::equal(x->points.begin(), x->points.end(), y->points.begin(), y->points.end(), [](const Breakpoint& p, const Breakpoint& q) {
             return p.tick == q.tick && p.value == q.value && p.curve == q.curve;
           });
  });
}

std::vector<Command> curvesAgain(IdSource& ids, std::span<const LanePtr> curves, uint32_t owner, TrackId on) {
  std::vector<Command> out;
  for (const LanePtr& l : curves) {
    auto lane = std::make_shared<AutomationLane>(*l);
    lane->id = ids.lane();
    lane->param.owner = owner;
    for (Breakpoint& b : lane->points) b.id = ids.breakpoint();  // (rising: points on one tick keep their order)
    out.push_back(AddAutomationLane{on, std::move(lane)});
  }
  return out;
}

bool playsAs(const Project& p, TuningId id, const TuningSlot& t, std::span<const LanePtr> curves) {
  const TuningSlot* s = findTuning(p, id);
  return s != nullptr && s->def == t.def && equalCurves(curvesOf(p, id), curves);
}

AdoptedTuning adoptTuning(const Project& target, IdSource& ids, const TuningSlot& t, std::span<const LanePtr> curves) {
  const TuningSlot* same = nullptr;
  for (const TuningSlotPtr& s : *target.tunings)
    if ((same == nullptr || (same->name != t.name && s->name == t.name)) && playsAs(target, s->id, t, curves)) same = s.get();
  if (same != nullptr) return {same->id, std::nullopt};
  TuningSlot slot = t;
  slot.id = ids.tuning();
  slot.name = freeName(t.name, [&](const std::string& n) {
    return std::any_of(target.tunings->begin(), target.tunings->end(), [&](const TuningSlotPtr& s) { return s->name == n; });
  });
  return {slot.id, std::move(slot)};
}

ops::EditResult ops::adoptGroove(const Project& target, IdSource& ids, const GrooveSlot& g, std::span<const LanePtr> curves,
                                 std::span<const TrackId> tracks, bool link, std::string label) {
  if (link)
    for (const GrooveSlotPtr& s : *target.grooves)
      if (s->enabled == g.enabled && s->sections == g.sections && equalCurves(curvesOf(target, s->id), curves))
        return assignGroove(target, tracks, GrooveAssignment::mainGroove(s->id), std::move(label));
  GrooveSlot slot = g;
  slot.id = ids.groove();
  slot.name = g.id == kMasterGrooveId ? nextGrooveName(target) : freeName(g.name, [&](const std::string& n) {
    return std::any_of(target.grooves->begin(), target.grooves->end(), [&](const GrooveSlotPtr& s) { return s->name == n; });
  });
  Edit e = detail::makeEdit(std::move(label));
  e.grooves.push_back(slot.id);
  const GrooveAssignment use = GrooveAssignment::mainGroove(slot.id);
  detail::batchOf(e).commands.push_back(AddGroove{std::move(slot)});
  for (const TrackId t : tracks) {
    if (!findTrack(target, t)) return Error{ErrorCode::NotFound, "track not found", {}};
    detail::batchOf(e).commands.push_back(SetTrackGroove{t, use});
    e.tracks.push_back(t);
  }
  if (!tracks.empty())
    for (Command& c : curvesAgain(ids, curves, use.main.value, tracks.front())) detail::batchOf(e).commands.push_back(std::move(c));
  return e;
}

Result<Snapshot> withSamples(const Snapshot& p, std::span<const SampleRef> added) {
  Snapshot at = p;
  for (const SampleRef& r : added) {
    ChangeSet cs;
    Result<Snapshot> next = apply(at, Command{AddSample{r}}, cs);
    if (!next) return std::move(next).error();
    at = std::move(*next);
  }
  return at;
}

ops::Edit ops::withSamplesFirst(Edit edit, std::span<const SampleRef> added) {
  std::vector<Command> first;
  for (const SampleRef& r : added) first.push_back(Command{AddSample{r}});
  std::vector<Command>& all = ops::detail::batchOf(edit).commands;
  all.insert(all.begin(), std::make_move_iterator(first.begin()), std::make_move_iterator(first.end()));
  return edit;
}

}  // namespace pq::doc
