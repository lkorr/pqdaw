// GR.8 / GR.14 (docs/plans/GR.md "GR.8", "GR.14"): the arrangement's groove strip — see groove_strip.h. Cost: nothing
// while closed but one branch per ruler / lanes paint per region (a handful); a gesture dispatches at most once per
// frame (one SetGrooveRegions replacing the gesture's previous step); painting the lane walks the visible whole cycles
// only. The rows' overlay (groove mode) is groove_overlay.cpp.

#include "groove_strip.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

#include "internal.h"
#include "pq/core/grid.h"
#include "pq/document/commands.h"
#include "pq/ui/theme.h"

namespace pq::views::arrangement {

using namespace pq::ui;

// --- the region --------------------------------------------------------------------------------------------------

GrooveStrip::GrooveStrip(ArrangementView& view) : view_(view) {}

void GrooveStrip::attach(GrooveLane& lane, GrooveHeader& header) {
  lane_ = &lane;
  header_ = &header;
  lane_->setVisible(false);
  header_->setVisible(false);
}

const doc::GrooveRegion* GrooveStrip::find(doc::TrackId target, Ticks start) const noexcept {
  const doc::Snapshot& p = view_.context().doc();
  if (!p) return nullptr;
  for (const doc::GrooveRegion& r : p->timeline->grooveRegions)
    if (r.target == target && r.range.start == start) return &r;
  return nullptr;
}

namespace {

// Every node where it is written: the groove warps nothing (a draft stays a draft).
bool straight(const doc::Groove& g) noexcept {
  for (const doc::GrooveNode& n : g.nodes)
    if (n.dst != n.src) return false;
  return true;
}

}  // namespace

const doc::GrooveRegion* GrooveStrip::region() const noexcept {
  if (draft_) return &*draft_;
  return targets_.empty() ? nullptr : find(targets_.front(), start_);
}

bool GrooveStrip::isTarget(doc::TrackId t) const noexcept { return std::find(targets_.begin(), targets_.end(), t) != targets_.end(); }

bool GrooveStrip::isOpen(const doc::GrooveRegion& r) const noexcept { return !draft_ && r.range.start == start_ && isTarget(r.target); }

void GrooveStrip::setMode(bool on) {
  if (mode_ == on) return;
  mode_ = on;
  if (on) view_.automation().setMode(false);  // one overlay on the rows at a time
  else close();
  view_.context().setStatus(on ? "Groove Mode on: every row shows its track's groove. Drag a range over rows to edit their groove "
                                 "there, drag a node to warp, click a section to open it (G: off)"
                               : "Groove Mode off");
  view_.grooveOverlay().clearHover();
  view_.lanes().markDirty();
  view_.markAxisDirty();
}

void GrooveStrip::setOpen(bool on) {
  if (open_ == on) return;
  open_ = on;
  if (on) setMode(true);  // the strip is groove mode's editor
  if (lane_) lane_->setVisible(on);
  if (header_) header_->setVisible(on);
  view_.rowsChanged();  // the strip takes / frees its height under the ruler: the view is laid out and painted again
  view_.markAxisDirty();
}

bool GrooveStrip::openOn(doc::TrackId target, Ticks start) { return openOnSet({target}, start); }

bool GrooveStrip::openOnSet(std::vector<doc::TrackId> targets, Ticks start) {
  std::erase_if(targets, [&](doc::TrackId t) { return !find(t, start); });
  if (targets.empty()) return false;
  if (open_ && !draft_ && targets == targets_ && start == start_) return true;
  close();
  targets_ = std::move(targets);
  start_ = start;
  setOpen(true);
  refresh();
  view_.lanes().markDirty();
  return true;
}

bool GrooveStrip::adopt(std::vector<doc::TrackId> targets, Ticks start) {
  if (open_) return openOnSet(std::move(targets), start);
  std::erase_if(targets, [&](doc::TrackId t) { return !find(t, start); });
  if (targets.empty()) return false;
  close();
  targets_ = std::move(targets);
  start_ = start;
  return true;
}

void GrooveStrip::show() {
  if (targets_.empty() || !region()) return;
  setOpen(true);
  refresh();
}

std::vector<doc::TrackId> GrooveStrip::setFor(doc::TrackId track, Ticks start, std::span<const doc::TrackId> selected) const {
  std::vector<doc::TrackId> out{track};
  const doc::GrooveRegion* base = find(track, start);
  if (!base || std::find(selected.begin(), selected.end(), track) == selected.end()) return out;
  for (const doc::TrackId t : selected) {
    if (t == track) continue;
    if (const doc::GrooveRegion* r = find(t, start); r && r->range == base->range && r->groove == base->groove) out.push_back(t);
  }
  return out;
}

void GrooveStrip::close() {
  if (editor.dragging()) editor.cancelDrag();
  if (gesture_) endGesture(false);
  draft_.reset();
  targets_.clear();
  setOpen(false);
  view_.lanes().markDirty();
}

bool GrooveStrip::escape() {
  if (editor.dragging()) {
    editor.cancelDrag();
    endGesture(false);
    if (!open_) close();  // a row drag's set that was never shown
    if (lane_) lane_->markDirty();
    view_.lanes().markDirty();
    return true;
  }
  if (!open_) return false;
  close();
  return true;
}

int64_t GrooveStrip::gridDivisions(Ticks period, Ticks at) const noexcept {
  // As many cells of the arrangement's grid as the period holds (at least two: one node to drag).
  const doc::Snapshot& p = view_.context().doc();
  const Grid g(view_.context().grid(), p->timeline->sigMap, view_.pxPerTick());
  const Ticks cell = g.enabled() ? g.lineAfter(at) - g.lineAtOrBefore(at) : 0;
  if (cell <= 0) return 4;
  return std::clamp<int64_t>(static_cast<int64_t>(std::llround(static_cast<double>(period) / static_cast<double>(cell))), 2,
                             kMaxGrooveDivisions);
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
  const auto& t = view_.selection().time;
  if (!p || !t || t->end <= t->start) return false;
  std::vector<doc::TrackId> targets = selectionTargets();
  if (targets.empty()) {  // GR.12: a groove belongs to a track
    ctx.setStatus("Groove: select the tracks to groove (drag the range over their rows, or click their headers)");
    return false;
  }
  const Ticks start = std::max<Ticks>(0, t->start);
  // The first existing section there (the earliest; ties: the first target's): its groove is the draft's.
  const doc::GrooveRegion* first = nullptr;
  size_t firstAt = targets.size();
  for (const doc::GrooveRegion& r : p->timeline->grooveRegions) {
    if (r.range.end <= start || r.range.start >= t->end) continue;
    const size_t at = static_cast<size_t>(std::find(targets.begin(), targets.end(), r.target) - targets.begin());
    if (at == targets.size()) continue;
    if (!first || r.range.start < first->range.start || (r.range.start == first->range.start && at < firstAt)) {
      first = &r;
      firstAt = at;
    }
  }
  doc::GrooveRegion d;
  d.warpsAutomation = first ? first->warpsAutomation : true;
  if (first) {
    d.groove = first->groove;
  } else {
    const Ticks period = periodTicks(Period::Beat, start);
    d.groove = doc::grooveDivide(period, gridDivisions(period, start));
  }
  // Whole periods from the start (ops::addGrooveRegion's snap: the end to the nearest, at least one).
  const Ticks per = std::max<Ticks>(1, d.groove.period);
  const Ticks cycles = std::max<Ticks>(1, static_cast<Ticks>(std::llround(static_cast<double>(t->end - start) / static_cast<double>(per))));
  d.range = {start, start + cycles * per};
  // Every target already has exactly this section: the strip on them (nothing to draft).
  const bool stored = first != nullptr && std::all_of(targets.begin(), targets.end(), [&](doc::TrackId tr) {
    const doc::GrooveRegion* r = find(tr, start);
    return r && r->range == d.range && r->groove == d.groove && r->warpsAutomation == d.warpsAutomation;
  });
  if (stored) return openOnSet(std::move(targets), start);
  close();
  targets_ = std::move(targets);
  start_ = start;
  draft_ = std::move(d);
  setOpen(true);
  refresh();
  view_.lanes().markDirty();
  return true;
}

// --- what it shows -----------------------------------------------------------------------------------------------

std::string GrooveStrip::targetLabel() const {
  if (targets_.size() > 1) return std::to_string(targets_.size()) + " tracks";
  const doc::Snapshot& p = view_.context().doc();
  if (!targets_.empty() && p)
    if (const doc::Track* t = doc::findTrackPtr(*p, targets_.front())) return t->name;
  return {};
}

bool GrooveStrip::dimming() const noexcept { return open_; }

bool GrooveStrip::dimsTrack(doc::TrackId id) const noexcept {
  return dimming() && std::find(targets_.begin(), targets_.end(), id) == targets_.end();
}

bool GrooveStrip::dimsRow(std::span<const ArrangementRow> rows, size_t i) const noexcept {
  return dimming() && i < rows.size() && std::find(targets_.begin(), targets_.end(), rows[i].id) == targets_.end();
}

Ticks GrooveStrip::periodTicks(Period p, Ticks at) const noexcept {
  const doc::Snapshot& s = view_.context().doc();
  const TimeSignature sig = s ? s->timeline->sigMap.signatureAt(at) : TimeSignature{};
  const Ticks beat = ticksPerBeat(sig);
  const Ticks bar = beat * std::max<int32_t>(1, sig.numerator);
  switch (p) {
    case Period::Beat: return beat;
    case Period::Bar: return bar;
    case Period::TwoBars: return 2 * bar;
  }
  return beat;
}

std::optional<GrooveStrip::Period> GrooveStrip::periodChoice() const noexcept {
  const Ticks per = shown().period;
  for (const Period c : {Period::Beat, Period::Bar, Period::TwoBars})
    if (periodTicks(c, start_) == per) return c;
  return std::nullopt;
}

const doc::Groove& GrooveStrip::shown() const noexcept {
  static const doc::Groove none{};  // lint-static-ok: immutable (UI thread)
  if (gesture_ && gesture_->shown) return *gesture_->shown;
  if (const doc::GrooveRegion* r = region()) return r->groove;
  return none;
}

int64_t GrooveStrip::divisions() const noexcept {
  const doc::Groove& g = shown();
  return g.period > 0 ? static_cast<int64_t>(g.nodes.size()) + 1 : 0;
}

bool GrooveStrip::inRuler(const doc::GrooveRegion& r) const {
  return isOpen(r) || view_.editor().trackSelected(r.target);
}

// --- edits -------------------------------------------------------------------------------------------------------

doc::ops::EditResult GrooveStrip::replaceWith(const doc::GrooveRegion& tmpl, std::string label) const {
  return doc::ops::setGrooveSections(*view_.context().doc(), targets_, start_, tmpl, targets_, std::move(label));
}

bool GrooveStrip::commit(const doc::GrooveRegion& tmpl, std::string_view what) {
  ViewContext& ctx = view_.context();
  if (!region()) return false;
  if (gesture_) endGesture(true);
  if (draft_ && straight(tmpl.groove)) {  // GR.14: still straight: the draft changes, nothing is stored
    draft_ = tmpl;
    start_ = tmpl.range.start;
    refresh();
    view_.lanes().markDirty();
    return true;
  }
  const doc::ops::EditResult e = replaceWith(tmpl, std::string(what));
  if (!e) {
    ctx.setStatus(std::string(what) + ": " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  const Ticks oldS = start_;
  start_ = tmpl.range.start;  // (before the dispatch: its notification looks the regions up by the key)
  if (Status s = ctx.store().dispatch(e->command); !s) {
    start_ = oldS;
    ctx.setStatus(std::string(what) + ": " + s.error().message);
    return false;
  }
  draft_.reset();  // stored
  refresh();
  return true;
}

bool GrooveStrip::setAutomation(bool on) {
  const doc::GrooveRegion* cur = region();
  if (!cur || cur->warpsAutomation == on) return false;
  doc::GrooveRegion r = *cur;
  r.warpsAutomation = on;
  return commit(r, on ? "Groove Warps Automation" : "Groove Leaves Automation");
}

bool GrooveStrip::setPeriod(Period p) {
  const doc::GrooveRegion* cur = region();
  if (!cur) return false;
  const doc::Groove& old = cur->groove;
  const Ticks np = periodTicks(p, start_);
  if (np == old.period) return false;
  doc::GrooveRegion r = *cur;
  r.groove.period = np;
  r.groove.nodes.clear();
  const double k = static_cast<double>(np) / static_cast<double>(old.period);
  for (const doc::GrooveNode& n : old.nodes)
    r.groove.nodes.push_back(
        {static_cast<Ticks>(std::llround(static_cast<double>(n.src) * k)), static_cast<Ticks>(std::llround(static_cast<double>(n.dst) * k))});
  r.groove = doc::normalizeGroove(r.groove);
  if (r.groove.nodes.empty()) r.groove = doc::grooveDivide(np, 2);
  // The range: the same length in whole new periods (at least one), from the same start.
  const Ticks len = cur->range.end - cur->range.start;
  const Ticks cycles = std::max<Ticks>(1, static_cast<Ticks>(std::llround(static_cast<double>(len) / static_cast<double>(np))));
  r.range.end = r.range.start + cycles * np;
  return commit(r, "Groove Period");
}

bool GrooveStrip::setDivisions(int64_t n) {
  const doc::GrooveRegion* cur = region();
  if (!cur) return false;
  n = std::clamp<int64_t>(n, 2, kMaxGrooveDivisions);  // (one division has no node: a region needs one)
  doc::GrooveRegion r = *cur;
  r.groove = doc::grooveResample(cur->groove, n);
  return commit(r, "Groove Divisions");
}

bool GrooveStrip::deleteRegion() {
  ViewContext& ctx = view_.context();
  if (!region()) return false;
  if (gesture_) endGesture(false);
  if (draft_) {  // nothing stored: the draft just goes
    close();
    return true;
  }
  // Every region of the set, one SetGrooveRegions.
  std::vector<doc::GrooveRegion> out = ctx.doc()->timeline->grooveRegions;
  std::erase_if(out, [&](const doc::GrooveRegion& r) { return isOpen(r); });
  doc::ops::Edit e;
  e.command = doc::Batch{targets_.size() > 1 ? "Delete Groove Regions" : "Delete Groove Region", {doc::SetGrooveRegions{std::move(out)}}};
  if (Status s = ctx.store().dispatch(e.command); !s) {
    ctx.setStatus("Delete Groove: " + s.error().message);
    return false;
  }
  close();
  return true;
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
  if (lane_) lane_->markDirty();
  if (mode_) view_.lanes().markDirty();  // the rows' overlays follow the proposal
}

void GrooveStrip::requestFlush() { view_.lanes().requestFrame(); }

void GrooveStrip::flush() {
  if (!gesture_ || !gesture_->pending) return;
  const doc::GrooveRegion* cur = region();
  if (!cur) return;
  doc::GrooveRegion r = *cur;
  r.groove = std::move(*gesture_->pending);
  gesture_->pending.reset();
  if (draft_ && !gesture_->open && straight(r.groove)) {  // GR.14: no warp yet: the draft follows, nothing is stored
    draft_->groove = std::move(r.groove);
    return;
  }
  ViewContext& ctx = view_.context();
  // Every region of the set in one SetGrooveRegions (GR.11).
  const doc::ops::EditResult e = replaceWith(r, gesture_->label);
  if (!e) {
    ctx.setStatus("Groove: " + e.error().message);
    return;
  }
  if (e->empty()) return;
  doc::DocumentStore& st = ctx.store();
  if (!gesture_->open) {
    if (st.inGesture() || !st.beginGesture(gesture_->label)) return;  // another gesture holds the store: the end stores it
    gesture_->open = true;
  }
  if (Status s = st.dispatchReplacing(e->command); !s) ctx.setStatus("Groove: " + s.error().message);
}

void GrooveStrip::endGesture(bool commitIt) {
  if (!gesture_) return;
  if (commitIt) flush();
  Gesture g = std::move(*gesture_);
  gesture_.reset();
  doc::DocumentStore& st = view_.context().store();
  if (!commitIt) draft_ = std::move(g.draft);  // (a draft again: the cancel takes what the gesture stored back)
  if (g.open) {
    if (st.inGesture()) (void)(commitIt ? st.commitGesture() : st.cancelGesture());  // ONE undo step (or none)
    if (commitIt && !targets_.empty() && find(targets_.front(), start_)) draft_.reset();  // GR.14: the draft is stored
  } else if (commitIt && g.shown) {
    if (const doc::GrooveRegion* cur = region(); cur && !(cur->groove == *g.shown)) {
      doc::GrooveRegion r = *cur;
      r.groove = *g.shown;
      (void)commit(r, g.label);  // the store was busy during the gesture: one plain step now
    }
  }
  refresh();
}

// --- sync --------------------------------------------------------------------------------------------------------

void GrooveStrip::syncEditor(float uiScale) {
  editor.setScale(uiScale);
  if (!editor.dragging()) editor.setGroove(shown());
  const double t0 = view_.originTick();
  editor.setAxis({static_cast<double>(view_.xOfTick(t0)), t0, view_.devicePxPerTick()});
  groove::CycleRange r{};
  size_t n = 0;
  if (const doc::GrooveRegion* reg = region()) {
    r = {reg->range.start, reg->range.end, reg->range.start};
    n = 1;
  }
  editor.setRanges(std::span<const groove::CycleRange>(&r, n));
}

void GrooveStrip::refresh() {
  if (header_) header_->refresh();
  if (lane_) lane_->markDirty();
}

void GrooveStrip::afterDocumentChange() {
  if (targets_.empty()) return;
  if (!gesture_) {
    // A region of the set gone (undo, its track deleted) leaves the set; the strip closes with the last one. A
    // draft's targets are tracks only.
    const doc::Snapshot& p = view_.context().doc();
    std::erase_if(targets_, [&](doc::TrackId t) { return draft_ ? !(p && doc::findTrackPtr(*p, t)) : !find(t, start_); });
    if (targets_.empty()) {
      close();
      return;
    }
  }
  refresh();
}

// --- the lane ----------------------------------------------------------------------------------------------------

GrooveLane::GrooveLane(ArrangementView& view, GrooveStrip& strip) : Control("groove-strip"), view_(view), s_(strip) {
  setInfo("Groove Section", "The track groove's pattern here, one cycle per period over the section's range: x is when it plays, y how "
                           "far through the cycle it is written; the faint diagonal is straight time. Drag a node "
                           "sideways to move where that written position plays (snaps to simple fractions of the "
                           "period, Shift: free). Any cycle edits the pattern. One undo step per drag; Esc closes.");
}

void GrooveLane::sync() const { s_.syncEditor(tree() ? tree()->scale() : 1.0f); }

void GrooveLane::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const IRect r = rect();
  const IRect vis = intersect(r, ctx.clip);
  if (vis.empty()) return;
  DrawList& dl = ctx.dl;
  dl.pushClip(r.toRect());
  dl.addRectFilled(vis.toRect(), th->arrangement.lane);
  const doc::GrooveRegion* reg = s_.region();
  const doc::Snapshot& p = view_.shown();
  if (reg && p && view_.devicePxPerTick() > 0.0) {
    // The arrangement grid's bars and beats.
    const double a = view_.tickAtX(static_cast<float>(vis.x - 1)), b = view_.tickAtX(static_cast<float>(vis.right() + 1));
    const Ticks from = std::max<Ticks>(0, static_cast<Ticks>(std::floor(a))), to = static_cast<Ticks>(std::ceil(b)) + 1;
    const Grid g(view_.context().grid(), p->timeline->sigMap, view_.pxPerTick());
    if (g.enabled())
      for (const GridLine& line : g.lines(from, to)) {
        if (line.strength != GridStrength::Bar && line.strength != GridStrength::Beat) continue;
        const float x = std::floor(view_.xOfTick(static_cast<double>(line.tick)));
        dl.addRectFilled(Rect{x, static_cast<float>(vis.y), x + 1.0f, static_cast<float>(vis.bottom())},
                         line.strength == GridStrength::Bar ? th->grid.bar : th->grid.sub);
      }
    sync();
    s_.editor.paint(dl, *th, th->accent.primary, r, vis);
    // Outside the region: dimmed (the pattern lives in its range only).
    const float x0 = std::floor(view_.xOfTick(static_cast<double>(reg->range.start)));
    const float x1 = std::floor(view_.xOfTick(static_cast<double>(reg->range.end)));
    const Rgba dim = withAlpha(th->surface.background, 120);
    const float vy0 = static_cast<float>(vis.y), vy1 = static_cast<float>(vis.bottom());
    if (x0 > static_cast<float>(vis.x)) dl.addRectFilled({static_cast<float>(vis.x), vy0, std::min(x0, static_cast<float>(vis.right())), vy1}, dim);
    if (x1 < static_cast<float>(vis.right())) dl.addRectFilled({std::max(x1, static_cast<float>(vis.x)), vy0, static_cast<float>(vis.right()), vy1}, dim);
  }
  dl.addRectFilled(Rect{static_cast<float>(vis.x), static_cast<float>(r.bottom() - 1), static_cast<float>(vis.right()), static_cast<float>(r.bottom())},
                   th->arrangement.separator);
  dl.popClip();
}

bool GrooveLane::onPointer(const PointerEvent& e) {
  if (view_.panPointer(e)) return true;  // CB.2: the middle button pans here too
  if (!s_.region()) return false;
  groove::GrooveEditor& ed = s_.editor;
  switch (e.type) {
    case PointerType::Down: {
      if (e.button != PointerButton::Left) return false;
      if (UiTree* t = tree()) t->setFocus(&view_);  // the arrangement's keys (Esc)
      sync();
      if (ed.beginDrag(e, rect())) {
        s_.beginGesture("Groove");
        markDirty();
      }
      return true;
    }
    case PointerType::Move: {
      if (!captured() || !ed.dragging()) {
        sync();
        if (ed.setHover(ed.hitTest(e.pos, rect()))) markDirty();
        return false;
      }
      if (const std::optional<doc::Groove> g = ed.updateDrag(e.pos, e.mods)) {
        s_.preview(*g);
        char buf[96];
        std::snprintf(buf, sizeof buf, "Groove node at %.3f of the period%s", ed.draggedFraction(),
                      ed.draggedSnapped() ? " (snapped; Shift: free)" : "");
        view_.context().setStatus(buf);
        markDirty();
      }
      return true;
    }
    case PointerType::Up:
      if (e.button != PointerButton::Left) return false;
      if (ed.dragging()) {
        (void)ed.endDrag();
        s_.endGesture(true);
        markDirty();
      }
      return true;
    case PointerType::Wheel: {
      // The ruler's rule: the wheel zooms about the pointer, Shift or a sideways wheel scrolls.
      const float scale = tree() ? tree()->scale() : 1.0f;
      if ((e.mods & mod::kShift) || e.wheel.x != 0.0f) {
        const float notches = e.wheel.x != 0.0f ? e.wheel.x : -e.wheel.y;
        view_.scrollByPx(static_cast<double>(notches * 48.0f * scale));
      } else {
        view_.zoomAt(e.pos.x, std::pow(1.25, static_cast<double>(e.wheel.y)));
      }
      return true;
    }
    default: return false;
  }
}

void GrooveLane::onCaptureLost() {
  view_.endPan();
  if (!s_.editor.dragging()) return;
  s_.editor.cancelDrag();
  s_.endGesture(false);
  markDirty();
}

void GrooveLane::onHoverChanged(bool hovered) {
  if (!hovered && s_.editor.setHover({})) markDirty();
  Control::onHoverChanged(hovered);
}

void GrooveLane::onFrame(double) { s_.flush(); }

Cursor GrooveLane::cursorAt(Vec2 p) const {
  if (view_.panning()) return Cursor::Move;
  if (!s_.region()) return Cursor::Inherit;
  if (s_.editor.dragging()) return Cursor::ResizeEW;
  sync();
  return s_.editor.hitTest(p, rect()).valid() ? Cursor::ResizeEW : Cursor::Arrow;
}

// --- the header --------------------------------------------------------------------------------------------------

GrooveHeader::GrooveHeader(GrooveStrip& strip) : Widget("groove-header"), s_(strip) {
  setLayout(LayoutKind::Column);
  setPadding({4, 4, 4, 4});
  setGap(2);
  auto row = [this]() -> Widget& {
    Widget& w = add<Widget>();
    w.setLayout(LayoutKind::Row);
    w.setHeight(Length::fixed(16));
    w.setGap(2);
    return w;
  };
  Widget& r0 = row();
  r0.add<Label>("title", "Groove", FontRoleId::Small, TextTone::Secondary).setWidth(Length::fixed(40));
  // GR.11: what the strip edits (the selection decided it when the regions were made).
  target_ = &r0.add<Label>("target", "", FontRoleId::Small, TextTone::Primary);
  target_->setWidth(Length::flex(1));
  target_->setInfo("Groove Target", "The tracks whose groove this edits (their rows are highlighted, the others "
                                    "dimmed), chosen by the track selection: one track or several, edited together "
                                    "while open (a selected group = every track inside it). Every track has one "
                                    "groove of its own, straight where it has no section.");
  Widget& r1 = row();
  automation_ = &r1.add<Toggle>("automation", "Automation", ToggleStyle::Accent, true);
  automation_->setWidth(Length::fixed(68));
  automation_->setFocusable(false);
  automation_->setTooltip("Warp automation");
  automation_->setInfo("Groove Warps Automation", "On: the track's automation plays warped like its notes. Off: only "
                                                  "the notes move. One undo step.");
  automation_->onToggle = [this](bool on) {
    (void)s_.setAutomation(on);
    refresh();
  };
  period_ = &r1.add<Dropdown>("period", std::vector<std::string>{"Beat", "Bar", "2 Bars"}, 0);
  period_->setWidth(Length::flex(1));
  period_->setFocusable(false);
  period_->setInfo("Groove Period", "How long one cycle of the groove is: a beat or a bar of the signature at the "
                                    "region's start, or two bars. The pattern keeps its shape; the region keeps its "
                                    "start and length in whole periods.");
  period_->onChange = [this](int32_t i) {
    (void)s_.setPeriod(static_cast<GrooveStrip::Period>(std::clamp(i, 0, 2)));
    refresh();
  };
  Widget& r2 = row();
  ValueSpec ds;
  ds.min = 2.0;
  ds.max = static_cast<double>(kMaxGrooveDivisions);
  ds.def = 4.0;
  ds.step = 1.0;
  ds.keyStep = 1.0;
  ds.dragPixels = 400.0;
  ds.decimals = 0;
  divisions_ = &r2.add<DragBox>("divisions", ds);
  divisions_->setWidth(Length::flex(1));
  divisions_->formatter = [](double v) { return "\xC3\xB7" + std::to_string(std::lround(v)); };
  divisions_->setSpec(ds);
  divisions_->setInfo("Groove Divisions", "How many equal steps the period has: one node between each two. Changing it "
                                          "keeps the shape.");
  divisions_->onGestureBegin = [this] { s_.beginGesture("Groove Divisions"); };
  divisions_->onChange = [this](double v) {
    const int64_t n = std::clamp<int64_t>(std::lround(v), 2, kMaxGrooveDivisions);
    if (s_.gestureOpen()) s_.preview(doc::grooveResample(s_.gestureBase(), n));
    else (void)s_.setDivisions(n);
  };
  divisions_->onGestureEnd = [this] { s_.endGesture(true); };
  divisions_->onGestureCancel = [this] { s_.endGesture(false); };
  ValueSpec as;
  as.min = 0.0;
  as.max = 100.0;
  as.def = 100.0;
  as.step = 1.0;
  as.keyStep = 1.0;
  as.dragPixels = 200.0;
  as.decimals = 0;
  as.unit = "%";
  amount_ = &r2.add<DragBox>("amount", as);
  amount_->formatter = [](double v) { return std::to_string(std::lround(v)) + "%"; };
  amount_->setSpec(as);
  amount_->setWidth(Length::flex(1));
  amount_->setInfo("Groove Amount", "How much of the groove plays: 100 % as drawn, 0 % straight (the nodes blended "
                                    "toward straight time).");
  amount_->onGestureBegin = [this] { s_.beginGesture("Groove Amount"); };
  amount_->onChange = [this](double v) {
    if (!s_.gestureOpen()) s_.beginGesture("Groove Amount");
    doc::Groove g = s_.gestureBase();
    g.amount = static_cast<float>(std::clamp(v, 0.0, 100.0) / 100.0);
    s_.preview(g);
  };
  amount_->onGestureEnd = [this] { s_.endGesture(true); };
  amount_->onGestureCancel = [this] { s_.endGesture(false); };
  Widget& r3 = row();
  r3.add<Label>("swing-label", "Swing", FontRoleId::Small, TextTone::Secondary).setWidth(Length::fixed(35));
  ValueSpec ss;
  ss.min = -100.0;
  ss.max = 100.0;
  ss.def = 0.0;
  ss.step = 1.0;
  ss.keyStep = 1.0;
  ss.dragPixels = 200.0;
  ss.decimals = 0;
  ss.unit = "%";
  swing_ = &r3.add<Fader>("swing", ss, Fader::Orientation::Horizontal);
  swing_->setWidth(Length::flex(1));
  swing_->setInfo("Swing", "Moves every off-beat node toward the next step (left: toward the previous one), from "
                           "straight. 33 % on eighths is a triplet feel. It replaces the nodes' positions.");
  swingValue_ = &r3.add<Label>("swing-value", "0%", FontRoleId::Small, TextTone::Primary);  // GR.14
  swingValue_->setWidth(Length::fixed(34));
  swing_->onGestureBegin = [this] { s_.beginGesture("Swing"); };
  swing_->onChange = [this](double v) {
    if (!s_.gestureOpen()) s_.beginGesture("Swing");
    s_.preview(doc::grooveSwing(doc::grooveReset(s_.gestureBase()), std::clamp(v, -100.0, 100.0) / 100.0));
    if (std::string t = std::to_string(std::lround(v)) + "%"; t != swingValue_->text()) swingValue_->setText(std::move(t));
  };
  swing_->onGestureEnd = [this] { s_.endGesture(true); };
  swing_->onGestureCancel = [this] { s_.endGesture(false); };
  Widget& r4 = row();
  delete_ = &r4.add<Button>("delete", "Delete");
  delete_->setWidth(Length::flex(1));
  delete_->setFocusable(false);
  delete_->setInfo("Delete Groove Section", "Removes the section from every highlighted track: the range plays "
                                            "straight again. One undo step.");
  delete_->onClick = [this] { (void)s_.deleteRegion(); };
  close_ = &r4.add<Button>("close", "Close");
  close_->setWidth(Length::flex(1));
  close_->setFocusable(false);
  close_->setInfo("Close", "Closes the groove strip (Esc); the sections stay, and Groove Mode stays on. A click on a "
                           "section on a row opens it again.");
  close_->onClick = [this] { s_.close(); };
}

void GrooveHeader::refresh() {
  const doc::GrooveRegion* r = s_.region();
  if (!r) {
    markDirty();
    return;
  }
  if (std::string t = s_.targetLabel(); t != target_->text()) target_->setText(std::move(t));
  automation_->setOn(r->warpsAutomation);
  if (const std::optional<GrooveStrip::Period> p = s_.periodChoice()) period_->setIndex(static_cast<int32_t>(*p));
  if (!divisions_->inGesture()) divisions_->setValue(static_cast<double>(s_.divisions()));
  const doc::Groove& g = s_.shown();
  if (!amount_->inGesture()) amount_->setValue(static_cast<double>(g.amount) * 100.0);
  if (!swing_->inGesture()) swing_->setValue(std::round(groove::swingOf(g) * 100.0));
  if (std::string t = std::to_string(std::lround(swing_->value())) + "%"; t != swingValue_->text()) swingValue_->setText(std::move(t));
  markDirty();
}

void GrooveHeader::paint(PaintContext& ctx) {
  if (const Theme* th = ctx.res.theme) {
    const IRect r = rect();
    ctx.dl.addRectFilled(r.toRect(), th->surface.panel);
    ctx.dl.addRectFilled(Rect{static_cast<float>(r.x), static_cast<float>(r.bottom() - 1), static_cast<float>(r.right()), static_cast<float>(r.bottom())},
                         th->arrangement.separator);
  }
}

}  // namespace pq::views::arrangement
