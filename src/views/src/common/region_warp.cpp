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

}  // namespace pq::views
