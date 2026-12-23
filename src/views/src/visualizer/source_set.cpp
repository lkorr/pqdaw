#include "source_set.h"

#include <algorithm>

namespace pq::views::visualizer {

namespace {

const VisualizerSource* find(std::span<const VisualizerSource> all, doc::TrackId t) noexcept {
  for (const VisualizerSource& s : all)
    if (s.track == t) return &s;
  return nullptr;
}

}  // namespace

bool hasMembers(std::span<const VisualizerSource> all, doc::TrackId group) noexcept {
  return group.valid() && std::any_of(all.begin(), all.end(), [&](const VisualizerSource& s) { return s.parent == group; });
}

void SourcePick::toggleOnly(doc::TrackId t) { only_ = only_ == t ? doc::TrackId{} : t; }

void SourcePick::split(doc::TrackId group) {
  only_ = {};
  if (splitGroup() != group) split_.push_back(group);
}

bool SourcePick::back() {
  if (only_.valid()) {
    only_ = {};
    return true;
  }
  if (split_.empty()) return false;
  split_.pop_back();
  return true;
}

void SourcePick::prune(std::span<const VisualizerSource> all) {
  if (only_.valid() && find(all, only_) == nullptr) only_ = {};
  std::erase_if(split_, [&](doc::TrackId g) { return !hasMembers(all, g); });
}

std::vector<uint32_t> shownSources(std::span<const VisualizerSource> all, std::span<const doc::TrackId> soloed, const SourcePick& pick, bool* cut) {
  std::vector<uint32_t> out;
  auto membersOf = [&](doc::TrackId group) {
    for (uint32_t i = 0; i < all.size(); ++i)
      if (all[i].parent == group) out.push_back(i);
  };
  if (const doc::TrackId g = pick.splitGroup(); hasMembers(all, g)) {
    membersOf(g);
  } else {
    auto isSoloed = [&](doc::TrackId t) { return std::find(soloed.begin(), soloed.end(), t) != soloed.end(); };
    for (uint32_t i = 0; i < all.size(); ++i) {
      if (!isSoloed(all[i].track)) continue;
      bool inside = false;  // in a soloed group: heard as a part of it
      for (const VisualizerSource* p = find(all, all[i].parent); p != nullptr && !inside; p = find(all, p->parent)) inside = isSoloed(p->track);
      if (!inside) out.push_back(i);
    }
    if (out.size() == 1 && all[out[0]].group && hasMembers(all, all[out[0]].track)) {
      const doc::TrackId only = all[out[0]].track;
      out.clear();
      membersOf(only);
    } else if (out.empty()) {
      for (uint32_t i = 0; i < all.size(); ++i)
        if (!all[i].parent.valid() && (!all[i].isReturn || all[i].sounds)) out.push_back(i);
    }
  }
  if (cut != nullptr) *cut = out.size() > kMaxShown;
  if (out.size() > kMaxShown) out.resize(kMaxShown);
  return out;
}

}  // namespace pq::views::visualizer
