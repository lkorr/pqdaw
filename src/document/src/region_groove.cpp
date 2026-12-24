#include "pq/document/region_groove.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>

#include "pq/core/automation_curve.h"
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

// GL.7: the lanes (with points) of the grooves in k.grooves, by param.
void collectLanes(const Project& p, RegionWarps::Key& k) {
  k.lanes.clear();
  if (k.grooves.empty()) return;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const LanePtr& l : t.lanes)
      if (isGrooveParamKind(l->param.kind) && !l->points.empty() &&
          std::any_of(k.grooves.begin(), k.grooves.end(), [&](const auto& g) { return g.first == l->param.owner; }))
        k.lanes.push_back({l->param, l});
  });
  std::sort(k.lanes.begin(), k.lanes.end(), [](const auto& a, const auto& b) { return a.param < b.param; });
}

// GL.7: the cycle tables of one set of layers (Bar, Beat, Both; one layer at identity: Both is the other one's table).
struct Tables {
  WarpCycleId a = kIdentityCycle, b = kIdentityCycle, both = kIdentityCycle;
  bool operator==(const Tables&) const = default;
};

}  // namespace

RegionWarps::Key RegionWarps::keyOf(const Project& p) {
  Key k;
  collect(p, k);
  collectLanes(p, k);
  return k;
}

RegionWarps::Key RegionWarps::keyOfTrack(const Project& p, TrackId track) {
  Key k;
  const GrooveSlot* g = track.valid() ? trackGroove(p, track) : nullptr;
  if (g == nullptr || !g->enabled || g->sections.empty()) return k;
  k.grooves.emplace_back(g->id.value, g->sections);
  k.users.emplace_back(track.value, g->id.value);
  collectLanes(p, k);
  return k;
}

RegionWarps::RegionWarps(const Project& p) {
  Key k;
  collect(p, k);
  collectLanes(p, k);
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
  std::vector<const AutomationLane*> lanes;
  std::unordered_multimap<uint64_t, size_t> seen;  // GL.7: grooveLayersHash → index into `cache`
  std::vector<std::pair<GrooveLayers, Tables>> cache;
  for (const auto& [id, sections] : k.grooves) {
    if (std::none_of(k.users.begin(), k.users.end(), [&](const auto& u) { return u.second == id; })) continue;
    notes.clear();
    automation.clear();
    bar.clear();
    beat.clear();
    bool layered = false;  // some section warps both layers (else each layer alone is `notes` where it warps)
    // GL.7: this groove's lanes (the key's, by param).
    lanes.clear();
    for (const LaneKey& l : k.lanes)
      if (l.param.owner == id) lanes.push_back(l.lane.get());
    const auto tablesOf = [&](const GrooveLayers& l) {
      Tables t{addGrooveCycle(pool_, l, WarpFollow::Bar), addGrooveCycle(pool_, l, WarpFollow::Beat), kIdentityCycle};
      const bool two = t.a != kIdentityCycle && t.b != kIdentityCycle;
      layered |= two;
      t.both = two ? addGrooveCycle(pool_, l, WarpFollow::Both) : t.a != kIdentityCycle ? t.a : t.b;
      return t;
    };
    // The pieces of [begin, end), cycles anchored at `origin`; a run continuing the last one (same tables, adjacent,
    // same section) extends it instead.
    std::optional<Tables> last;
    Ticks lastEnd = 0;
    const auto emit = [&](const Tables& t, Ticks begin, Ticks end, Ticks origin, bool warpsAuto) {
      const bool extend = last && *last == t && lastEnd == begin;
      const auto put = [&](std::vector<WarpPiece>& v, WarpCycleId c) {
        if (c == kIdentityCycle) return;
        if (extend) v.back().end = end;
        else v.push_back({c, begin, end, origin});
      };
      put(bar, t.a);
      put(beat, t.b);
      put(notes, t.both);
      if (warpsAuto) put(automation, t.both);
      last = t;
      lastEnd = end;
    };
    for (const GrooveSection& r : sections) {
      last.reset();
      const Ticks period = grooveLayersPeriod(r.groove);
      if (lanes.empty() || period < 2) {
        emit(tablesOf(r.groove), r.range.start, r.range.end, r.range.start, r.warpsAutomation);
        continue;
      }
      // GL.7: one sample per cycle start (every stride-th), one table set per distinct sampled layers.
      const Ticks step = period * automatedCycleStride((r.range.end - r.range.start) / period);
      for (Ticks c = r.range.start; c < r.range.end; c += step) {
        GrooveLayers l = grooveLayersAt(r.groove, lanes, c);
        const uint64_t h = grooveLayersHash(l);
        Tables t;
        bool found = false;
        for (auto [it, e] = seen.equal_range(h); it != e; ++it)
          if (cache[it->second].first == l) {
            t = cache[it->second].second;
            found = true;
            break;
          }
        if (!found) {
          t = tablesOf(l);
          seen.emplace(h, cache.size());
          cache.emplace_back(std::move(l), t);
        }
        // (every piece's origin is the section's start: each cycle start is start + k · period)
        emit(t, c, std::min(c + step, r.range.end), r.range.start, r.warpsAutomation);
      }
    }
    seen.clear();
    cache.clear();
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

std::vector<const AutomationLane*> grooveLanes(const Project& p, GrooveId g) {
  std::vector<const AutomationLane*> out;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const LanePtr& l : t.lanes)
      if (isGrooveParamKind(l->param.kind) && l->param.owner == g.value && !l->points.empty()) out.push_back(l.get());
  });
  std::sort(out.begin(), out.end(), [](const AutomationLane* a, const AutomationLane* b) { return a->param < b->param; });
  return out;
}

