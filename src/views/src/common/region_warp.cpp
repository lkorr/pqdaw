#include "region_warp.h"


namespace pq::views {

void TrackRegionWarp::clear() {
  regions_.clear();
  track_ = {};
  compiled_ = doc::RegionWarps{};
  warp_ = TimeWarp{};
}

bool TrackRegionWarp::update(const doc::Project& p, doc::TrackId track) {
  const auto& regions = p.timeline->grooveRegions;
  if (track == track_ && regions == regions_) return false;
  const bool wasIdentity = warp_.identity();
  track_ = track;
  regions_ = regions;
  compiled_ = regions_.empty() || !track_.valid() ? doc::RegionWarps{} : doc::RegionWarps(p);
  warp_ = compiled_.noteWarp(track_);
  return !(wasIdentity && warp_.identity());
}

const doc::Groove& gridLayer(const doc::GrooveLayers& l) noexcept {
  const auto divided = [](const doc::Groove& g) { return g.period >= 2 && g.divisions >= 2; };
  if (divided(l.bar) && divided(l.beat))  // the finer step (a smaller period / divisions: cross-multiplied, exact)
    return l.bar.period * l.beat.divisions < l.beat.period * l.bar.divisions ? l.bar : l.beat;
  if (divided(l.bar)) return l.bar;
  if (divided(l.beat)) return l.beat;
  return l.beat.period >= 2 ? l.beat : l.bar;
}

void trackGridSections(const doc::Project& p, doc::TrackId track, Ticks shift, std::vector<GridSection>& out) {
  out.clear();
  if (!track.valid()) return;
  for (const doc::GrooveRegion& r : p.timeline->grooveRegions) {  // sorted by (target, start), one target's never overlap
    const doc::Groove& g = gridLayer(r.groove);
    if (r.target == track && g.period >= 1 && g.divisions >= 1)
      out.push_back({r.range.start - shift, r.range.end - shift, g.period, g.divisions});
  }
}

std::string trackGridLabel(const doc::Groove& g) {
  std::string s = std::to_string(g.divisions);
  if (g.mos.on()) s += " \xC2\xB7 " + doc::grooveMosLabel(doc::grooveSoundingMos(g));  // DR.4: the family that sounds
  return s;
}

}  // namespace pq::views
