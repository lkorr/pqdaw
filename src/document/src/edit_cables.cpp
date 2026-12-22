// DY.2: cable sources — what a sidechain picker offers and its one-step rewire (pq/document/edit_ops.h "Cable sources").
#include <algorithm>
#include <string>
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

}  // namespace

std::vector<CableSource> cableSources(const Project& p, TrackId except, DeviceId target) {
  std::vector<CableSource> out;
  const MainLinks links(p);
  // BR21.G: the earlier points of the target's own chain first — its track's Pre, the path's blocks before the one that
  // holds the target.
  if (const DeviceLoc loc = target.valid() ? findDevice(p, target) : DeviceLoc{}; loc.track != nullptr && loc.track->id == except) {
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

std::vector<WireId> crossTrackWiresInto(const Project& p, const DeviceLibrary* lib, DeviceId input, std::string_view param) {
  std::vector<WireId> out;
  const Track* own = findDevice(p, input).track;
  if (own == nullptr) return out;
  const std::string canon = canonicalParam(p, lib, input, param);
  std::vector<CableSource> mine;  // BR21.G: the earlier points of its own chain (made only when a same-track wire is met)
  bool listed = false;
  for (const Wire& w : wiresOf(p)) {
    if (w.toMixer() || w.to != input || (w.param != param && w.param != canon)) continue;
    const Track* t = sourceTrackOf(p, w);
    if (t == nullptr) continue;
    if (t != own) {
      out.push_back(w.id);
      continue;
    }
    if (!listed) mine = cableSources(p, own->id, input), listed = true;
    if (std::any_of(mine.begin(), mine.end(), [&](const CableSource& s) { return s.own && sameSourceEnd(w, s.ends); })) out.push_back(w.id);
  }
  return out;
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