GrooveLayers grooveLayersAt(const GrooveLayers& base, std::span<const AutomationLane* const> lanes, Ticks at) {
  GrooveLayers l = base;
  for (const AutomationLane* lane : lanes) {
    if (lane->param.target > static_cast<uint32_t>(GrooveLayer::Beat)) continue;
    Groove& g = grooveLayer(l, static_cast<GrooveLayer>(lane->param.target));
    if (g.period < 2) continue;  // an off layer stays off
    const double v = pq::evalAutomation(std::span<const Breakpoint>(lane->points), static_cast<double>(at), 0.0);
    switch (lane->param.kind) {
      case ParamKind::GrooveHardness: g = grooveSetHardness(g, std::clamp(v, -1.0, 1.0)); break;
      case ParamKind::GrooveSwing: g = grooveSwing(g, v); break;
      case ParamKind::GrooveMode:
        g = grooveSetRotation(g, static_cast<int32_t>(std::lround(std::clamp(v, 0.0, static_cast<double>(kMaxFigure)))));
        break;
      default: break;
    }
  }
  return l;
}

Ticks automatedCycleStart(const GrooveSection& s, Ticks t) noexcept {
  const Ticks period = grooveLayersPeriod(s.groove);
  if (period < 2 || s.range.end <= s.range.start) return s.range.start;
  const Ticks step = period * automatedCycleStride((s.range.end - s.range.start) / period);
  const Ticks u = std::clamp(t, s.range.start, s.range.end - 1) - s.range.start;
  return s.range.start + (u / step) * step;
}

bool straightOver(const TimeWarp& r, Ticks a, Ticks b) noexcept {
  if (r.identity()) return true;
  WarpCursor c;
  for (Ticks t = a; t < b; t = r.nextKnot(t, c))  // (linear between two knots: still where both ends are)
    if (r.fwd(t, c) != t) return false;
  return r.fwd(b, c) == b;
}

Ticks playedEnd(const TimeWarp& r, const ClipSlot& c) noexcept {
  const Ticks end = c.end();
  if (r.identity() || (c.audio && c.audio->playedTime)) return end;
  if (c.audio && c.audio->warp == AudioWarp::Off) return end + std::max<Ticks>(0, r.fwd(c.start()) - c.start());  // (only its start moves)
  return std::max(end, r.fwd(end));
}

TrackId laneWarpOwner(const Track& home, const AutomationLane& lane) noexcept {
  return isTrackParam(lane.param.kind) || isDeviceParamKind(lane.param.kind) ? home.id : TrackId{};
}

}  // namespace pq::doc
