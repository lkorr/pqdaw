// DY.2: cable sources — what a sidechain picker offers and its one-step rewire (pq/document/edit_ops.h "Cable sources").
#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "edit_common.h"
#include "pq/document/main_path.h"
#include "pq/document/wire_types.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

Wire sourceEnd(DeviceId from) {
  Wire w;
  w.from = from;
  w.port = std::string(kMainPort);
  return w;
}

// `param` as a wire into `input` names it (its main input: kMainPort).
std::string canonicalParam(const Project& p, const DeviceLibrary* lib, DeviceId input, std::string_view param) {
  Wire w;
  w.to = input;
  w.param = std::string(param);
  return canonicalWire(p, std::move(w), lib).param;
}

// BR21.G: the earlier points of the target's own chain: its track's Pre, the path's blocks before the one that holds the
// target.
void ownSources(const Project& p, const MainLinks& links, const DeviceLoc& loc, std::vector<CableSource>& out) {
  const Track& t = *loc.track;
  const MainPath path = mainPath(t, links);
  size_t at = path.blocks.size();  // the path block holding the target (itself, or a group around it)
  for (const Device* d = loc.device; d != nullptr && at == path.blocks.size();) {
    for (size_t i = 0; i < path.blocks.size(); ++i)
      if (path.blocks[i]->id == d->id) at = i;
    d = d->group.valid() ? findDevice(p, d->group).device : nullptr;
  }
  if (at < path.blocks.size()) {
    CableSource pre;
    pre.track = t.id;
    pre.own = true;
    bool havePre = true;
    if (t.kind == TrackKind::Midi) {
      havePre = at > 0;  // (its own signal is the instrument's output: only when the target plays after it)
      if (havePre) pre.ends = sourceEnd(path.blocks.front()->id);
    } else {
      pre.ends.noteSource = t.id;
      pre.ends.port = std::string(kMainPort);
    }
    if (havePre && t.kind != TrackKind::Master) out.push_back(pre);
    for (size_t i = t.kind == TrackKind::Midi ? 1 : 0; i < at; ++i) {
      CableSource s;
      s.track = t.id;
      s.own = true;
      s.block = path.blocks[i]->id;
      s.ends = sourceEnd(path.blocks[i]->id);
      out.push_back(std::move(s));
    }
  }
}

thread_local uint64_t cableReads = 0;  // cableSourceReads()

}  // namespace

std::vector<CableSource> cableSources(const Project& p, TrackId except, DeviceId target) {
  std::vector<CableSource> out;
  const MainLinks links(p);
  if (const DeviceLoc loc = target.valid() ? findDevice(p, target) : DeviceLoc{}; loc.track != nullptr && loc.track->id == except)
    ownSources(p, links, loc, out);
  forEachTrack(p, [&](const Track& t, const Track*) {
    if (t.id == except || t.kind == TrackKind::Master) return;
    const MainPath path = mainPath(t, links);
    CableSource pre;
    pre.track = t.id;
    if (t.kind == TrackKind::Midi) {
      if (path.blocks.empty()) return;  // notes only: no audio of its own
      pre.ends = sourceEnd(path.blocks.front()->id);
    } else {
      pre.ends.noteSource = t.id;
      pre.ends.port = std::string(kMainPort);
    }
    out.push_back(pre);
    if (path.complete && !path.blocks.empty()) {
      CableSource post;
      post.track = t.id;
      post.post = true;
      post.ends = sourceEnd(path.blocks.back()->id);
      if (!sameSourceEnd(post.ends, pre.ends)) out.push_back(std::move(post));
    }
  });
  return out;
}

bool sameSourceEnd(const Wire& a, const Wire& b) noexcept {
  return a.noteSource == b.noteSource && a.mixerOut == b.mixerOut && (a.fromNoteSource() || a.from == b.from) &&
         a.port == b.port;
}

const Track* sourceTrackOf(const Project& p, const Wire& w) noexcept {
  if (w.fromNoteSource()) return findTrackPtr(p, w.noteSource);
  if (w.fromMixerOut()) return findTrackPtr(p, w.mixerOut);  // RT.1
  return findDevice(p, w.from).track;
}

uint64_t cableSourceReads() noexcept { return cableReads; }

