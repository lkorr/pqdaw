#include "region_warp.h"

#include <algorithm>
#include <optional>
#include <utility>

namespace pq::views {

namespace {

struct Span {
  Ticks a, b;
};

// [a, b) minus every span of `covered` (sorted by a, disjoint), appended to `out`.
void subtract(Ticks a, Ticks b, const std::vector<Span>& covered, std::vector<Span>& out) {
  for (const Span& c : covered) {
    if (c.b <= a) continue;
    if (c.a >= b) break;
    if (c.a > a) out.push_back({a, c.a});
    a = std::max(a, c.b);
    if (a >= b) return;
  }
  if (a < b) out.push_back({a, b});
}

// Adds [a, b) to `covered` (kept sorted and merged).
void cover(Ticks a, Ticks b, std::vector<Span>& covered) {
  covered.push_back({a, b});
  std::sort(covered.begin(), covered.end(), [](const Span& x, const Span& y) { return x.a < y.a; });
  std::vector<Span> m;
  for (const Span& s : covered) {
    if (!m.empty() && s.a <= m.back().b) m.back().b = std::max(m.back().b, s.b);
    else m.push_back(s);
  }
  covered = std::move(m);
}

}  // namespace

void TrackRegionWarp::clear() {
  parts_.clear();
  pool_.clear();
  warp_ = TimeWarp{};
}

bool TrackRegionWarp::update(const doc::Project& p, doc::TrackId track) {
  std::vector<Part> parts;
  const auto& regions = p.timeline->grooveRegions;
  if (track.valid() && !regions.empty()) {
    // The levels, nearest first: the track, its enclosing groups, the song (an invalid id).
    std::vector<doc::TrackId> levels;
    for (doc::TrackId t = track; t.valid() && levels.size() < doc::kMaxTrackDepth + 1;) {
      levels.push_back(t);
      const std::optional<doc::TrackPath> path = doc::findTrack(p, t);
      const doc::Track* parent = path ? doc::parentOf(p, *path) : nullptr;
      t = parent ? parent->id : doc::TrackId{};
    }
    levels.push_back(doc::TrackId{});
    std::vector<Span> covered, pieces;
    for (const doc::TrackId level : levels) {
      std::vector<Span> added;
      for (const doc::GrooveRegion& r : regions) {  // (sorted by target, then start)
        if (r.target != level) continue;
        pieces.clear();
        subtract(r.range.start, r.range.end, covered, pieces);
        for (const Span& s : pieces) parts.push_back({s.a, s.b, r.range.start, r.groove});
        added.push_back({r.range.start, r.range.end});
      }
      for (const Span& s : added) cover(s.a, s.b, covered);  // (one level's regions never overlap)
    }
  }
  if (parts == parts_) return false;
  parts_ = std::move(parts);
  pool_.clear();
  std::vector<WarpPiece> pieces;
  pieces.reserve(parts_.size());
  for (const Part& part : parts_) {
    const WarpCycleId cycle = doc::addGrooveCycle(pool_, part.groove);
    if (cycle != kIdentityCycle) pieces.push_back({cycle, part.begin, part.end, part.origin});
  }
  warp_ = pool_.view(pool_.addWarp(pieces));
  return true;
}

}  // namespace pq::views
