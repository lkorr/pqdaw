// GU2.1 (docs/plans/GU2.md): the groove editing state and the rows' marks — see groove_strip.h; the window is
// groove_window.cpp, the optional curves on the rows groove_overlay.cpp. Cost: closed, a paint looks the visible rows' marks
// up in a list rebuilt once per document snapshot; a gesture dispatches at most once per frame (each replacing the
// gesture's previous step).

#include "groove_strip.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <utility>

#include "groove_window.h"
#include "internal.h"
#include "pq/core/grid.h"
#include "pq/document/commands.h"
#include "pq/document/region_groove.h"
#include "pq/ui/overlay.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/document/edit_notes.h"

namespace pq::views::arrangement {

using namespace pq::ui;

// --- the region --------------------------------------------------------------------------------------------------

GrooveStrip::GrooveStrip(ArrangementView& view) : view_(view), self_(std::make_shared<GrooveStrip*>(this)) {}

GrooveStrip::~GrooveStrip() { *self_ = nullptr; }

const doc::GrooveSection* GrooveStrip::find(doc::GrooveId target, Ticks start) const noexcept {
  const doc::Snapshot& p = view_.context().doc();
  if (!p) return nullptr;
  if (const doc::GrooveSlot* g = doc::findGroove(*p, target))
    for (const doc::GrooveSection& r : g->sections)
      if (r.range.start == start) return &r;
  return nullptr;
}

namespace {

// Every node where it is written: the groove warps nothing (a draft stays a draft).
bool straight(const doc::GrooveLayers& g) { return doc::grooveLayersIsStraight(g); }

// A span in bars / beats for the header ("1 bar", "2 bars", "1 beat", "3 beats"; else ticks).
std::string spanText(Ticks period, Ticks beat, Ticks bar) {
  auto plural = [](Ticks n, const char* one) { return std::to_string(n) + " " + one + (n == 1 ? "" : "s"); };
  if (bar > 0 && period % bar == 0) return plural(period / bar, "bar");
  if (beat > 0 && period % beat == 0) return plural(period / beat, "beat");
  return std::to_string(period) + " ticks";
}

}  // namespace

const doc::GrooveSection* GrooveStrip::region() const noexcept {
  if (draft_) return &*draft_;
  return targets_.empty() ? nullptr : find(targets_.front(), start_);
}

std::vector<doc::GrooveId> GrooveStrip::allTargets() const {
  std::vector<doc::GrooveId> out;
  for (const GrooveGroup& x : groups_)
    for (const GrooveGroup::Piece& q : x.pieces)
      for (const doc::GrooveId g : q.targets)
        if (std::find(out.begin(), out.end(), g) == out.end()) out.push_back(g);
  return out;
}

bool GrooveStrip::isTargetGroove(doc::GrooveId g) const noexcept { return std::find(targets_.begin(), targets_.end(), g) != targets_.end(); }

bool GrooveStrip::isTarget(doc::TrackId t) const noexcept {
  if (!tracks_.empty()) return std::find(tracks_.begin(), tracks_.end(), t) != tracks_.end();
  if (targets_.empty()) return false;
  const doc::Snapshot& p = view_.context().doc();
  const doc::GrooveSlot* g = p ? doc::trackGroove(*p, t) : nullptr;
  return g != nullptr && isTargetGroove(g->id);
}

bool GrooveStrip::isOpen(doc::GrooveId g, const doc::GrooveSection& r) const noexcept {
  if (draft_ || focus_ >= groups_.size()) return false;
  const auto& ps = groups_[focus_].pieces;
  return std::any_of(ps.begin(), ps.end(), [&](const GrooveGroup::Piece& q) {
    return q.range == r.range && std::find(q.targets.begin(), q.targets.end(), g) != q.targets.end();
  });
}

void GrooveStrip::adoptLayer() {
  // GL.1 / GL.4: a section whose edited layer is off but whose other layer is on opens on the one it has; every target
  // then edits the first one's layer.
  const doc::GrooveSection* r = region();
  if (targets_.empty() || r == nullptr) return;
  ViewContext& ctx = view_.context();
  ctx.followGrooveLayer(targets_.front(), r->groove);
  const doc::GrooveLayer l = ctx.grooveLayer(targets_.front(), &r->groove);
  for (const doc::GrooveId g : targets_) ctx.setGrooveLayer(g, l);
}

void GrooveStrip::keep(bool on) {
  if (kept_ == on) return;
  kept_ = on;
  if (on) view_.automation().setMode(false);  // one overlay on the rows at a time
  view_.context().setStatus(on ? "Groove lines stay visible: drag a point to warp, click a section to open it (View menu: off)"
                               : "Groove lines show while the groove window is open");
  view_.grooveOverlay().clearHover();
  view_.lanes().markDirty();
  view_.markAxisDirty();
}

void GrooveStrip::leaveMode() {
  automationWas_ = false;
  if (open()) close();
  if (kept_) keep(false);
}

void GrooveStrip::openWindow() {
  if (window_ == nullptr) {
    automationWas_ = view_.automation().mode();
    if (automationWas_) {
      view_.automation().setMode(false);
      automationWas_ = true;
    }
    window_ = openGrooveWindow(view_, *this, self_);
  }
  refresh();
  view_.lanes().markDirty();
  view_.markAxisDirty();
}

void GrooveStrip::windowClosed() {
  if (window_ == nullptr) return;
  window_ = nullptr;
  close();
}

bool GrooveStrip::openOn(doc::GrooveId target, Ticks start) { return openOnSet({target}, start); }

bool GrooveStrip::openOnSet(std::vector<doc::GrooveId> targets, Ticks start) {
  std::erase_if(targets, [&](doc::GrooveId g) { return !find(g, start); });
  if (targets.empty()) return false;
  if (open() && !draft_ && targets == targets_ && start == start_) return true;
  if (!adopt(std::move(targets), start)) return false;
  openWindow();
  return true;
}

bool GrooveStrip::adopt(std::vector<doc::GrooveId> targets, Ticks start) {
  std::erase_if(targets, [&](doc::GrooveId g) { return !find(g, start); });
  if (targets.empty()) return false;
  if (gesture_) endGesture(true);
  draft_.reset();
  split_ = {};
  targets_ = std::move(targets);
  start_ = start;
  want_ = find(targets_.front(), start)->range;
  span_ = want_;
  tracks_.clear();  // every track that plays them
  for (const doc::GrooveId g : targets_)
    for (const doc::TrackId t : doc::grooveUsers(*view_.context().doc(), g)) tracks_.push_back(t);
  const doc::GrooveSection& sec = *find(targets_.front(), start);
  GrooveGroup g;
  g.layers = sec.groove;
  g.warpsAutomation = sec.warpsAutomation;
  g.pieces.push_back({targets_, sec.range, tracks_});
  g.tracks = tracks_;
  g.label = grooveMarkLabel(sec.groove);
  g.colour = colourOf(sec.groove);
  groups_.clear();
  groups_.push_back(std::move(g));
  focus_ = 0;
  adoptLayer();
  if (open()) refresh();
  return true;
}

void GrooveStrip::show() {
  if (!targets_.empty() && region()) openWindow();
}

std::vector<doc::GrooveId> GrooveStrip::setFor(doc::TrackId track, Ticks start, std::span<const doc::TrackId> selected) const {
  const doc::Snapshot& p = view_.context().doc();
  const doc::GrooveSlot* own = p ? doc::trackGroove(*p, track) : nullptr;
  if (own == nullptr) return {};
  std::vector<doc::GrooveId> out{own->id};
  const doc::GrooveSection* base = find(own->id, start);
  if (!base || std::find(selected.begin(), selected.end(), track) == selected.end()) return out;
  for (const doc::TrackId t : selected) {
    const doc::GrooveSlot* g = doc::trackGroove(*p, t);
    if (g == nullptr || std::find(out.begin(), out.end(), g->id) != out.end()) continue;
    if (const doc::GrooveSection* r = find(g->id, start); r && r->range == base->range && r->groove == base->groove) out.push_back(g->id);
  }
  return out;
}

void GrooveStrip::close() {
  if (editor.dragging()) editor.cancelDrag();
  if (gesture_) endGesture(false);
  draft_.reset();
  split_ = {};
  targets_.clear();
  tracks_.clear();
  groups_.clear();
  focus_ = 0;
  steps_ = 0;
  counted_ = {};
  if (GrooveWindow* w = std::exchange(window_, nullptr)) closeGrooveWindow(*w);
  if (std::exchange(automationWas_, false) && !kept_) view_.automation().setMode(true);
  view_.grooveOverlay().clearHover();
  view_.lanes().markDirty();
  view_.markAxisDirty();
}

bool GrooveStrip::escape() {
  if (editor.dragging()) {  // a row's node drag
    editor.cancelDrag();
    endGesture(false);
    if (!open()) close();  // its set was never shown
    view_.lanes().markDirty();
    return true;
  }
  if (!open()) return false;
  close();
  return true;
}

std::vector<doc::TrackId> GrooveStrip::selectionTargets() const {
  std::vector<doc::TrackId> out;
  const doc::Snapshot& p = view_.context().doc();
  if (!p) return out;
  auto add = [&](doc::TrackId t) {
    if (t.valid() && std::find(out.begin(), out.end(), t) == out.end()) out.push_back(t);
  };
  struct Inside {  // a selected group stands for every track inside it (a group's own section warps only its lanes)
    decltype(add)& add;
    void operator()(const doc::Track& t) {
      for (const doc::TrackPtr& c : t.children) {
        add(c->id);
        (*this)(*c);
      }
    }
  } inside{add};
  for (const doc::TrackId t : view_.selection().tracks) {
    const doc::Track* track = doc::findTrackPtr(*p, t);
    if (track == nullptr) continue;
    add(t);
    inside(*track);
  }
  return out;
}

bool GrooveStrip::openFromSelection() {
  ViewContext& ctx = view_.context();
  const doc::Snapshot& p = ctx.doc();
  if (!p) return false;
  std::vector<doc::TrackId> tracks = selectionTargets();
  if (tracks.empty())  // nothing selected: every track
    doc::forEachTrack(*p, [&](const doc::Track& t, const doc::Track*) {
      if (t.kind == doc::TrackKind::Midi || t.kind == doc::TrackKind::Audio) tracks.push_back(t.id);
    });
  if (tracks.empty()) {
    ctx.setStatus("Groove: add a track first");
    return false;
  }
  const auto& t = view_.selection().time;
  TickRange range{};
  if (t && t->end > t->start) {
    range = *t;
  } else {  // the whole song, to a bar line, at least 4 bars
    const TimeSigMap& sigs = p->timeline->sigMap;
    range = {0, sigs.barToTicks(std::max<int64_t>(4, sigs.ticksToBarBeat(std::max<Ticks>(view_.songEnd() - 1, 0)).bar + 1))};
  }
  return edit(std::move(tracks), range);
}

void GrooveStrip::toggle() {
  if (open()) close();
  else (void)openFromSelection();
}

void GrooveStrip::selectionChanged() {
  if (!open() || gesture_) return;
  const auto& t = view_.selection().time;
  if (!t || t->end <= t->start) return;
  std::vector<doc::TrackId> tracks = selectionTargets();
  const TickRange r{std::max<Ticks>(0, t->start), t->end};
  if (tracks.empty() || (tracks == tracks_ && r == want_)) return;
  (void)edit(std::move(tracks), r);
}

bool GrooveStrip::edit(std::vector<doc::TrackId> tracks, TickRange range) {
  ViewContext& ctx = view_.context();
  const doc::Snapshot& cur = ctx.doc();
  if (!cur || tracks.empty() || range.end <= range.start) return false;
  if (gesture_) endGesture(true);
  Result<doc::ops::GrooveSplit> split = doc::ops::splitGrooves(*cur, ctx.store().ids(), tracks);
  if (!split) {
    ctx.setStatus("Groove: " + split.error().message);
    return false;
  }
  // The project as the first edit finds it: the targets' own grooves made.
  doc::Snapshot p = cur;
  if (!split->commands.empty()) {
    doc::ChangeSet changes;
    Result<doc::Snapshot> q = doc::apply(cur, doc::Command{doc::Batch{"Groove", split->commands}}, changes);
    if (!q) {
      ctx.setStatus("Groove: " + q.error().message);
      return false;
    }
    p = std::move(*q);
  }
  std::vector<doc::GrooveId> targets = split->grooves;
  // From the beat the range starts in: a pattern that began inside a beat would leave straight scraps beside itself.
  const TimeSigMap& sigs = p->timeline->sigMap;
  const Ticks from = std::max<Ticks>(0, range.start), bar0 = sigs.barToTicks(sigs.ticksToBarBeat(from).bar);
  const Ticks beat = std::max<Ticks>(1, ticksPerBeat(sigs.signatureAt(from)));
  const Ticks start = bar0 + (from - bar0) / beat * beat;
  // The focus stays where it was while the same tracks and range are shown again (after an edit, an undo).
  std::optional<std::pair<doc::GrooveId, Ticks>> keep;
  size_t fallback = 0;
  if (tracks == tracks_ && want_ == TickRange{from, range.end} && !targets_.empty()) {
    keep = std::pair{targets_.front(), start_};
    fallback = focus_;
  }
  if (editor.dragging()) editor.cancelDrag();
  tracks_ = std::move(tracks);
  want_ = {from, range.end};
  split_ = std::move(*split);
  seen_ = cur->grooves;
  findSteps(*p, start);
  regroup(*p, targets, start, range.end, keep, fallback);
  openWindow();
  return true;
}

namespace {

constexpr doc::ParamKind kCurveKinds[] = {doc::ParamKind::GrooveSwing, doc::ParamKind::GrooveHardness, doc::ParamKind::GrooveMode};
constexpr doc::GrooveLayer kCurveLayers[] = {doc::GrooveLayer::Beat, doc::GrooveLayer::Bar};

// Two equal points are the hold that keeps a section at its own value; anything else in the range was drawn.
bool variesIn(const doc::AutomationLane& l, TickRange r) {
  const doc::Breakpoint* first = nullptr;
  size_t n = 0;
  for (const doc::Breakpoint& b : l.points) {
    if (b.tick < r.start || b.tick >= r.end) continue;
    if (first == nullptr) first = &b;
    if (++n > 2 || b.value != first->value) return true;
  }
  return false;
}

// Two grooves that both play `s` in `r`: whether their curves are the same there too.
bool sameCurves(const doc::Project& p, doc::GrooveId a, doc::GrooveId b, const doc::GrooveSection& s, TickRange r) {
  for (const doc::ParamKind k : kCurveKinds)
    for (const doc::GrooveLayer l : kCurveLayers)
      if (doc::ops::grooveCurve(p, a, k, l, s, r) != doc::ops::grooveCurve(p, b, k, l, s, r)) return false;
  return true;
}

// What `sections` play in [start, end): whole periods each, a part of a section from where the range cuts it; `gap` gets
// the straight stretches between them (one shorter than the pattern before it is that pattern's remainder: skipped).
struct Part {
  TickRange range;
  const doc::GrooveSection* section = nullptr;  // null: straight
};
std::vector<Part> partsIn(const doc::GrooveSlot& g, Ticks start, Ticks end, Ticks beat) {
  std::vector<Part> out;
  Ticks at = start, before = beat;
  auto gap = [&](Ticks to, bool last) {
    const Ticks len = to - at;
    if (len < before && at > start) return;
    const Ticks beats = last ? std::max<Ticks>(1, (len + beat / 2) / beat) : len / beat;
    if (len > 0 && beats > 0) out.push_back({{at, at + beats * beat}, nullptr});
  };
  for (const doc::GrooveSection& s : g.sections) {  // (sorted by start)
    if (s.range.end <= start || s.range.start >= end) continue;
    const Ticks per = std::max<Ticks>(1, doc::grooveLayersPeriod(s.groove));
    gap(s.range.start, false);
    Part x{s.range, &s};
    if (s.range.start < start || s.range.end > end) {
      x.range.start = std::max(s.range.start, start);
      const Ticks to = std::min(s.range.end, end), len = to - x.range.start;
      const Ticks cycles = s.range.end > end ? (len + per / 2) / per : len / per;
      x.range.end = x.range.start + std::max<Ticks>(1, cycles) * per;
    }
    at = x.range.end;
    before = per;
    out.push_back(x);
  }
  gap(end, true);
  return out;
}

}  // namespace

void GrooveStrip::regroup(const doc::Project& p, std::span<const doc::GrooveId> slots, Ticks start, Ticks end,
                          std::optional<std::pair<doc::GrooveId, Ticks>> keep, size_t fallback) {
  groups_.clear();
  span_ = {start, end};
  const Ticks beat = std::max<Ticks>(1, ticksPerBeat(p.timeline->sigMap.signatureAt(start)));
  doc::GrooveLayers plain;  // the beat layer comes on (at 1:1, the grid's divisions); the bar layer stays off until edited
  plain.beat = layerDefault(doc::GrooveLayer::Beat, start, &plain);
  for (const doc::GrooveId id : slots) {
    const doc::GrooveSlot& slot = *doc::findGroove(p, id);
    std::vector<doc::TrackId> users;
    for (const doc::TrackId t : tracks_)
      if (const doc::GrooveSlot* g = doc::trackGroove(p, t); g != nullptr && g->id == id) users.push_back(t);
    for (const Part& x : partsIn(slot, start, end, beat)) {
      const doc::GrooveLayers& layers = x.section != nullptr ? x.section->groove : plain;
      const bool warps = x.section != nullptr && x.section->warpsAutomation;
      const std::vector<const doc::AutomationLane*> lanes = x.section != nullptr ? doc::grooveLanes(p, id) : std::vector<const doc::AutomationLane*>{};
      const bool varies = std::any_of(lanes.begin(), lanes.end(), [&](const doc::AutomationLane* l) { return variesIn(*l, x.range); });
      auto it = std::find_if(groups_.begin(), groups_.end(), [&](const GrooveGroup& g) {
        if (!(g.layers == layers) || g.warpsAutomation != warps || g.varies != varies) return false;
        // (two curves are the same groove only over the same bars)
        return !varies || (g.pieces.front().range == x.range && sameCurves(p, g.pieces.front().targets.front(), id, *x.section, x.range));
      });
      if (it == groups_.end()) {
        GrooveGroup g;
        g.layers = layers;
        g.warpsAutomation = warps;
        g.varies = varies;
        g.straight = x.section == nullptr;
        g.label = g.straight ? "Straight" : grooveMarkLabel(layers) + (varies ? " \xC2\xB7 varies" : "");
        g.colour = g.straight ? straightColour() : colourOf(layers);
        it = groups_.insert(groups_.end(), std::move(g));
      } else if (x.section != nullptr && it->straight) {  // (a stored one like the default: it has a name)
        it->straight = false;
        it->label = grooveMarkLabel(layers);
      }
      const auto q = std::find_if(it->pieces.begin(), it->pieces.end(), [&](const GrooveGroup::Piece& y) { return y.range == x.range; });
      GrooveGroup::Piece& at = q == it->pieces.end() ? it->pieces.emplace_back(GrooveGroup::Piece{{}, x.range, {}}) : *q;
      at.targets.push_back(id);
      at.tracks.insert(at.tracks.end(), users.begin(), users.end());
      for (const doc::TrackId t : users)
        if (std::find(it->tracks.begin(), it->tracks.end(), t) == it->tracks.end()) it->tracks.push_back(t);
    }
  }
  std::stable_partition(groups_.begin(), groups_.end(), [](const GrooveGroup& g) { return !g.straight; });
  for (GrooveGroup& g : groups_)
    std::stable_sort(g.pieces.begin(), g.pieces.end(), [](const GrooveGroup::Piece& a, const GrooveGroup::Piece& b) { return a.range.start < b.range.start; });
  size_t at = std::min(fallback, groups_.empty() ? 0 : groups_.size() - 1);
  if (keep) {
    auto holds = [&](const GrooveGroup& g) {
      return std::any_of(g.pieces.begin(), g.pieces.end(), [&](const GrooveGroup::Piece& q) {
        return keep->second >= q.range.start && keep->second < q.range.end && std::find(q.targets.begin(), q.targets.end(), keep->first) != q.targets.end();
      });
    };
    if (const auto it = std::find_if(groups_.begin(), groups_.end(), holds); it != groups_.end()) at = static_cast<size_t>(it - groups_.begin());
  }
  setFocus(p, at);
}

void GrooveStrip::setFocus(const doc::Project& p, size_t i) {
  if (i >= groups_.size()) return;
  focus_ = i;
  const GrooveGroup& g = groups_[i];
  targets_.clear();
  for (const GrooveGroup::Piece& q : g.pieces)
    for (const doc::GrooveId t : q.targets)
      if (std::find(targets_.begin(), targets_.end(), t) == targets_.end()) targets_.push_back(t);
  start_ = g.pieces.front().range.start;
  // Stored exactly as shown, or a draft (straight there, a part of a section, a split still to do).
  const bool stored = split_.commands.empty() && std::all_of(g.pieces.begin(), g.pieces.end(), [&](const GrooveGroup::Piece& q) {
    return std::all_of(q.targets.begin(), q.targets.end(), [&](doc::GrooveId id) {
      const doc::GrooveSlot* slot = doc::findGroove(p, id);
      return slot != nullptr && std::any_of(slot->sections.begin(), slot->sections.end(), [&](const doc::GrooveSection& r) { return r.range == q.range && r.groove == g.layers; });
    });
  });
  draft_.reset();
  if (!stored) {
    doc::GrooveSection d;
    d.range = g.pieces.front().range;
    d.groove = g.layers;
    d.warpsAutomation = g.warpsAutomation;
    draft_ = std::move(d);
  }
  adoptLayer();
}

void GrooveStrip::focus(size_t group) {
  if (group == focus_ || group >= groups_.size()) return;
  if (editor.dragging()) editor.cancelDrag();
  if (gesture_) {  // (stored: the groups are made again)
    const std::pair<doc::GrooveId, Ticks> want{groups_[group].pieces.front().targets.front(), groups_[group].pieces.front().range.start};
    endGesture(true);
    for (size_t i = 0; i < groups_.size(); ++i)
      for (const GrooveGroup::Piece& q : groups_[i].pieces)
        if (q.range.start == want.second && std::find(q.targets.begin(), q.targets.end(), want.first) != q.targets.end()) group = i;
  }
  if (group >= groups_.size()) return;
  setFocus(*view_.context().doc(), group);
  refresh();
  view_.lanes().markDirty();
}

bool GrooveStrip::focusAt(doc::TrackId track, Ticks tick) {
  for (size_t i = 0; i < groups_.size(); ++i) {
    for (const GrooveGroup::Piece& q : groups_[i].pieces)
      if (tick >= q.range.start && tick < q.range.end && std::find(q.tracks.begin(), q.tracks.end(), track) != q.tracks.end()) {
        focus(i);
        return true;
      }
  }
  return false;
}

void GrooveStrip::rebuild() {
  if (!open() || tracks_.empty()) return;
  (void)edit(std::vector<doc::TrackId>(tracks_), TickRange(want_));
}

// --- what it shows -----------------------------------------------------------------------------------------------

std::string GrooveStrip::trackLabel() const { return groups_.empty() ? std::string{} : tracksOf(focus_); }

std::string GrooveStrip::rangeLabel() const { return groups_.empty() ? std::string{} : barsOf(focus_); }

std::string GrooveStrip::tracksOf(size_t i) const {
  const doc::Snapshot& p = view_.context().doc();
  if (!p || i >= groups_.size()) return {};
  std::vector<doc::TrackId> ts = groups_[i].tracks;
  std::string out;
  if (ts.size() <= 2) {
    for (const doc::TrackId t : ts)
      if (const doc::Track* x = doc::findTrackPtr(*p, t)) out += (out.empty() ? "" : ", ") + x->name;
    return out;
  }
  // Their numbers, as the headers show them, in order.
  std::vector<int> n;
  int at = 0;
  doc::forEachTrack(*p, [&](const doc::Track& t, const doc::Track*) {
    if (t.kind == doc::TrackKind::Master || t.kind == doc::TrackKind::Return) return;
    ++at;
    if (std::find(ts.begin(), ts.end(), t.id) != ts.end()) n.push_back(at);
  });
  for (size_t k = 0; k < n.size(); ++k) {
    size_t e = k;
    while (e + 1 < n.size() && n[e + 1] == n[e] + 1) ++e;
    out += (out.empty() ? "Tracks " : ", ") + std::to_string(n[k]);
    if (e >= k + 2) {  // a run: "3 – 6"
      out += " \xE2\x80\x93 " + std::to_string(n[e]);
      k = e;
    }
  }
  return out;
}

std::string GrooveStrip::barsOf(size_t i) const {
  const doc::Snapshot& p = view_.context().doc();
  if (!p || i >= groups_.size()) return {};
  const TimeSigMap& sigs = p->timeline->sigMap;
  std::vector<std::pair<int64_t, int64_t>> bars;
  for (const GrooveGroup::Piece& q : groups_[i].pieces) {
    const int64_t a = sigs.ticksToBarBeat(q.range.start).bar + 1, b = sigs.ticksToBarBeat(std::max(q.range.start, q.range.end - 1)).bar + 1;
    if (!bars.empty() && a <= bars.back().second + 1) bars.back().second = std::max(bars.back().second, b);
    else bars.emplace_back(a, b);
  }
  std::string out = bars.size() == 1 && bars[0].first == bars[0].second ? "bar " : "bars ";
  for (size_t k = 0; k < bars.size(); ++k) {
    if (k == 3) return out + " \xE2\x80\xA6";
    if (k != 0) out += ", ";
    out += std::to_string(bars[k].first);
    if (bars[k].second != bars[k].first) out += " \xE2\x80\x93 " + std::to_string(bars[k].second);
  }
  return out;
}

doc::GrooveLayer GrooveStrip::groupLayer(size_t i) const {
  if (i == focus_) return layer();
  const GrooveGroup& g = groups_[i];
  const doc::GrooveLayer l = view_.context().grooveLayer(g.pieces.front().targets.front(), &g.layers);
  if (doc::grooveLayer(g.layers, l).period >= 2) return l;
  return l == doc::GrooveLayer::Bar ? doc::GrooveLayer::Beat : doc::GrooveLayer::Bar;  // (that one is off: the one that plays)
}

doc::GrooveLayers GrooveStrip::layersOf(size_t i) const {
  if (i >= groups_.size()) return {};
  if (i == focus_) return shownLayers();
  doc::GrooveLayers l = groups_[i].layers;
  if (gesture_ && gesture_->all && !groups_[i].straight) {
    doc::Groove& g = doc::grooveLayer(l, groupLayer(i));
    g = groove::withSwingPercent(g, groove::swingPercentOf(g) + gesture_->by);
  }
  return l;
}

ViewContext& GrooveStrip::viewContext() const noexcept { return view_.context(); }

bool GrooveStrip::showAutomation(doc::ParamKind k) {
  const doc::TrackId t = tracks_.empty() ? doc::TrackId{} : tracks_.front();
  if (targets_.empty() || !t.valid()) return false;
  if (!split_.commands.empty()) {  // the targets' own groove has to exist first
    status("Groove: change the groove first, then automate it");
    return false;
  }
  view_.context().showAutomation(t, doc::ParamRef::groove(k, targets_.front(), layer()));
  return true;
}

std::optional<doc::ParamRef> GrooveStrip::paramRef(doc::ParamKind k) const {  // MM.1
  if (targets_.empty() || !split_.commands.empty()) return std::nullopt;
  return doc::ParamRef::groove(k, targets_.front(), layer());
}

Ticks GrooveStrip::periodTicks(Period p, Ticks at) const noexcept {
  const doc::Snapshot& s = view_.context().doc();
  return groove::periodTicks(p, s ? s->timeline->sigMap.signatureAt(at) : TimeSignature{});
}

std::optional<GrooveStrip::Period> GrooveStrip::periodChoice() const {
  const doc::Snapshot& s = view_.context().doc();
  return groove::periodChoice(layer(), shown().period, s ? s->timeline->sigMap.signatureAt(start_) : TimeSignature{});
}

doc::GrooveLayer GrooveStrip::layer() const {
  const doc::GrooveSection* r = region();
  return view_.context().grooveLayer(target(), r ? &r->groove : nullptr);
}

void GrooveStrip::setLayer(doc::GrooveLayer l) {
  if (l == layer()) return;
  if (editor.dragging()) editor.cancelDrag();
  if (gesture_) endGesture(true);
  for (const doc::GrooveId g : targets_) view_.context().setGrooveLayer(g, l);  // (notifies: the rows, the roll, the circuit)
  refresh();
  view_.lanes().markDirty();
}

doc::Groove GrooveStrip::layerDefault(doc::GrooveLayer l, Ticks at, const doc::GrooveLayers* section) const {
  const doc::Snapshot& p = view_.context().doc();
  if (!p) return groove::layerDefault(l, TimeSignature{}, 0, section);
  const TimeSigMap& sigs = p->timeline->sigMap;
  doc::Groove g = groove::layerDefault(l, sigs.signatureAt(at), groove::gridCell(Grid(view_.context().grid(), sigs, view_.pxPerTick()), at),
                                       section);
  if (l == doc::GrooveLayer::Beat) {  // BR25.C: a grid drawn fine by the zoom gave steps that no note is on
    int64_t n = g.divisions;
    while (n > 4 && n % 2 == 0) n /= 2;
    if (steps_ != 0 && n % steps_ == 0) n = std::min(n, steps_);
    g = doc::grooveStart(g.period, n);
  }
  return g;
}

const doc::Groove& GrooveStrip::layerShown(const doc::GrooveLayers& l, Ticks at, doc::Groove& scratch, doc::GrooveLayer which) const {
  const doc::Groove& g = doc::grooveLayer(l, which);
  if (g.period >= 2) return g;
  scratch = layerDefault(which, at, &l);
  return scratch;
}

doc::GrooveLayer GrooveStrip::layerOf(doc::GrooveId g, const doc::GrooveLayers& l) const {
  return view_.context().grooveLayer(g, &l);
}

const doc::GrooveLayers& GrooveStrip::shownLayers() const {
  static const doc::GrooveLayers none{};  // lint-static-ok: immutable (UI thread)
  const doc::GrooveSection* r = region();
  if (!r) return none;
  if (!(gesture_ && gesture_->shown)) return r->groove;
  layersScratch_ = r->groove;
  doc::grooveLayer(layersScratch_, layer()) = *gesture_->shown;
  return layersScratch_;
}

const doc::Groove& GrooveStrip::shown() const {
  static const doc::Groove none{};  // lint-static-ok: immutable (UI thread)
  if (gesture_ && gesture_->shown) return *gesture_->shown;
  if (const doc::GrooveSection* r = region()) return layerShown(r->groove, start_, virtual_, layer());
  return none;
}

std::string GrooveStrip::spanLabel() const {
  const doc::Groove& g = shown();
  if (g.period < 2) return {};
  const doc::Snapshot& s = view_.context().doc();
  const TimeSignature sig = s ? s->timeline->sigMap.signatureAt(start_) : TimeSignature{};
  const Ticks beat = ticksPerBeat(sig), bar = beat * std::max<int32_t>(1, sig.numerator);
  // GL.6: the section's meter as it would be with the shown layer ("7 × 3 · 2+2+3"), the edited layer's MOS after it
  doc::GrooveLayers l = region() != nullptr ? shownLayers() : doc::GrooveLayers{};
  doc::grooveLayer(l, layer()) = g;
  const doc::GrooveMeter m = doc::grooveMeter(doc::normalizeGrooveLayers(l));
  std::string text = doc::grooveMeterLabel(m);
  if (g.mos.on() && g.hardness != 0.0f) text += " \xC2\xB7 " + doc::grooveMosLabel(doc::grooveSoundingMos(g));  // (at 1:1 it is the division)
  if (m.beats <= 1) return text;  // (a lone beat layer: "4 per beat")
  return text + " over " + spanText(m.period, beat, bar);
}

const GrooveStrip::Composed& GrooveStrip::composed(const doc::GrooveLayers& l) const {
  const uint64_t key = doc::grooveLayersHash(l);
  for (const Composed& c : composedCache_)
    if (c.key == key) return c;
  if (composedCache_.size() >= 64) composedCache_.clear();  // (a handful of distinct sections in practice)
  Composed c;
  c.key = key;
  doc::grooveComposed(l, doc::GrooveFollow::Both, c.period, c.nodes);
  Ticks p = 0;
  std::vector<WarpNode> scratch;
  doc::grooveComposed(l, doc::GrooveFollow::Bar, p, scratch);
  c.barWarps = p != 0;
  doc::grooveComposed(l, doc::GrooveFollow::Beat, p, scratch);
  c.beatWarps = p != 0;
  composedCache_.push_back(std::move(c));
  return composedCache_.back();
}

bool GrooveStrip::otherLayerWarps(const doc::GrooveLayers& l, doc::GrooveLayer which) const {
  const Composed& c = composed(l);
  return which == doc::GrooveLayer::Bar ? c.beatWarps : c.barWarps;
}

bool GrooveStrip::showsComposed() const { return region() != nullptr && otherLayerWarps(shownLayers(), layer()); }

int64_t GrooveStrip::divisions() const {
  const doc::Groove& g = shown();
  return g.period > 0 ? g.divisions : 0;
}

// --- edits -------------------------------------------------------------------------------------------------------

doc::ops::EditResult GrooveStrip::withSplit(const std::function<doc::ops::EditResult(const doc::Project&)>& edit) const {
  // In a gesture each step replaces the one before it, so it is made from the document the gesture began on.
  const doc::Snapshot& base = gesture_ && gesture_->base_doc ? gesture_->base_doc : view_.context().doc();
  return doc::ops::withGrooveSplit(base, split_, edit);
}

doc::ops::EditResult GrooveStrip::groupEdit(const doc::Project& p, size_t i, doc::GrooveLayer l, const doc::Groove& g, const std::string& label) const {
  const GrooveGroup& x = groups_[i];
  return doc::ops::chainEdits(p, x.pieces.size(), [&](size_t k, const doc::Project& q) -> doc::ops::EditResult {
    const GrooveGroup::Piece& piece = x.pieces[k];
    doc::GrooveSection sec;
    sec.range = piece.range;
    sec.warpsAutomation = i == focus_ ? region()->warpsAutomation : x.warpsAutomation;
    sec.groove = i == focus_ ? region()->groove : x.layers;
    doc::ops::EditResult e = doc::ops::chainEdits(q, 2, [&](size_t step, const doc::Project& r) {
      // A part from a section's start on: the rest of it stays.
      const bool part = step == 0 && std::any_of(piece.targets.begin(), piece.targets.end(), [&](doc::GrooveId id) {
        const auto& ss = doc::findGroove(r, id)->sections;
        return std::any_of(ss.begin(), ss.end(), [&](const doc::GrooveSection& o) { return o.range.start == piece.range.start && o.range.end > piece.range.end; });
      });
      if (step == 0) return doc::ops::clearGrooveRange(r, part ? std::span<const doc::GrooveId>(piece.targets) : std::span<const doc::GrooveId>{}, piece.range, label);
      return doc::ops::setGrooveLayer(r, piece.targets, sec, l, g, label);
    });
    if (e) doc::ops::holdGrooveAutomation(q, view_.context().store().ids(), piece.targets, l, doc::ops::grooveSectionWithLayer(sec, l, g).range, g, *e);
    return e;
  });
}

doc::ops::EditResult GrooveStrip::layerEdit(const doc::Groove& g, std::string label) const {
  return withSplit([&](const doc::Project& p) { return groupEdit(p, focus_, layer(), g, label); });
}

doc::ops::EditResult GrooveStrip::allSwingEdit(double percent) const {
  return withSplit([&](const doc::Project& p) {
    return doc::ops::chainEdits(p, groups_.size(), [&](size_t i, const doc::Project& q) -> doc::ops::EditResult {
      if (groups_[i].straight) return doc::ops::clearGrooveRange(q, {}, {0, 1}, "Swing All");  // (nothing)
      const doc::GrooveLayer l = groupLayer(i);
      const doc::Groove& g = doc::grooveLayer(groups_[i].layers, l);
      return groupEdit(q, i, l, groove::withSwingPercent(g, groove::swingPercentOf(g) + percent), "Swing All");
    });
  });
}

void GrooveStrip::beginAllSwing() {
  beginGesture("Swing All");
  if (gesture_) gesture_->all = true;
}

void GrooveStrip::previewAllSwing(double percent) {
  if (!gesture_ || !gesture_->all || gesture_->by == percent) return;
  gesture_->by = percent;
  if (!groups_[focus_].straight) gesture_->shown = doc::normalizeGroove(groove::withSwingPercent(gesture_->base, groove::swingPercentOf(gesture_->base) + percent));
  gesture_->pending = gesture_->shown ? *gesture_->shown : gesture_->base;
  if (view_.lanes().tree()) requestFlush();
  else flush();
  refresh();
  view_.lanes().markDirty();
}

bool GrooveStrip::makeSame() {
  const doc::GrooveSection* r = region();
  if (r == nullptr || groups_.size() < 2) return false;
  if (gesture_) endGesture(true);
  const bool plain = groups_[focus_].straight;
  doc::GrooveSection sec = *region();
  sec.range = span_;
  const std::vector<doc::GrooveId> all = allTargets();
  const GrooveGroup::Piece from = groups_[focus_].pieces.front();
  constexpr size_t kCurves = std::size(kCurveKinds) * std::size(kCurveLayers);
  constexpr const char* kWhat = "Make All the Same";
  bool curved = false;
  const doc::ops::EditResult e = withSplit([&](const doc::Project& p) {
    if (plain) return doc::ops::clearGrooveRange(p, all, span_, kWhat);
    return doc::ops::chainEdits(p, 1 + kCurves, [&](size_t c, const doc::Project& u) -> doc::ops::EditResult {
      if (c == 0) return doc::ops::setGrooveSections(u, all, std::nullopt, sec, kWhat);
      // Its over-time curves everywhere too, at their bars (level before and after them); where it has none, the others' go.
      const doc::ParamKind kind = kCurveKinds[(c - 1) / 2];
      const doc::GrooveLayer l = kCurveLayers[(c - 1) % 2];
      if (doc::grooveLayer(sec.groove, l).period < 2) return doc::ops::clearGrooveRange(u, {}, span_, kWhat);  // (nothing)
      TickRange over = span_;
      for (const doc::GrooveSection& s : doc::findGroove(u, all.front())->sections)
        if (s.range.start == span_.start) over = s.range;  // (as stored: whole periods)
      // (a long pattern's piece can end after the stored section: the curve is cut there)
      std::vector<doc::Breakpoint> pts =
          doc::ops::grooveCurve(p, from.targets.front(), kind, l, sec, {from.range.start, std::min(from.range.end, over.end)});
      if (!pts.empty()) {
        curved = true;
        if (pts.front().tick > over.start) pts.insert(pts.begin(), doc::Breakpoint{over.start, pts.front().value, 0.0f, {}});
        if (pts.back().tick < over.end - 1) pts.push_back(doc::Breakpoint{over.end - 1, pts.back().value, 0.0f, {}});
      }
      return doc::ops::setGrooveAutomation(u, view_.context().store().ids(), all, kind, l, over, pts, kWhat);
    });
  });
  if (!commit(e, kWhat)) return false;
  if (curved) status(from.range == span_ ? "Make All the Same: with the picked groove's curve"
                                         : "Make All the Same: with the picked groove's curve, level before and after its own bars");
  return true;
}

const doc::AutomationLane* GrooveStrip::automation(doc::ParamKind k) const {
  if (targets_.empty() || !split_.commands.empty()) return nullptr;
  const doc::Snapshot& p = view_.context().doc();
  if (!p) return nullptr;
  for (const doc::AutomationLane* l : doc::grooveLanes(*p, targets_.front()))
    if (l->param == doc::ParamRef::groove(k, targets_.front(), layer())) return l;
  return nullptr;
}

bool GrooveStrip::automated(doc::ParamKind k) const {
  const doc::AutomationLane* l = automation(k);
  const doc::GrooveSection* r = region();
  if (l == nullptr || r == nullptr) return false;
  return variesIn(*l, r->range);
}

bool GrooveStrip::setAutomationCurve(doc::ParamKind k, std::span<const doc::Breakpoint> points) {
  if (region() == nullptr) return false;
  if (gesture_) endGesture(true);
  // The section first where there is none yet (the envelope belongs to it), in the same undo step.
  doc::DocumentStore& st = view_.context().store();
  if (!st.beginGesture("Groove Automation")) return false;
  const bool stored = !draft_ || commitLayer(shown(), "Groove Automation", true);
  const doc::GrooveSection* r = region();
  const bool ok = stored && r != nullptr &&
                  groove::storeEdit(view_.context(), doc::ops::chainEdits(*view_.context().doc(), groups_[focus_].pieces.size(), [&](size_t i, const doc::Project& p) {
                    // The same curve from each stretch's start.
                    const GrooveGroup::Piece& q = groups_[focus_].pieces[i];
                    const Ticks by = q.range.start - r->range.start;
                    std::vector<doc::Breakpoint> pts;
                    for (doc::Breakpoint b : points) {
                      b.tick += by;
                      if (b.tick < q.range.end) pts.push_back(b);
                    }
                    return doc::ops::setGrooveAutomation(p, st.ids(), q.targets, k, layer(), q.range, pts);
                  }), "Groove Automation");
  if (ok) (void)st.commitGesture();
  else (void)st.cancelGesture();
  rebuild();
  return ok;
}

void GrooveStrip::status(std::string text) { view_.context().setStatus(std::move(text)); }

bool GrooveStrip::setGroove(const doc::Groove& g, std::string_view what) {
  const doc::GrooveSection* cur = region();
  if (!cur) return false;
  if (doc::ops::grooveSectionWithLayer(*cur, layer(), g).groove == cur->groove) return false;
  return commitLayer(g, what, true);
}

bool GrooveStrip::commit(const doc::ops::EditResult& e, std::string_view what) {
  if (!groove::storeEdit(view_.context(), e, what)) return false;
  draft_.reset();  // stored
  split_.commands.clear();
  if (open()) rebuild();
  else refresh();
  return true;
}

bool GrooveStrip::commitLayer(const doc::Groove& g, std::string_view what, bool storeDraft) {
  if (gesture_) endGesture(true);
  const doc::GrooveSection* cur = region();
  if (!cur) return false;
  // GR.14 / GM.2: the period on a straight draft changes the draft only; a groove control stores it (its divisions are
  // the tracks' grid there).
  if (draft_ && !storeDraft) {
    doc::GrooveSection r = doc::ops::grooveSectionWithLayer(*draft_, layer(), g);
    if (straight(r.groove)) {
      draft_ = std::move(r);
      refresh();
      view_.lanes().markDirty();
      return true;
    }
  }
  return commit(layerEdit(g, std::string(what)), what);
}

bool GrooveStrip::setAutomation(bool on) {
  const doc::GrooveSection* cur = region();
  if (!cur || cur->warpsAutomation == on) return false;
  if (gesture_) endGesture(true);
  doc::GrooveSection r = *cur;
  r.warpsAutomation = on;
  if (draft_ && straight(r.groove)) {  // a straight draft only changes
    draft_ = std::move(r);
    refresh();
    view_.lanes().markDirty();
    return true;
  }
  const char* what = on ? "Groove Warps Automation" : "Groove Leaves Automation";
  return commit(withSplit([&](const doc::Project& p) {
                  return doc::ops::chainEdits(p, groups_[focus_].pieces.size(), [&](size_t i, const doc::Project& q) {
                    doc::GrooveSection x = r;
                    x.range = groups_[focus_].pieces[i].range;
                    return doc::ops::setGrooveSections(q, groups_[focus_].pieces[i].targets, std::nullopt, x, what);
                  });
                }),
                what);
}

bool GrooveStrip::setPeriod(Period p) {
  if (!region()) return false;
  const doc::GrooveLayer was = layer();
  setLayer(groove::layerOf(p));  // GL.1: the menu picks the layer
  const doc::GrooveSection* cur = region();  // (after: switching stores a running gesture)
  if (!cur) return false;
  if (p == Period::Beat) return layer() != was;  // (the beat layer's span is always a beat)
  const doc::Groove old = shown();
  const Ticks np = periodTicks(p, start_);
  const bool on = doc::grooveLayer(cur->groove, layer()).period >= 2;
  if (on && np == old.period) return layer() != was;  // (an off layer comes on: its span is picked)
  doc::Groove g = doc::grooveSetPeriod(old, np);  // the same controls over the new period (hand offsets scaled)
  if (g.divisions < 2) g = doc::grooveStart(np, 2);
  return commitLayer(g, "Groove Period", false);
}

bool GrooveStrip::setDivisions(int64_t n) {
  if (!region()) return false;
  n = std::clamp<int64_t>(n, 2, doc::kMaxGrooveDivisions);  // (one division would turn the layer off)
  return commitLayer(doc::grooveSetDivisions(shown(), n), "Groove Divisions", true);
}

bool GrooveStrip::removeGroove() {
  const doc::GrooveSection* r = region();
  if (!r) return false;
  if (gesture_) endGesture(false);
  const doc::ops::EditResult e = withSplit([&](const doc::Project& p) {
    return doc::ops::chainEdits(p, groups_[focus_].pieces.size(), [&](size_t i, const doc::Project& q) {
      return doc::ops::clearGrooveRange(q, groups_[focus_].pieces[i].targets, groups_[focus_].pieces[i].range);
    });
  });
  if (!e || e->empty()) {
    status("Groove: these tracks already play straight here");
    return false;
  }
  if (!groove::storeEdit(view_.context(), e, "Remove Groove")) return false;
  return edit(std::vector<doc::TrackId>(tracks_), TickRange(want_));  // straight again, ready for another
}

// --- the gesture -------------------------------------------------------------------------------------------------

const doc::Groove& GrooveStrip::gestureBase() const noexcept {
  static const doc::Groove none{};  // lint-static-ok: immutable (UI thread)
  return gesture_ ? gesture_->base : none;
}

void GrooveStrip::beginGesture(std::string label) {
  if (!region()) return;
  if (gesture_) endGesture(true);
  Gesture g;
  g.base = doc::normalizeGroove(shown());
  g.label = std::move(label);
  g.draft = draft_;
  gesture_ = std::move(g);
}

void GrooveStrip::preview(const doc::Groove& g) {
  if (!gesture_) return;
  const doc::Groove n = doc::normalizeGroove(g);
  if (gesture_->shown && *gesture_->shown == n) return;
  gesture_->shown = n;
  gesture_->pending = n;
  if (view_.lanes().tree()) requestFlush();
  else flush();
  if (window_) window_->refresh();
  if (mode()) view_.lanes().markDirty();  // the rows' overlays follow the proposal
}

void GrooveStrip::requestFlush() { view_.lanes().requestFrame(); }

void GrooveStrip::flush() {
  if (!gesture_ || !gesture_->pending) return;
  if (!region()) return;
  const doc::Groove pending = std::move(*gesture_->pending);
  gesture_->pending.reset();
  if (gesture_->all) {  // GU3
    (void)gesture_->dispatch(view_.context(), allSwingEdit(gesture_->by));
    if (window_) window_->refreshReach();
    return;
  }
  if (draft_ && !gesture_->open && pending == gesture_->base) return;  // GM.2: the draft, untouched: stays one
  // Every groove of the set in one step (GR.11).
  (void)gesture_->dispatch(view_.context(), layerEdit(pending, gesture_->label));
  if (window_) window_->refreshReach();
}

void GrooveStrip::endGesture(bool commitIt) {
  if (!gesture_) return;
  if (commitIt) flush();
  Gesture g = std::move(*gesture_);
  gesture_.reset();
  if (!commitIt) draft_ = std::move(g.draft);  // (a draft again: the cancel takes what the gesture stored back)
  if (g.open) {
    g.finish(view_.context(), commitIt);  // ONE undo step (or none)
    if (commitIt && !targets_.empty() && find(targets_.front(), start_)) {  // GR.14: the draft is stored
      draft_.reset();
      split_.commands.clear();
    }
  } else if (commitIt && g.all) {
    if (g.by != 0.0) (void)commit(allSwingEdit(g.by), g.label);  // (as below)
  } else if (commitIt && g.shown) {
    if (const doc::GrooveSection* cur = region())  // the store was busy during the gesture: one plain step now
      if (!(doc::ops::grooveSectionWithLayer(*cur, layer(), *g.shown).groove == cur->groove)) (void)commit(layerEdit(*g.shown, g.label), g.label);
  }
  if (g.open && commitIt && open()) rebuild();
  else refresh();
}

// --- sync --------------------------------------------------------------------------------------------------------

void GrooveStrip::syncEditor(float uiScale) {
  editor.setScale(uiScale);
  if (!editor.dragging()) editor.setGroove(shown());
  const double t0 = view_.originTick();
  editor.setAxis({static_cast<double>(view_.xOfTick(t0)), t0, view_.devicePxPerTick()});
  std::vector<groove::CycleRange> rs;
  if (region() != nullptr && focus_ < groups_.size())
    for (const GrooveGroup::Piece& q : groups_[focus_].pieces) rs.push_back({q.range.start, q.range.end, q.range.start});
  editor.setRanges(rs);
}

void GrooveStrip::refresh() {
  if (window_) window_->refresh();
}

void GrooveStrip::afterDocumentChange() {
  if (targets_.empty() || gesture_) return;
  // Undo, a deleted track, another editor: the same tracks and range are shown again whenever what is shown is gone or
  // the targets' grooves are no longer theirs.
  const doc::Snapshot& p = view_.context().doc();
  if (!p) return;
  if (!open()) {  // a set a row's node drag took: kept while its section is there (shown when the drag ends)
    if (region() == nullptr) close();
    return;
  }
  const bool gone = std::any_of(tracks_.begin(), tracks_.end(), [&](doc::TrackId t) { return doc::findTrackPtr(*p, t) == nullptr; });
  if (gone) {
    close();
    return;
  }
  if (draft_ && seen_ == p->grooves) {  // (a mixer move, a note edit: nothing here changed but, maybe, what there is to move)
    if (window_) window_->refreshReach();
    return;
  }
  const bool ours = split_.commands.empty() && std::all_of(tracks_.begin(), tracks_.end(), [&](doc::TrackId t) {
    const doc::GrooveSlot* g = doc::trackGroove(*p, t);
    return g != nullptr && g->enabled && isTargetGroove(g->id);
  });
  if (!ours || draft_ || seen_ != p->grooves || !find(targets_.front(), start_)) {
    (void)edit(std::vector<doc::TrackId>(tracks_), TickRange(want_));
    return;
  }
  refresh();
}

// --- marks -------------------------------------------------------------------------------------------------------

std::string grooveMarkLabel(const doc::GrooveLayers& l) {
  std::string out;
  for (const doc::Groove* g : {&l.bar, &l.beat}) {
    if (g->period < 2 || doc::grooveIsStraight(*g)) continue;
    std::string one;
    if (g->mos.on() && g->hardness != 0.0f) one = doc::grooveMosLabel(doc::grooveSoundingMos(*g));
    if (const long pct = std::lround(doc::grooveSwingPercent(static_cast<double>(g->swing))); pct != 0)
      one += (one.empty() ? "" : " ") + std::string("Swing ") + std::to_string(pct) + "%";
    if (one.empty()) one = "Custom";
    out += (out.empty() ? "" : " \xC2\xB7 ") + one;
  }
  return out.empty() ? doc::grooveMeterLabel(doc::grooveMeter(l)) : out;
}

void GrooveStrip::syncMarks() const {
  const doc::Snapshot& p = view_.context().doc();
  if (marks_.doc == p) return;
  marks_.doc = p;
  marks_.rows.clear();
  marks_.ruler.clear();
  marks_.shared.clear();
  marks_.full.clear();
  marks_.colours.clear();
  // OPT B6: no groove with a section: no marks (this is made again for every version of the song).
  if (!p || !p->grooves ||
      std::none_of(p->grooves->begin(), p->grooves->end(),
                   [](const doc::GrooveSlotPtr& g) { return g->enabled && !g->sections.empty(); }))
    return;
  struct Row {
    doc::TrackId track;
    const doc::GrooveSlot* groove;
    bool clips = false;
  };
  const UiTree* tr = view_.tree();
  const Rgba straightColour = tr != nullptr && tr->resources() != nullptr && tr->resources()->theme != nullptr ? tr->resources()->theme->text.secondary : hex(0x9AA5A8);
  std::vector<Row> play;  // the tracks that hold clips: what "every track" means
  std::vector<Row> all;
  // What doc::trackGroove says, going down the tree once (it looks for each track from the top): `in` holds the groups the
  // track is in and what each plays, null for a disabled groove, which plays nothing in the tracks inheriting it either.
  std::vector<std::pair<const doc::Track*, const doc::GrooveSlot*>> in;
  const auto playing = [](const doc::GrooveSlot* g) { return g != nullptr && g->enabled ? g : nullptr; };
  const doc::GrooveSlot* const master = playing(doc::masterGrooveOf(*p));
  doc::forEachTrack(*p, [&](const doc::Track& t, const doc::Track* parent) {
    while (!in.empty() && in.back().first != parent) in.pop_back();
    const doc::GrooveSlot* g = in.empty() ? master : in.back().second;
    if (t.groove.mode == doc::GrooveMode::Off) g = nullptr;
    else if (t.groove.mode == doc::GrooveMode::Main) g = playing(doc::findGroove(*p, t.groove.main));
    if (!t.children.empty()) in.emplace_back(&t, g);
    all.push_back({t.id, g, !t.clips.empty()});
    if (t.kind == doc::TrackKind::Midi || t.kind == doc::TrackKind::Audio) play.push_back({t.id, g});
  });
  // GU3: a colour per different groove: the one of the first track that plays it, unless another groove has it already.
  static constexpr uint32_t kPalette[] = {0x7BC67E, 0xC67BB8, 0x5EC4D6, 0xD6705E, 0x9F8BE0, 0xD6C45E,
                                          0xE38FB1, 0x5FB8A0, 0xC9A27A, 0x6F9BE8, 0xE0A04A, 0xA9C95A};  // lint-static-ok: constant table
  for (const Row& x : all) {
    if (x.groove == nullptr) continue;
    for (const doc::GrooveSection& r : x.groove->sections) {
      const uint64_t key = doc::grooveLayersHash(r.groove);
      auto taken = [&](Rgba c) { return std::any_of(marks_.colours.begin(), marks_.colours.end(), [&](const auto& k) { return k.second == c; }); };
      if (std::any_of(marks_.colours.begin(), marks_.colours.end(), [&](const auto& k) { return k.first == key; })) continue;
      Rgba c = hex(x.groove->colour.rgb);
      for (size_t i = 0; i < std::size(kPalette) && taken(c); ++i) c = hex(kPalette[i]);
      if (taken(c)) c = hex(kPalette[marks_.colours.size() % std::size(kPalette)]);
      marks_.colours.emplace_back(key, c);
    }
  }
  auto mark = [&](const doc::GrooveSlot& g, const doc::GrooveSection& r) {
    const uint64_t key = doc::grooveLayersHash(r.groove);
    Mark m{g.id, r.range, std::find_if(marks_.colours.begin(), marks_.colours.end(), [&](const auto& k) { return k.first == key; })->second,
           grooveMarkLabel(r.groove)};
    for (const doc::AutomationLane* l : doc::grooveLanes(*p, g.id))
      if (variesIn(*l, r.range)) {
        m.label += " \xC2\xB7 varies";
        break;
      }
    return m;
  };
  for (const Row& x : all) {
    if (x.groove == nullptr) continue;
    std::vector<Mark> out;
    for (const doc::GrooveSection& r : x.groove->sections) out.push_back(mark(*x.groove, r));
    if (!out.empty()) marks_.full.emplace_back(x.track, std::move(out));
  }
  // The ruler has what more than half of the tracks play alike; the rows then only show where one differs.
  for (const Row& x : play) {
    if (x.groove == nullptr) continue;
    for (const doc::GrooveSection& r : x.groove->sections) {
      if (std::any_of(marks_.ruler.begin(), marks_.ruler.end(), [&](const Mark& m) { return m.range == r.range; })) continue;
      const auto n = std::count_if(play.begin(), play.end(), [&](const Row& y) {
        return y.groove != nullptr && std::any_of(y.groove->sections.begin(), y.groove->sections.end(),
                                                  [&](const doc::GrooveSection& o) { return o.range == r.range && o.groove == r.groove; });
      });
      if (n > 1 && 2 * static_cast<size_t>(n) > play.size()) {
        marks_.ruler.push_back(mark(*x.groove, r));
        marks_.shared.push_back(r);
      }
    }
  }
  // A section (or a piece of one) that plays what the ruler says there.
  auto shared = [&](const doc::GrooveSection& r) {
    return std::any_of(marks_.shared.begin(), marks_.shared.end(), [&](const doc::GrooveSection& s) {
      return r.groove == s.groove && r.range.start >= s.range.start && r.range.end <= s.range.end &&
             (r.range.start - s.range.start) % std::max<Ticks>(1, doc::grooveLayersPeriod(s.groove)) == 0;
    });
  };
  for (const Row& x : all) {
    std::vector<Mark> out;
    if (x.groove != nullptr)
      for (const doc::GrooveSection& r : x.groove->sections)
        if (!shared(r)) out.push_back(mark(*x.groove, r));
    if (x.clips)  // straight where the ruler names a groove: said too
      for (const doc::GrooveSection& s : marks_.shared) {
        Ticks at = s.range.start;
        auto gap = [&](Ticks to) {
          if (to > at) out.push_back(Mark{{}, {at, to}, straightColour, "Straight", x.track});
        };
        if (x.groove != nullptr)
          for (const doc::GrooveSection& r : x.groove->sections) {
            if (r.range.end <= at || r.range.start >= s.range.end) continue;
            gap(r.range.start);
            at = std::max(at, r.range.end);
          }
        gap(s.range.end);
      }
    std::sort(out.begin(), out.end(), [](const Mark& a, const Mark& b) { return a.range.start < b.range.start; });
    if (!out.empty()) marks_.rows.emplace_back(x.track, std::move(out));
  }
}

std::span<const GrooveStrip::Mark> GrooveStrip::rowMarks(doc::TrackId t) const {
  syncMarks();
  for (const auto& [id, m] : marks_.rows)
    if (id == t) return m;
  return {};
}

std::span<const GrooveStrip::Mark> GrooveStrip::shownMarks(doc::TrackId t) const {
  if (!mode()) return rowMarks(t);
  syncMarks();
  for (const auto& [id, m] : marks_.full)
    if (id == t) return m;
  return {};
}

Rgba GrooveStrip::straightColour() const {
  const UiTree* t = view_.tree();
  return t != nullptr && t->resources() != nullptr && t->resources()->theme != nullptr ? t->resources()->theme->text.secondary : hex(0xA9B4B0);
}

Rgba GrooveStrip::colourOf(const doc::GrooveLayers& l) const {
  syncMarks();
  const uint64_t key = doc::grooveLayersHash(l);
  for (const auto& [k, c] : marks_.colours)
    if (k == key) return c;
  if (focus_ < groups_.size() && !groups_[focus_].straight) return groups_[focus_].colour;  // (a gesture's proposal)
  const UiTree* t = view_.tree();
  return t != nullptr && t->resources() != nullptr && t->resources()->theme != nullptr ? t->resources()->theme->accent.primary : hex(0xFFC858);
}

std::span<const GrooveStrip::Mark> GrooveStrip::rulerMarks() const {
  syncMarks();
  return marks_.ruler;
}

bool GrooveStrip::openMark(const Mark& m) {
  const doc::Snapshot& p = view_.context().doc();
  if (!m.groove.valid() && m.track.valid()) {  // a straight stretch
    const TickRange r = m.range;
    ArrangementView::Selection s;
    s.tracks = {m.track};
    s.time = r;
    s.range = true;
    std::vector<doc::TrackId> self = s.tracks;
    view_.setSelection(std::move(s), false);
    view_.context().startAtRange(r);
    return edit(std::move(self), r);
  }
  const doc::GrooveSlot* g = p ? doc::findGroove(*p, m.groove) : nullptr;
  if (g == nullptr) return false;
  const auto at = std::find_if(g->sections.begin(), g->sections.end(), [&](const doc::GrooveSection& r) { return r.range == m.range; });
  if (at == g->sections.end()) return false;
  const doc::GrooveSection sec = *at;
  const TickRange range = m.range;
  // Every track that plays this section (the ones grooved together), and only the ones with a row of their own.
  ArrangementView::Selection s;
  doc::forEachTrack(*p, [&](const doc::Track& t, const doc::Track*) {
    if (t.kind == doc::TrackKind::Master || t.kind == doc::TrackKind::Return) return;
    const doc::GrooveSlot* o = doc::trackGroove(*p, t.id);
    if (o == nullptr || !o->enabled) return;
    if (o->id == g->id || (std::any_of(marks_.ruler.begin(), marks_.ruler.end(), [&](const Mark& x) { return &x == &m || (x.groove == m.groove && x.range == range); }) &&
                           std::any_of(o->sections.begin(), o->sections.end(), [&](const doc::GrooveSection& r) { return r.range == range && r.groove == sec.groove; })))
      s.tracks.push_back(t.id);
  });
  s.time = range;
  s.range = true;
  std::vector<doc::TrackId> tracks = s.tracks;
  if (tracks.empty()) return false;
  view_.setSelection(std::move(s), false);
  view_.context().startAtRange(range);
  return edit(std::move(tracks), range);
}

namespace {
constexpr float kMarkLine = 4.0f, kMarkLabelH = 13.0f, kMarkPad = 5.0f;  // logical px
}

Rect GrooveStrip::markLabelRect(doc::TrackId t, const Mark& m) const {
  const EditSurface& surf = view_.surfaces().own();
  const int32_t row = surf.rowOf(t);
  const UiTree* tr = view_.tree();
  if (row < 0 || tr == nullptr || tr->resources() == nullptr) return {};
  const ui::PaintResources& res = *tr->resources();
  if (res.text == nullptr || res.uiFonts == nullptr) return {};
  const IRect r = surf.rowLaneRect(row);
  const float s = tr->scale();
  const float x0 = std::max(static_cast<float>(r.x), std::floor(view_.xOfTick(static_cast<double>(m.range.start))));
  const float x1 = std::min(static_cast<float>(r.right()), std::floor(view_.xOfTick(static_cast<double>(m.range.end))));
  const float w = static_cast<float>(res.text->measure(res.uiFonts->small, m.label)) + 2.0f * std::round(kMarkPad * s);
  if (x1 - x0 < w + std::round(6.0f * s) || static_cast<float>(r.h) < std::round(24.0f * s)) return {};
  // At the range's right end: the clips' names are at their left.
  return {std::round(x1 - w), static_cast<float>(r.y), std::round(x1), static_cast<float>(r.y) + std::round(kMarkLabelH * s)};
}

void GrooveStrip::paintMarks(PaintContext& ctx, const IRect& canvas) const {
  syncMarks();
  const auto& rows = mode() ? marks_.full : marks_.rows;
  if (rows.empty()) return;
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const EditSurface& surf = view_.surfaces().own();
  const IRect c = intersect(canvas, ctx.clip);
  const float line = static_cast<float>(std::max(2, ctx.scale.px(kMarkLine)));
  for (const auto& [track, marks] : rows) {
    const int32_t row = surf.rowOf(track);
    if (row < 0) continue;
    const IRect r = surf.rowLaneRect(row);
    if (r.bottom() <= c.y || r.y >= c.bottom()) continue;
    for (const Mark& m : marks) {
      const float x0 = std::max(static_cast<float>(c.x), std::floor(view_.xOfTick(static_cast<double>(m.range.start))));
      const float x1 = std::min(static_cast<float>(c.right()), std::floor(view_.xOfTick(static_cast<double>(m.range.end))));
      if (x1 <= x0) continue;
      const float y = static_cast<float>(r.y);
      ctx.dl.addRectFilled({x0, y, x1, y + line}, m.colour);
      ctx.dl.addRectFilled({x0, y + line, x1, y + line + 1.0f}, withAlpha(th->surface.background, 160));  // (reads on a clip of its colour)
      const Rect l = markLabelRect(track, m);
      if (!(l.width() > 0.0f)) continue;
      const bool hot = hoverMark_ && hoverMark_->first == m.groove && hoverMark_->second == m.range.start;
      ctx.dl.addRectFilled(l, hot ? th->text.primary : m.colour);
      const FontId font = ctx.res.uiFonts->small;
      const float cap = std::round(0.727f * static_cast<float>(ctx.res.text->metrics(font).pixelSize));
      ctx.res.text->draw(ctx.dl, font, {l.x0 + std::round(kMarkPad * ctx.scale.factor), std::round(l.y0 + 0.5f * (l.height() + cap))}, m.label,
                         th->surface.background);
    }
  }
}

const GrooveStrip::Mark* GrooveStrip::markAt(Vec2 p) const {
  const EditSurface& surf = view_.surfaces().own();
  const int32_t row = surf.rowAt(p.y);
  if (row < 0 || static_cast<size_t>(row) >= view_.rows().size()) return nullptr;
  const doc::TrackId t = view_.rows()[static_cast<size_t>(row)].id;
  for (const Mark& m : shownMarks(t)) {
    const Rect l = markLabelRect(t, m);
    if (l.width() > 0.0f && p.x >= l.x0 && p.x < l.x1 && p.y >= l.y0 && p.y < l.y1) return &m;
  }
  return nullptr;
}

void GrooveStrip::hoverMark(const Mark* m) {
  std::optional<std::pair<doc::GrooveId, Ticks>> h;
  if (m != nullptr) h = std::pair{m->groove, m->range.start};
  if (h == hoverMark_) return;
  hoverMark_ = h;
  view_.lanes().markDirty();
}

// --- copy and paste (GU3) -------------------------------------------------------------------------------------------

namespace {
std::string count(size_t n, const char* one) { return std::to_string(n) + " " + one + (n == 1 ? "" : "s"); }
}  // namespace

bool GrooveStrip::copy() {
  const doc::Snapshot& p = view_.context().doc();
  const auto& t = view_.selection().time;
  const TickRange r = open() ? span_ : t ? *t : TickRange{};
  if (!p || r.end <= r.start) return false;
  if (gesture_) endGesture(true);
  std::vector<doc::TrackId> want = open() ? tracks_ : selectionTargets();
  const Ticks beat = std::max<Ticks>(1, ticksPerBeat(p->timeline->sigMap.signatureAt(r.start)));
  Clipboard c;
  c.length = r.end - r.start;
  size_t n = 0;
  doc::forEachTrack(*p, [&](const doc::Track& x, const doc::Track*) {
    if (x.kind != doc::TrackKind::Midi && x.kind != doc::TrackKind::Audio) return;  // (a folder's groove is its tracks')
    if (std::find(want.begin(), want.end(), x.id) == want.end()) return;
    std::vector<Clipboard::Item>& row = c.rows.emplace_back();
    const doc::GrooveSlot* g = doc::trackGroove(*p, x.id);
    if (g == nullptr || !g->enabled) return;
    for (const Part& q : partsIn(*g, r.start, r.end, beat)) {
      if (q.section == nullptr) continue;
      Clipboard::Item it;
      it.section = *q.section;
      it.section.range = {q.range.start - r.start, q.range.end - r.start};
      for (const doc::ParamKind k : kCurveKinds)
        for (const doc::GrooveLayer l : kCurveLayers) {
          Clipboard::Curve cv{k, l, doc::ops::grooveCurve(*p, g->id, k, l, *q.section, q.range)};
          for (doc::Breakpoint& b : cv.points) b.tick -= q.range.start;
          if (!cv.points.empty()) it.curves.push_back(std::move(cv));
        }
      row.push_back(std::move(it));
      ++n;
    }
  });
  if (n == 0) {
    status("Copy Groove: these bars play straight");
    return false;
  }
  const size_t rows = c.rows.size();
  view_.context().clipboards().grooveRange = std::move(c);
  lastPaste_.reset();
  status("Copied " + count(n, "groove") + " from " + count(rows, "track") + ": select where and press Ctrl+V");
  return true;
}

bool GrooveStrip::clearSelected() {
  if (gesture_) endGesture(true);
  std::vector<doc::TrackId> tracks = open() ? tracks_ : selectionTargets();
  const auto& t = view_.selection().time;
  const TickRange r = open() ? span_ : t ? *t : TickRange{};
  const doc::Snapshot& p = view_.context().doc();
  if (!p || tracks.empty() || r.end <= r.start) return false;
  const Result<doc::ops::GrooveSplit> split = doc::ops::splitGrooves(*p, view_.context().store().ids(), tracks);
  if (!split) return false;
  const doc::ops::EditResult e = doc::ops::withGrooveSplit(p, *split, [&](const doc::Project& q) { return doc::ops::clearGrooveRange(q, split->grooves, r); });
  if (!e || e->empty()) {
    status("Groove: these tracks already play straight here");
    return false;
  }
  if (!groove::storeEdit(view_.context(), e, "Remove Groove")) return false;
  rebuild();
  return true;
}

bool GrooveStrip::hasClipboard() const noexcept { return !view_.context().clipboards().grooveRange.rows.empty(); }

bool GrooveStrip::cut() { return copy() && clearSelected(); }

bool GrooveStrip::paste() {
  const doc::Snapshot& p = view_.context().doc();
  const Clipboard& clip = view_.context().clipboards().grooveRange;
  if (!p || clip.rows.empty()) return false;
  const ArrangementView::Selection& sel = view_.selection();
  if (!sel.time || sel.tracks.empty()) {
    status("Paste Groove: click a track to choose where");
    return false;
  }
  if (gesture_) endGesture(true);
  // Onto: a single copied row fills every selected track; several go from the first selected track down.
  std::vector<doc::TrackId> all, onto;
  doc::forEachTrack(*p, [&](const doc::Track& x, const doc::Track*) {
    if (x.kind == doc::TrackKind::Midi || x.kind == doc::TrackKind::Audio) all.push_back(x.id);
  });
  const std::vector<doc::TrackId> want = selectionTargets();
  for (size_t i = 0; i < all.size(); ++i) {
    const bool in = std::find(want.begin(), want.end(), all[i]) != want.end();
    if (clip.rows.size() == 1 ? in : !onto.empty() ? onto.size() < clip.rows.size() : in) onto.push_back(all[i]);
  }
  if (onto.empty()) {
    status("Paste Groove: no track there");
    return false;
  }
  // Again right after a paste: after it.
  const Ticks at = std::max<Ticks>(0, lastPaste_ && sel.range && *sel.time == *lastPaste_ ? sel.time->end : sel.insert && !sel.range ? *sel.insert : sel.time->start);
  const TickRange range{at, at + clip.length};
  doc::IdSource& ids = view_.context().store().ids();
  constexpr size_t kCurves = std::size(kCurveKinds) * std::size(kCurveLayers);
  const doc::ops::EditResult e = doc::ops::chainEdits(*p, onto.size(), [&](size_t i, const doc::Project& q) -> doc::ops::EditResult {
    const doc::TrackId self[1] = {onto[i]};
    const Result<doc::ops::GrooveSplit> split = doc::ops::splitGrooves(q, ids, self);
    if (!split) return split.error();
    const std::vector<Clipboard::Item>& row = clip.rows[clip.rows.size() == 1 ? 0 : i];
    return doc::ops::withGrooveSplit(std::make_shared<const doc::Project>(q), *split, [&](const doc::Project& r) {
      const std::vector<doc::GrooveId>& g = split->grooves;
      return doc::ops::chainEdits(r, 2 + row.size(), [&](size_t k, const doc::Project& s) -> doc::ops::EditResult {
        if (k == 0) return doc::ops::clearGrooveRange(s, g, range, "Paste Groove");
        if (k == 1) return doc::ops::chainEdits(s, kCurves, [&](size_t c, const doc::Project& u) {  // the curves that were there
          return doc::ops::setGrooveAutomation(u, ids, g, kCurveKinds[c / 2], kCurveLayers[c % 2], range, {});
        });
        const Clipboard::Item& it = row[k - 2];
        doc::GrooveSection sec = it.section;
        sec.range = {sec.range.start + at, sec.range.end + at};
        return doc::ops::chainEdits(s, 1 + kCurves, [&](size_t c, const doc::Project& u) -> doc::ops::EditResult {
          if (c == 0) return doc::ops::setGrooveSections(u, g, std::nullopt, sec, "Paste Groove");
          const doc::ParamKind kind = kCurveKinds[(c - 1) / 2];
          const doc::GrooveLayer l = kCurveLayers[(c - 1) % 2];
          std::vector<doc::Breakpoint> pts;  // (none: the section's own value, also where a lane of this groove would say another)
          for (const Clipboard::Curve& cv : it.curves)
            if (cv.kind == kind && cv.layer == l) pts = cv.points;
          for (doc::Breakpoint& b : pts) b.tick += sec.range.start;
          return doc::ops::setGrooveAutomation(u, ids, g, kind, l, sec.range, pts);
        });
      });
    });
  });
  if (!e || e->empty()) {
    status(e ? "Paste Groove: that groove already plays here" : "Paste Groove: " + e.error().message);
    return false;
  }
  if (!groove::storeEdit(view_.context(), e, "Paste Groove")) return false;
  ArrangementView::Selection next;
  next.tracks = onto;
  next.time = range;
  next.range = true;
  view_.setSelection(std::move(next), false);  // (an open window follows)
  lastPaste_ = range;
  rebuild();
  status("Pasted onto " + count(onto.size(), "track"));
  return true;
}

}  // namespace pq::views::arrangement
