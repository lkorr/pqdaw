#include "region_warp.h"


namespace pq::views {

void TrackRegionWarp::clear() {
  key_ = {};
  track_ = {};
  compiled_ = doc::RegionWarps{};
  warp_ = TimeWarp{};
}

bool TrackRegionWarp::update(const doc::Project& p, doc::TrackId track) {
  // GL.5: the key of the track's groove alone (RegionWarps::Key with one groove and one user; empty: straight).
  doc::RegionWarps::Key key;
  const doc::GrooveSlot* g = track.valid() ? doc::trackGroove(p, track) : nullptr;
  if (g != nullptr && g->enabled && !g->sections.empty()) {
    key.grooves.emplace_back(g->id.value, g->sections);
    key.users.emplace_back(track.value, g->id.value);
  }
  if (track == track_ && key == key_) return false;
  const bool wasIdentity = warp_.identity();
  track_ = track;
  key_ = std::move(key);
  compiled_ = key_.users.empty() ? doc::RegionWarps{} : doc::RegionWarps(key_);
  warp_ = compiled_.noteWarp(track_);
  return !(wasIdentity && warp_.identity());
}

void trackGridSections(const doc::Project& p, doc::TrackId track, Ticks shift, std::vector<GridSection>& out) {
  out.clear();
  if (!track.valid()) return;
  // GL.5: the sections of the groove the track uses, while it plays (a disabled groove is straight: the global grid).
  const doc::GrooveSlot* gs = doc::trackGroove(p, track);
  if (gs == nullptr || !gs->enabled) return;
  for (const doc::GrooveSection& r : gs->sections) {  // sorted by start, never overlapping
    const doc::GrooveMeter m = doc::grooveMeter(r.groove);
    if (m.period >= 1 && m.beats >= 1) out.push_back({r.range.start - shift, r.range.end - shift, m.period, m.beats, m.sub});
  }
}

std::string trackGridLabel(const doc::GrooveLayers& l) {
  std::string s = doc::grooveMeterLabel(doc::grooveMeter(l));
  if (l.bar.period >= 2 && l.bar.mos.on())  // DR.4: the family that sounds
    s += " \xC2\xB7 " + doc::grooveMosLabel(doc::grooveSoundingMos(l.bar));
  return s;
}

}  // namespace pq::views
