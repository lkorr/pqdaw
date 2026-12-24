#include "region_warp.h"


namespace pq::views {

void TrackRegionWarp::clear() {
  key_ = {};
  track_ = {};
  compiled_ = doc::RegionWarps{};
  warp_ = TimeWarp{};
}

bool TrackRegionWarp::update(const doc::Project& p, doc::TrackId track) {
  // GL.5: the key of the track's groove alone (one groove, one user; GL.7: its lanes; empty: straight).
  doc::RegionWarps::Key key = doc::RegionWarps::keyOfTrack(p, track);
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
  if (l.bar.period >= 2 && l.bar.mos.on() && l.bar.hardness != 0.0f)  // DR.4: the family that sounds (at 1:1: the division)
    s += " \xC2\xB7 " + doc::grooveMosLabel(doc::grooveSoundingMos(l.bar));
  return s;
}

}  // namespace pq::views
