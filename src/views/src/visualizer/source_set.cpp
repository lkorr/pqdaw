#include "source_set.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace pq::views::visualizer {

namespace {

const VisualizerSource* find(std::span<const VisualizerSource> all, doc::TrackId t) noexcept {
  for (const VisualizerSource& s : all)
    if (s.track == t) return &s;
  return nullptr;
}

// What there is when nothing is soloed. (`also`: a return that is asked for, silent or not.)
std::vector<uint32_t> topLevel(std::span<const VisualizerSource> all, doc::TrackId also) {
  std::vector<uint32_t> out;
  for (uint32_t i = 0; i < all.size(); ++i)
    if (!all[i].parent.valid() && (!all[i].isReturn || all[i].sounds || all[i].track == also)) out.push_back(i);
  return out;
}
// Those of them that are in none of the others: what is in a group is heard as a part of it.
std::vector<uint32_t> outermost(std::span<const VisualizerSource> all, std::span<const doc::TrackId> tracks) {
  const auto one = [&](doc::TrackId t) { return std::find(tracks.begin(), tracks.end(), t) != tracks.end(); };
  std::vector<uint32_t> out;
  for (uint32_t i = 0; i < all.size(); ++i) {
    if (!one(all[i].track)) continue;
    bool inside = false;
    for (const VisualizerSource* p = find(all, all[i].parent); p != nullptr && !inside; p = find(all, p->parent)) inside = one(p->track);
    if (!inside) out.push_back(i);
  }
  return out;
}
std::vector<uint32_t> membersOf(std::span<const VisualizerSource> all, doc::TrackId group) {
  std::vector<uint32_t> out;
  for (uint32_t i = 0; i < all.size(); ++i)
    if (all[i].parent == group) out.push_back(i);
  return out;
}

// Whether `t` is `in`, or inside it.
bool within(std::span<const VisualizerSource> all, doc::TrackId t, doc::TrackId in) noexcept {
  for (const VisualizerSource* p = find(all, t); p != nullptr; p = find(all, p->parent))
    if (p->track == in) return true;
  return false;
}
// What is heard of `list` while `soloed` are: those that are soloed, or are in something that is; of the others what is soloed inside them.
// Nothing of it: `list` as it is.
std::vector<uint32_t> heardOf(std::span<const VisualizerSource> all, std::vector<uint32_t> list, std::span<const doc::TrackId> soloed) {
  const std::vector<uint32_t> solo = outermost(all, soloed);
  std::vector<uint32_t> out;
  for (const uint32_t i : list) {
    if (std::any_of(solo.begin(), solo.end(), [&](uint32_t s) { return within(all, all[i].track, all[s].track); })) out.push_back(i);
    else std::copy_if(solo.begin(), solo.end(), std::back_inserter(out), [&](uint32_t s) { return within(all, all[s].track, all[i].track); });
  }
  if (out.empty()) return list;
  std::sort(out.begin(), out.end());
  if (out.size() == 1 && solo == out && hasMembers(all, all[out[0]].track)) return membersOf(all, all[out[0]].track);
  return out;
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

bool SourcePick::reveal(std::span<const VisualizerSource> all, std::span<const doc::TrackId> soloed, doc::TrackId t) {
  const VisualizerSource* s = t.valid() ? find(all, t) : nullptr;
  if (t.valid() && s == nullptr) return false;
  only_ = t;
  if (s != nullptr) {
    // In the picture already: all it takes.
    for (const uint32_t i : shownSources(all, soloed, *this))
      if (all[i].track == t) return true;
  }
  split_.clear(), several_.clear();
  if (s != nullptr && s->parent.valid()) split_.push_back(s->parent);
  everything_ = split_.empty() && !soloed.empty();
  return true;
}

SourcePick SourcePick::selected(std::span<const VisualizerSource> all, std::span<const doc::TrackId> soloed, std::span<const doc::TrackId> tracks) {
  SourcePick out;
  const std::vector<uint32_t> found = outermost(all, tracks);
  if (found.size() == 1) {
    const VisualizerSource& s = all[found[0]];
    if (hasMembers(all, s.track)) out.split_.push_back(s.track);
    else (void)out.reveal(all, soloed, s.track);
  } else {
    for (const uint32_t i : found) out.several_.push_back(all[i].track);
  }
  return out;
}

void SourcePick::resolo(std::span<const VisualizerSource> all, std::span<const doc::TrackId> was, std::span<const doc::TrackId> now) {
  only_ = {}, everything_ = false;
  const std::span<const doc::TrackId> solo = now.empty() ? was : now;
  while (!split_.empty() && !std::all_of(solo.begin(), solo.end(), [&](doc::TrackId s) { return within(all, s, split_.back()); })) split_.pop_back();
  const auto among = [&](doc::TrackId s) { return std::any_of(several_.begin(), several_.end(), [&](doc::TrackId t) { return within(all, s, t); }); };
  if (!std::all_of(solo.begin(), solo.end(), among)) several_.clear();
}

bool SourcePick::back() {
  if (only_.valid()) {
    only_ = {};
    return true;
  }
  if (!split_.empty()) {
    split_.pop_back();
    return true;
  }
  if (!several_.empty()) {
    several_.clear();
    return true;
  }
  return std::exchange(everything_, false);
}

void SourcePick::prune(std::span<const VisualizerSource> all) {
  if (only_.valid() && find(all, only_) == nullptr) only_ = {};
  std::erase_if(split_, [&](doc::TrackId g) { return !hasMembers(all, g); });
  std::erase_if(several_, [&](doc::TrackId t) { return find(all, t) == nullptr; });
}

std::vector<uint32_t> shownSources(std::span<const VisualizerSource> all, std::span<const doc::TrackId> soloed, const SourcePick& pick, bool* cut) {
  std::vector<uint32_t> out;
  if (const doc::TrackId g = pick.splitGroup(); hasMembers(all, g)) {
    out = membersOf(all, g);
    if (!pick.only().valid() && !pick.everything()) out = heardOf(all, std::move(out), soloed);
  } else if (!pick.several().empty()) {
    out = heardOf(all, outermost(all, pick.several()), soloed);
  } else if (!pick.everything()) {
    out = outermost(all, soloed);
    if (out.size() == 1 && all[out[0]].group && hasMembers(all, all[out[0]].track)) out = membersOf(all, all[out[0]].track);
  }
  if (out.empty()) out = topLevel(all, pick.only());
  if (cut != nullptr) *cut = out.size() > kMaxShown;
  if (out.size() > kMaxShown) out.resize(kMaxShown);
  return out;
}

PaintedOn paintedOn(std::span<const VisualizerSource> all, std::span<const uint32_t> drawn, bool master) {
  PaintedOn out;
  if (drawn.empty()) {
    out.refusal = "There is no track to draw on.";
    return out;
  }
  if (drawn.size() == 1 && !(master && topLevel(all, {}) == std::vector<uint32_t>(drawn.begin(), drawn.end()))) return {PaintedOn::What::One, all[drawn[0]].track, {}};
  // Both in the order of `all`.
  const auto is = [&](std::vector<uint32_t> whole) {
    if (whole.size() > kMaxShown) whole.resize(kMaxShown);
    return std::equal(whole.begin(), whole.end(), drawn.begin(), drawn.end());
  };
  if (const doc::TrackId parent = all[drawn[0]].parent; parent.valid()) {
    if (is(membersOf(all, parent))) return {PaintedOn::What::Group, parent, {}};
  } else if (is(topLevel(all, {}))) {
    return {PaintedOn::What::Master, {}, {}};
  }
  out.refusal = "These tracks share no chain of their own an EQ could sit on. Show one track, the tracks of one group, or all of them: "
                "click a name, double-click a group's, or change what is soloed.";
  return out;
}

}  // namespace pq::views::visualizer