std::vector<std::vector<WireId>> crossTrackWiresInto(const Project& p, const DeviceLibrary* lib, std::span<const CableInput> inputs) {
  std::vector<std::vector<WireId>> out(inputs.size());
  std::vector<std::pair<uint32_t, uint32_t>> at;  // the inputs by block: its id, the place in `inputs`
  at.reserve(inputs.size());
  for (uint32_t i = 0; i < inputs.size(); ++i)
    if (inputs[i].block.valid()) at.emplace_back(inputs[i].block.value, i);
  if (at.empty()) return out;
  std::sort(at.begin(), at.end());
  // The cables into those blocks: (the input's place, the cable), each input's by id.
  std::vector<std::pair<uint32_t, const Wire*>> into;
  const WireList& wires = wiresOf(p);
  cableReads += wires.size();
  const uint32_t lo = at.front().first, hi = at.back().first;
  for (const Wire& w : wires) {
    const uint32_t to = w.to.value;
    if (to < lo || to > hi || w.toMixer()) continue;
    for (auto x = std::lower_bound(at.begin(), at.end(), std::pair{to, 0u}); x != at.end() && x->first == to; ++x) into.emplace_back(x->second, &w);
  }
  if (into.empty()) return out;
  std::stable_sort(into.begin(), into.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  // Where the blocks at both ends are.
  std::vector<std::pair<uint32_t, DeviceLoc>> locs;
  const auto byId = [](const auto& a, const auto& b) { return a.first < b.first; };
  for (const auto& [i, w] : into) {
    locs.emplace_back(w->to.value, DeviceLoc{});
    if (!w->fromNoteSource() && !w->fromMixerOut()) locs.emplace_back(w->from.value, DeviceLoc{});
  }
  std::sort(locs.begin(), locs.end(), byId);
  locs.erase(std::unique(locs.begin(), locs.end(), [](const auto& a, const auto& b) { return a.first == b.first; }), locs.end());
  const auto find = [&](DeviceId id) {
    const auto x = std::lower_bound(locs.begin(), locs.end(), std::pair{id.value, DeviceLoc{}}, byId);
    return x != locs.end() && x->first == id.value ? &x->second : nullptr;
  };
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (uint32_t i = 0; i < t.devices.size(); ++i)
      if (DeviceLoc* l = find(t.devices[i]->id)) *l = {&t, t.devices[i].get(), i};
  });
  std::optional<MainLinks> links;  // (made only when a cable from the input's own track is met)
  for (size_t i = 0; i < into.size();) {
    const uint32_t k = into[i].first;
    const CableInput& in = inputs[k];
    const DeviceLoc& own = *find(in.block);
    std::optional<std::string> canon;
    std::optional<std::vector<CableSource>> mine;  // BR21.G: the earlier points of its own chain
    for (; i < into.size() && into[i].first == k; ++i) {
      const Wire& w = *into[i].second;
      if (own.track == nullptr) continue;
      if (w.param != in.param) {
        if (!canon) canon = canonicalParam(p, lib, in.block, in.param);
        if (w.param != *canon) continue;
      }
      const Track* t = w.fromNoteSource() || w.fromMixerOut() ? sourceTrackOf(p, w) : find(w.from)->track;
      if (t == nullptr) continue;
      if (t == own.track) {
        if (!mine) {
          if (!links) links.emplace(p);
          ownSources(p, *links, own, mine.emplace());
        }
        if (std::none_of(mine->begin(), mine->end(), [&](const CableSource& s) { return sameSourceEnd(w, s.ends); })) continue;
      }
      out[k].push_back(w.id);
    }
  }
  return out;
}

std::vector<WireId> crossTrackWiresInto(const Project& p, const DeviceLibrary* lib, DeviceId input, std::string_view param) {
  const CableInput one{input, param};
  return std::move(crossTrackWiresInto(p, lib, std::span(&one, 1)).front());
}

EditResult setCableSource(const Project& p, IdSource& ids, const DeviceLibrary* lib, DeviceId input, std::string param,
                          const std::optional<Wire>& source, DeviceId on, std::string onParam) {
  const DeviceLoc target = findDevice(p, input);
  if (target.track == nullptr) return notFound("the input's block was not found");
  const std::vector<WireId> old = crossTrackWiresInto(p, lib, input, param);
  Wire ends;
  if (source) {
    ends.from = source->from;
    ends.noteSource = source->noteSource;
    ends.port = source->port;
    ends.to = input;
    ends.param = std::move(param);
    ends = canonicalWire(p, std::move(ends), lib);
    const Track* from = sourceTrackOf(p, ends);
    if (from == nullptr) return notFound("the cable source was not found");
    if (from == target.track) {  // BR21.G: an earlier point of its own chain only
      const std::vector<CableSource> mine = cableSources(p, target.track->id, input);
      if (!std::any_of(mine.begin(), mine.end(), [&](const CableSource& s) { return s.own && sameSourceEnd(ends, s.ends); }))
        return invalid("a cable source is another track or an earlier point of this chain");
    }
    if (const WireClash c = notesWireClash(p, ends); c != WireClash::None) return invalid(std::string(wireClashText(c)));  // AR.1
    // Already the one source: nothing changes.
    if (old.size() == 1)
      if (const Wire* w = findWire(p, old.front()); w != nullptr && w->sameEnds(ends)) return makeEdit("Cable Source");
  } else if (old.empty()) {
    return makeEdit("Cable Source");
  }
  Edit e = makeEdit("Cable Source");
  for (const WireId id : old) batchOf(e).commands.push_back(RemoveWire{id});
  if (source) {
    // (The old wires are gone first: a removed wire with these ends is no conflict.)
    ends.law = WireLaw::Raw;
    ends.id = ids.wire();
    PQ_DOC_TRY(checkWire(ends));
    e.wires.push_back(ends.id);
    batchOf(e).commands.push_back(AddWire{std::move(ends)});
  }
  if (on.valid() && !onParam.empty()) {
    const double v = source ? 1.0 : 0.0;
    EditResult set = lib != nullptr ? setDeviceParamValue(p, *lib, on, onParam, v) : setDeviceParam(p, on, onParam, v);
    if (!set) return set.error();
    for (Command& c : batchOf(*set).commands) batchOf(e).commands.push_back(std::move(c));
  }
  return e;
}

}  // namespace pq::doc::ops
