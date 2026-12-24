// VS.34: paint_mixer.h describes it.
#include "pq/document/paint_mixer.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include "pq/document/model.h"

namespace pq::doc {

namespace {
const LanePtr* laneOf(const Track& t, ParamKind kind) {
  const auto l = std::find_if(t.lanes.begin(), t.lanes.end(), [&](const LanePtr& x) { return x->param == ParamRef::track(kind, t.id) && !x->points.empty(); });
  return l != t.lanes.end() ? &*l : nullptr;
}
}  // namespace

double PaintMixer::power() const noexcept { return mute || !(volumeDb > kMinVolumeDb) ? 0.0 : std::pow(10.0, 0.1 * static_cast<double>(std::min(volumeDb, kMaxVolumeDb))); }

bool PaintMixer::tells(const PaintMixer& now) const noexcept {
  if (*this == now) return true;
  if (!now.known) return false;
  if (now.power() == 0.0) return true;
  return known && power() > 0.0 && double{std::min(now.volumeDb, kMaxVolumeDb)} - double{std::min(volumeDb, kMaxVolumeDb)} <= kMostRaiseDb;
}

PaintMixer paintMixer(const Project& p, TrackId track, std::span<const ParamRef> overridden) {
  const Track* t = findTrackPtr(p, track);
  if (t == nullptr) return {};
  PaintMixer m{t->mixer.volumeDb, t->mixer.mute, true};
  const auto played = [&](ParamKind kind) {
    return laneOf(*t, kind) != nullptr && !std::binary_search(overridden.begin(), overridden.end(), ParamRef::track(kind, track));
  };
  if (played(ParamKind::TrackVolume)) m.volumeDb = 0.0f, m.known = false;
  if (played(ParamKind::TrackMute)) m.mute = false, m.known = false;
  else if (m.mute) m.known = true;  // (whatever plays the volume)
  return m;
}

Project withoutPaintMixer(Project p, TrackId track) {
  const Track* t = findTrackPtr(p, track);
  if (t == nullptr) return p;
  const Mixer made;
  if (t->mixer.volumeDb == made.volumeDb && t->mixer.mute == made.mute) return p;
  auto next = std::make_shared<Track>(*t);
  next->mixer.volumeDb = made.volumeDb, next->mixer.mute = made.mute;
  const auto put = [&](auto&& self, std::vector<TrackPtr>& list) -> bool {
    for (TrackPtr& x : list) {
      if (x->id == track) {
        x = next;
        return true;
      }
      if (x->children.empty()) continue;
      std::vector<TrackPtr> children = x->children;
      if (!self(self, children)) continue;
      auto g = std::make_shared<Track>(*x);
      g->children = std::move(children);
      x = std::move(g);
      return true;
    }
    return false;
  };
  if (!put(put, p.tracks) && !put(put, p.returns) && p.master && p.master->id == track) p.master = next;
  return p;
}

bool dimsMembers(const Track& t) noexcept { return t.kind == TrackKind::Group; }

float GroupFaders::of(TrackId track) const noexcept {
  const auto x = std::find_if(under.begin(), under.end(), [&](const auto& u) { return u.first == track; });
  return x != under.end() ? x->second : 1.0f;
}

GroupFaders groupFaders(const Project& p, TrackId container, std::span<const ParamRef> overridden) {
  GroupFaders out;
  const auto fader = [&](const Track& t) { return dimsMembers(t) ? static_cast<float>(paintMixer(p, t.id, overridden).power()) : 1.0f; };
  float master = 1.0f;
  if (p.master != nullptr) {
    master = fader(*p.master);
    if (p.master->id == container) out.own = std::exchange(master, 1.0f);
  }
  const auto walk = [&](auto&& self, const std::vector<TrackPtr>& list, TrackId parent, float into) -> void {
    for (const TrackPtr& t : list) {
      const Output& o = t->mixer.output;
      const bool in = o.kind == OutputKind::Default || (o.kind == OutputKind::Track && o.track == parent);
      const float heard = in || !parent.valid() ? into : master;
      if (heard != 1.0f) out.under.push_back({t->id, heard});
      if (t->children.empty()) continue;
      float inside = heard * fader(*t);
      if (t->id == container) out.own = fader(*t), out.above = heard, inside = 1.0f;
      self(self, t->children, t->id, inside);
    }
  };
  walk(walk, p.tracks, {}, master);
  walk(walk, p.returns, {}, master);
  return out;
}

}  // namespace pq::doc
