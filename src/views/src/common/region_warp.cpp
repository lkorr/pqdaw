#include "region_warp.h"

#include <optional>
#include <utility>

namespace pq::views {

void TrackRegionWarp::clear() {
  regions_.clear();
  chain_.clear();
  compiled_ = doc::RegionWarps{};
  warp_ = TimeWarp{};
}

bool TrackRegionWarp::update(const doc::Project& p, doc::TrackId track) {
  std::vector<doc::TrackId> chain;
  for (doc::TrackId t = track; t.valid() && chain.size() <= doc::kMaxTrackDepth;) {
    chain.push_back(t);
    const std::optional<doc::TrackPath> path = doc::findTrack(p, t);
    const doc::Track* parent = path ? doc::parentOf(p, *path) : nullptr;
    t = parent ? parent->id : doc::TrackId{};
  }
  const auto& regions = p.timeline->grooveRegions;
  if (chain == chain_ && regions == regions_) return false;
  const bool wasIdentity = warp_.identity();
  chain_ = std::move(chain);
  regions_ = regions;
  compiled_ = regions_.empty() || chain_.empty() ? doc::RegionWarps{} : doc::RegionWarps(p);
  warp_ = chain_.empty() ? TimeWarp{} : compiled_.noteWarp(track);
  return !(wasIdentity && warp_.identity());
}

}  // namespace pq::views
