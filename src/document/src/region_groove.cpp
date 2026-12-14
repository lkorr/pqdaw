#include "pq/document/region_groove.h"

#include <algorithm>

#include "pq/document/groove.h"

namespace pq::doc {

namespace {

// The grooves that play (enabled, with sections), sorted by id; and every track using one of them: (track, groove).
void collect(const Project& p, RegionWarps::Key& k) {
  k.grooves.clear();
  k.users.clear();
  if (!p.grooves) return;
  for (const GrooveSlotPtr& g : *p.grooves)
    if (g->enabled && !g->sections.empty()) k.grooves.emplace_back(g->id.value, g->sections);
  if (k.grooves.empty()) return;
  const auto plays = [&](GrooveId g) {
    return std::any_of(k.grooves.begin(), k.grooves.end(), [&](const auto& x) { return x.first == g.value; });
  };
  // One walk carrying the inherited groove down the tree (model.h GrooveAssignment).
  struct Walk {
    RegionWarps::Key& k;
    const decltype(plays)& plays;
    void operator()(const Track& t, GrooveId inherited, bool off) {
      if (t.groove.mode == GrooveMode::Off) off = true;
      else if (t.groove.mode == GrooveMode::Main) {
        inherited = t.groove.main;
        off = false;
      }
      if (!off && plays(inherited)) k.users.emplace_back(t.id.value, inherited.value);
      for (const TrackPtr& c : t.children) (*this)(*c, inherited, off);
    }
  } walk{k, plays};
  for (const TrackPtr& t : p.tracks) walk(*t, p.masterGroove, false);
  for (const TrackPtr& t : p.returns) walk(*t, p.masterGroove, false);
  if (p.master) walk(*p.master, p.masterGroove, false);
  std::sort(k.users.begin(), k.users.end());
}

}  // namespace

RegionWarps::Key RegionWarps::keyOf(const Project& p) {
  Key k;
  collect(p, k);
  return k;
}

RegionWarps::RegionWarps(const Project& p) {
  Key k;
  collect(p, k);
  compile(k);
}

RegionWarps::RegionWarps(const Key& k) { compile(k); }

void RegionWarps::compile(const Key& k) {
  if (k.users.empty()) return;
  // Each groove that plays compiled ONCE; its tracks share its tables (GL.5).
  struct GrooveWarps {
    uint32_t groove = 0;
    WarpRange notes, automation, notesBar, notesBeat;
  };
  std::vector<GrooveWarps> grooves;
  grooves.reserve(k.grooves.size());
  std::vector<WarpPiece> notes, automation, bar, beat;
  for (const auto& [id, sections] : k.grooves) {
    if (std::none_of(k.users.begin(), k.users.end(), [&](const auto& u) { return u.second == id; })) continue;
    notes.clear();
    automation.clear();
    bar.clear();
    beat.clear();
    bool layered = false;  // some section warps both layers (else each layer alone is `notes` where it warps)
    for (const GrooveSection& r : sections) {
      const WarpCycleId a = addGrooveCycle(pool_, r.groove, WarpFollow::Bar);
      const WarpCycleId b = addGrooveCycle(pool_, r.groove, WarpFollow::Beat);
      const bool two = a != kIdentityCycle && b != kIdentityCycle;
      layered |= two;
      // (one layer at identity: Both is the other one's table)
      const WarpCycleId both = two ? addGrooveCycle(pool_, r.groove, WarpFollow::Both) : a != kIdentityCycle ? a : b;
      if (a != kIdentityCycle) bar.push_back({a, r.range.start, r.range.end, r.range.start});
      if (b != kIdentityCycle) beat.push_back({b, r.range.start, r.range.end, r.range.start});
      if (both == kIdentityCycle) continue;
      const WarpPiece w{both, r.range.start, r.range.end, r.range.start};
      notes.push_back(w);
      if (r.warpsAutomation) automation.push_back(w);
    }
    if (notes.empty()) continue;
    GrooveWarps w{id, pool_.addWarp(notes), {}, {}, {}};
    if (automation.size() == notes.size()) w.automation = w.notes;
    else if (!automation.empty()) w.automation = pool_.addWarp(automation);
    // (without a section warping both layers, a layer's pieces are the notes' pieces where it warps)
    w.notesBar = !layered && bar.size() == notes.size() ? w.notes : bar.empty() ? WarpRange{} : pool_.addWarp(bar);
    w.notesBeat = !layered && beat.size() == notes.size() ? w.notes : beat.empty() ? WarpRange{} : pool_.addWarp(beat);
    grooves.push_back(w);
  }
  tracks_.reserve(k.users.size());
  for (const auto& [track, groove] : k.users)  // sorted by track
    for (const GrooveWarps& g : grooves)
      if (g.groove == groove) {
        tracks_.push_back({track, g.notes, g.automation, g.notesBar, g.notesBeat, groove});
        break;
      }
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

WarpRange RegionWarps::notes(TrackId t, WarpFollow follow) const noexcept {
  const TrackWarps* w = find(t);
  if (w == nullptr) return {};
  return follow == WarpFollow::Bar ? w->notesBar : follow == WarpFollow::Beat ? w->notesBeat : w->notes;
}

WarpRange RegionWarps::automation(TrackId t) const noexcept {
  const TrackWarps* w = find(t);
  return w != nullptr ? w->automation : WarpRange{};
}

TrackId laneWarpOwner(const Track& home, const AutomationLane& lane) noexcept {
  return isTrackParam(lane.param.kind) || isDeviceParamKind(lane.param.kind) ? home.id : TrackId{};
}

}  // namespace pq::doc
