#pragma once

// CV.2: whether a track is one of some tracks or inside a group that is: a selected group stands for all that is in it.

#include <algorithm>
#include <span>

#include "pq/document/model.h"

namespace pq::views {

inline bool coveredBy(const doc::Project& p, std::span<const doc::TrackId> tracks, doc::TrackId track) {
  auto inside = [&](auto& self, const doc::Track& t) -> bool {
    return t.id == track || std::any_of(t.children.begin(), t.children.end(), [&](const doc::TrackPtr& c) { return self(self, *c); });
  };
  return std::any_of(tracks.begin(), tracks.end(), [&](doc::TrackId t) {
    if (t == track) return true;
    const doc::Track* g = doc::findTrackPtr(p, t);
    return g != nullptr && inside(inside, *g);
  });
}

}  // namespace pq::views
