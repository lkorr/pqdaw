#include "pq/document/region_groove.h"

#include <algorithm>
#include <map>
#include <utility>

#include "pq/document/groove.h"

namespace pq::doc {

namespace {

struct Level {  // one target's regions: indices [begin, end) into the sorted region list
  uint32_t begin = 0, end = 0;
};

using Interval = std::pair<Ticks, Ticks>;

}  // namespace

RegionWarps::RegionWarps(const Project& p) {
  const std::vector<GrooveRegion>& regs = p.timeline->grooveRegions;
  if (regs.empty()) return;
  // One cycle table per region, shared by every track's range.
  std::vector<WarpCycleId> cycle(regs.size());
  for (size_t i = 0; i < regs.size(); ++i) cycle[i] = addGrooveCycle(pool_, regs[i].groove);
  // Regions are stored sorted by (target, start): one contiguous level per target.
  std::vector<std::pair<uint32_t, Level>> byTarget;  // (target value, its regions); the song's has value 0
  Level song;
  for (uint32_t i = 0; i < regs.size();) {
    uint32_t e = i;
    while (e < regs.size() && regs[e].target == regs[i].target) ++e;
    if (regs[i].song()) song = {i, e};
    else byTarget.emplace_back(regs[i].target.value, Level{i, e});
    i = e;
  }
  std::sort(byTarget.begin(), byTarget.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  auto levelOf = [&](TrackId t) -> Level {
    const auto it = std::lower_bound(byTarget.begin(), byTarget.end(), t.value,
                                     [](const auto& x, uint32_t v) { return x.first < v; });
    return it != byTarget.end() && it->first == t.value ? it->second : Level{};
  };

  // Shared ranges: the same governing pieces → one span list.
  std::map<std::vector<Ticks>, WarpRange> shared;
  std::vector<WarpPiece> pieces;
  std::vector<Ticks> key;
  auto rangeOf = [&](std::vector<WarpPiece>& ps) -> WarpRange {
    if (ps.empty()) return {};
    std::sort(ps.begin(), ps.end(), [](const WarpPiece& a, const WarpPiece& b) { return a.begin < b.begin; });
    key.clear();
    for (const WarpPiece& w : ps) key.insert(key.end(), {static_cast<Ticks>(w.cycle), w.begin, w.end, w.origin});
    if (const auto it = shared.find(key); it != shared.end()) return it->second;
    const WarpRange r = pool_.addWarp(ps);
    shared.emplace(key, r);
    return r;
  };
  // The governing pieces of a chain of levels (nearest first): notes, and automation (warpsAutomation only).
  std::vector<Interval> covered, merged;
  std::vector<WarpPiece> notes, automation;
  auto resolve = [&](std::span<const Level> levels) {
    notes.clear();
    automation.clear();
    covered.clear();
    for (const Level& l : levels) {
      for (uint32_t i = l.begin; i < l.end; ++i) {
        const GrooveRegion& r = regs[i];
        auto emit = [&](Ticks b, Ticks e) {
          if (b >= e || cycle[i] == kIdentityCycle) return;
          const WarpPiece w{cycle[i], b, e, r.range.start};
          notes.push_back(w);
          if (r.warpsAutomation) automation.push_back(w);
        };
        Ticks cur = r.range.start;
        for (const Interval& c : covered) {  // sorted, disjoint
          if (c.second <= cur) continue;
          if (c.first >= r.range.end) break;
          emit(cur, std::min(c.first, r.range.end));
          cur = std::max(cur, c.second);
          if (cur >= r.range.end) break;
        }
        emit(cur, r.range.end);
      }
      for (uint32_t i = l.begin; i < l.end; ++i) covered.emplace_back(regs[i].range.start, regs[i].range.end);
      std::sort(covered.begin(), covered.end());
      merged.clear();
      for (const Interval& c : covered) {
        if (!merged.empty() && c.first <= merged.back().second) merged.back().second = std::max(merged.back().second, c.second);
        else merged.push_back(c);
      }
      covered.swap(merged);
    }
  };

  if (song.end > song.begin) {
    resolve(std::span<const Level>(&song, 1));
    songAuto_ = rangeOf(automation);
  }
  std::vector<Level> chain;  // enclosing groups with regions, outermost first
  std::vector<Level> levels;
  auto visit = [&](const Track& t) {
    levels.clear();
    if (const Level own = levelOf(t.id); own.end > own.begin) levels.push_back(own);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) levels.push_back(*it);
    if (song.end > song.begin) levels.push_back(song);
    if (levels.empty()) return;
    resolve(levels);
    TrackWarps w{t.id.value, rangeOf(notes), rangeOf(automation)};
    if (w.notes.count != 0 || w.automation.count != 0) tracks_.push_back(w);
  };
  struct Walk {
    decltype(visit)& visit;
    decltype(levelOf)& levelOf;
    std::vector<Level>& chain;
    void operator()(const std::vector<TrackPtr>& list) {
      for (const TrackPtr& t : list) {
        visit(*t);
        if (t->children.empty()) continue;
        const Level own = levelOf(t->id);
        const bool push = own.end > own.begin;
        if (push) chain.push_back(own);
        (*this)(t->children);
        if (push) chain.pop_back();
      }
    }
  } walk{visit, levelOf, chain};
  walk(p.tracks);
  walk(p.returns);
  if (p.master) visit(*p.master);
  std::sort(tracks_.begin(), tracks_.end(), [](const TrackWarps& a, const TrackWarps& b) { return a.track < b.track; });
}

const RegionWarps::TrackWarps* RegionWarps::find(TrackId t) const noexcept {
  const auto it = std::lower_bound(tracks_.begin(), tracks_.end(), t.value,
                                   [](const TrackWarps& x, uint32_t v) { return x.track < v; });
  return it != tracks_.end() && it->track == t.value ? &*it : nullptr;
}

WarpRange RegionWarps::notes(TrackId t) const noexcept {
  const TrackWarps* w = find(t);
  return w != nullptr ? w->notes : WarpRange{};
}

WarpRange RegionWarps::automation(TrackId t) const noexcept {
  if (!t.valid()) return songAuto_;
  const TrackWarps* w = find(t);
  return w != nullptr ? w->automation : WarpRange{};
}

TrackId laneWarpOwner(const Track& home, const AutomationLane& lane) noexcept {
  return isTrackParam(lane.param.kind) || isDeviceParamKind(lane.param.kind) ? home.id : TrackId{};
}

}  // namespace pq::doc
