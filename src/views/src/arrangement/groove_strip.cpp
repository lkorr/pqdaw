// GR.8 / GR.14 (docs/plans/GR.md "GR.8", "GR.14"): the arrangement's groove strip — see groove_strip.h. Cost: nothing
// while closed but one branch per ruler / lanes paint per region (a handful); a gesture dispatches at most once per
// frame (one SetGrooveRegions replacing the gesture's previous step); painting the lane walks the visible whole cycles
// only. The rows' overlay (groove mode) is groove_overlay.cpp.

#include "groove_strip.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

#include "../common/groove_controls.h"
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
bool straight(const doc::GrooveLayers& g) { return doc::grooveLayersIsStraight(g); }

// A span in bars / beats for the header ("1 bar", "2 bars", "1 beat", "3 beats"; else ticks).
std::string spanText(Ticks period, Ticks beat, Ticks bar) {
  auto plural = [](Ticks n, const char* one) { return std::to_string(n) + " " + one + (n == 1 ? "" : "s"); };
  if (bar > 0 && period % bar == 0) return plural(period / bar, "bar");
  if (beat > 0 && period % beat == 0) return plural(period / beat, "beat");
  return std::to_string(period) + " ticks";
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
  // GV.1: a section whose edited layer is off but whose other layer is on opens on the one it has (as the rows draw it).
  if (const doc::GrooveRegion* r = region()) layer_ = layerFor(r->groove);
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
  if (const doc::GrooveRegion* r = region()) layer_ = layerFor(r->groove);  // GV.1: the layer the row drew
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
  } else {  // GV.1: the layer edited comes on (straight, the grid's divisions); the other stays off until edited
    doc::grooveLayer(d.groove, layer_) = layerDefault(layer_, start);
  }
  // Whole periods from the start (ops::addGrooveRegion's snap: the end to the nearest, at least one).
  const Ticks per = std::max<Ticks>(1, doc::grooveLayersPeriod(d.groove));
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
    case Period::FourBars: return 4 * bar;
  }
  return beat;
}

std::optional<GrooveStrip::Period> GrooveStrip::periodChoice() const {
  if (layer_ == doc::GrooveLayer::Beat) return Period::Beat;
  const Ticks per = shown().period;
  for (const Period c : {Period::Bar, Period::TwoBars, Period::FourBars})
    if (periodTicks(c, start_) == per) return c;
  return std::nullopt;
}

void GrooveStrip::setLayer(doc::GrooveLayer l) {
  if (l == layer_) return;
  if (editor.dragging()) editor.cancelDrag();
  if (gesture_) endGesture(true);
  layer_ = l;
  refresh();
  view_.lanes().markDirty();  // the rows' nodes are the edited layer's
}

doc::Groove GrooveStrip::layerDefault(doc::GrooveLayer l, Ticks at) const {
  const Ticks period = periodTicks(l == doc::GrooveLayer::Bar ? Period::Bar : Period::Beat, at);
  return doc::grooveDivide(period, gridDivisions(period, at));
}

const doc::Groove& GrooveStrip::layerShown(const doc::GrooveLayers& l, Ticks at, doc::Groove& scratch, doc::GrooveLayer which) const {
  const doc::Groove& g = doc::grooveLayer(l, which);
  if (g.period >= 2) return g;
  scratch = layerDefault(which, at);
  return scratch;
}

doc::GrooveLayer GrooveStrip::layerFor(const doc::GrooveLayers& l) const noexcept {
  const doc::GrooveLayer other = layer_ == doc::GrooveLayer::Bar ? doc::GrooveLayer::Beat : doc::GrooveLayer::Bar;
  return doc::grooveLayer(l, layer_).period < 2 && doc::grooveLayer(l, other).period >= 2 ? other : layer_;
}

const doc::GrooveLayers& GrooveStrip::shownLayers() const {
  static const doc::GrooveLayers none{};  // lint-static-ok: immutable (UI thread)
  const doc::GrooveRegion* r = region();
  if (!r) return none;
  if (!(gesture_ && gesture_->shown)) return r->groove;
  layersScratch_ = r->groove;
  doc::grooveLayer(layersScratch_, layer_) = *gesture_->shown;
  return layersScratch_;
}

const doc::Groove& GrooveStrip::shown() const {
  static const doc::Groove none{};  // lint-static-ok: immutable (UI thread)
  if (gesture_ && gesture_->shown) return *gesture_->shown;
  if (const doc::GrooveRegion* r = region()) return layerShown(r->groove, start_, virtual_, layer_);
  return none;
}

std::string GrooveStrip::spanLabel() const {
  const doc::Groove& g = shown();
  if (g.period < 2) return {};
  const doc::Snapshot& s = view_.context().doc();
  const TimeSignature sig = s ? s->timeline->sigMap.signatureAt(start_) : TimeSignature{};
  const Ticks beat = ticksPerBeat(sig), bar = beat * std::max<int32_t>(1, sig.numerator);
  const std::string figure = g.mos.on() ? doc::grooveMosLabel(doc::grooveSoundingMos(g))
                                        : std::to_string(g.divisions) + (g.divisions == 1 ? " step" : " steps");
  return figure + " over " + spanText(g.period, beat, bar);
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

bool GrooveStrip::showsComposed() const { return region() != nullptr && otherLayerWarps(shownLayers(), layer_); }

int64_t GrooveStrip::divisions() const {
  const doc::Groove& g = shown();
  return g.period > 0 ? g.divisions : 0;
}

bool GrooveStrip::inRuler(const doc::GrooveRegion& r) const {
  return isOpen(r) || view_.editor().trackSelected(r.target);
}

// --- edits -------------------------------------------------------------------------------------------------------

doc::ops::EditResult GrooveStrip::replaceWith(const doc::GrooveRegion& tmpl, std::string label) const {
  return doc::ops::setGrooveSections(*view_.context().doc(), targets_, start_, tmpl, targets_, std::move(label));
}

void GrooveStrip::status(std::string text) { view_.context().setStatus(std::move(text)); }

doc::GrooveRegion GrooveStrip::withLayer(const doc::GrooveRegion& cur, const doc::Groove& g) const {
  doc::GrooveRegion r = cur;
  doc::grooveLayer(r.groove, layer_) = doc::normalizeGroove(g);
  r.groove = doc::normalizeGrooveLayers(std::move(r.groove));
  // The range: the same length in whole section periods (at least one), from the same start.
  if (const Ticks per = doc::grooveLayersPeriod(r.groove); per >= 2 && per != doc::grooveLayersPeriod(cur.groove)) {
    const Ticks len = cur.range.end - cur.range.start;
    const Ticks cycles = std::max<Ticks>(1, static_cast<Ticks>(std::llround(static_cast<double>(len) / static_cast<double>(per))));
    r.range.end = r.range.start + cycles * per;
  }
  return r;
}

bool GrooveStrip::setGroove(const doc::Groove& g, std::string_view what) {
  const doc::GrooveRegion* cur = region();
  if (!cur) return false;
  const doc::GrooveRegion r = withLayer(*cur, g);
  if (r.groove == cur->groove) return false;
  return commit(r, what, true);
}

bool GrooveStrip::commit(const doc::GrooveRegion& tmpl, std::string_view what, bool storeDraft) {
  ViewContext& ctx = view_.context();
  if (!region()) return false;
  if (gesture_) endGesture(true);
  // GR.14 / GM.2: Automation and the period on a straight draft change the draft only; a groove control stores it
  // (its divisions are the tracks' grid there).
  if (draft_ && !storeDraft && straight(tmpl.groove)) {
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
  if (!region()) return false;
  const doc::GrooveLayer was = layer_;
  setLayer(p == Period::Beat ? doc::GrooveLayer::Beat : doc::GrooveLayer::Bar);  // GV.1: the menu picks the layer
  const doc::GrooveRegion* cur = region();  // (after: switching stores a running gesture)
  if (!cur) return false;
  if (p == Period::Beat) return layer_ != was;  // (the beat layer's span is always a beat)
  const doc::Groove old = shown();
  const Ticks np = periodTicks(p, start_);
  const bool on = doc::grooveLayer(cur->groove, layer_).period >= 2;
  if (on && np == old.period) return layer_ != was;  // (an off layer comes on: its span is picked)
  doc::Groove g = doc::grooveSetPeriod(old, np);  // the same controls over the new period (hand offsets scaled)
  if (g.divisions < 2) g = doc::grooveDivide(np, 2);
  return commit(withLayer(*cur, g), "Groove Period");
}

bool GrooveStrip::setDivisions(int64_t n) {
  const doc::GrooveRegion* cur = region();
  if (!cur) return false;
  n = std::clamp<int64_t>(n, 2, kMaxGrooveDivisions);  // (one division has no node: a region needs one)
  return commit(withLayer(*cur, doc::grooveSetDivisions(shown(), n)), "Groove Divisions", true);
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
  const doc::Groove pending = std::move(*gesture_->pending);
  gesture_->pending.reset();
  if (draft_ && !gesture_->open && pending == gesture_->base) return;  // GM.2: the draft, untouched: stays one
  const doc::GrooveRegion r = withLayer(*cur, pending);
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
    if (const doc::GrooveRegion* cur = region()) {
      const doc::GrooveRegion r = withLayer(*cur, *g.shown);
      if (!(r.groove == cur->groove)) (void)commit(r, g.label, true);  // the store was busy during the gesture: one plain step now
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
  // GV.1: the composed warp (what plays) where the other layer warps too.
  if (n != 0 && otherLayerWarps(shownLayers(), layer_)) {
    const Composed& c = composed(shownLayers());
    composedEditor.setScale(uiScale);
    composedEditor.setComposed(c.period, c.nodes);
    composedEditor.setAxis(editor.axis());
    composedEditor.setRanges(std::span<const groove::CycleRange>(&r, n));
  }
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
    if (s_.showsComposed())  // GV.1: what plays (both layers), fainter, under the edited layer
      s_.composedEditor.paint(dl, *th, withAlpha(th->accent.primary, 110), r, vis, groove::GrooveEditor::Look::Overlay);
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

// The shared controls' host: the strip's gesture and its one-step edits (every section of the set).
struct StripGrooveHost final : groove::ControlsHost {
  explicit StripGrooveHost(GrooveStrip& strip) : s(strip) {}
  bool grooveEditable() const override { return s.region() != nullptr; }
  doc::Groove grooveShown() const override { return s.shown(); }
  void grooveBegin(std::string label) override { s.beginGesture(std::move(label)); }
  bool grooveGestureOpen() const override { return s.gestureOpen(); }
  doc::Groove grooveBase() const override { return s.gestureBase(); }
  void groovePreview(const doc::Groove& g) override { s.preview(g); }
  void grooveEnd(bool commit) override { s.endGesture(commit); }
  void grooveApply(const doc::Groove& g, std::string_view label) override { (void)s.setGroove(g, label); }
  void grooveStatus(std::string text) override { s.status(std::move(text)); }
  GrooveStrip& s;
};

GrooveHeader::~GrooveHeader() = default;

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
  // GV.1: the layer edited, and its figure over its span.
  Widget& rl = row();
  barLayer_ = &rl.add<Toggle>("layer-bar", "Bar", ToggleStyle::Accent, false);
  barLayer_->setWidth(Length::fixed(34));
  barLayer_->setFocusable(false);
  barLayer_->setInfo("Bar Layer", "Edit the groove's bar layer: one pattern over 1, 2 or 4 bars (the period menu), "
                                  "e.g. a 3L 5s timeline across the bar. It shapes the bar on top of the beat layer; "
                                  "drums can follow either layer or both.");
  barLayer_->onToggle = [this](bool) {
    s_.setLayer(doc::GrooveLayer::Bar);
    refresh();
  };
  beatLayer_ = &rl.add<Toggle>("layer-beat", "Beat", ToggleStyle::Accent, true);
  beatLayer_->setWidth(Length::fixed(34));
  beatLayer_->setFocusable(false);
  beatLayer_->setInfo("Beat Layer", "Edit the groove's beat layer: one pattern inside every beat (swing, microtiming). "
                                    "It acts first, on the written time; the bar layer shapes the bar on top.");
  beatLayer_->onToggle = [this](bool) {
    s_.setLayer(doc::GrooveLayer::Beat);
    refresh();
  };
  span_ = &rl.add<Label>("span", "", FontRoleId::Small, TextTone::Secondary);
  span_->setWidth(Length::flex(1));
  span_->setInfo("Groove Span", "The edited layer's figure (its MOS, or its number of steps) and how long one cycle of it is.");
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
  period_ = &r1.add<Dropdown>("period", std::vector<std::string>{"Beat", "Bar", "2 Bars", "4 Bars"}, 0);
  period_->setWidth(Length::flex(1));
  period_->setFocusable(false);
  period_->setInfo("Groove Period", "How long one cycle of the edited layer is: Beat edits the beat layer (a beat of "
                                    "the signature at the section's start); Bar, 2 Bars and 4 Bars edit the bar layer "
                                    "over that span. The pattern keeps its shape; the section keeps its start and "
                                    "length in whole periods.");
  period_->onChange = [this](int32_t i) {
    (void)s_.setPeriod(static_cast<GrooveStrip::Period>(std::clamp(i, 0, 3)));
    refresh();
  };
  // GM.2: the shared controls (divisions, amount, MOS, hardness, rotation, Reset, swing).
  host_ = std::make_unique<StripGrooveHost>(s_);
  controls_ = &add<groove::Controls>(*host_, true);
  controls_->setHeight(Length::fixed(5 * 16 + 4 * 2));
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
  barLayer_->setOn(s_.layer() == doc::GrooveLayer::Bar);
  beatLayer_->setOn(s_.layer() == doc::GrooveLayer::Beat);
  if (std::string t = s_.spanLabel(); t != span_->text()) span_->setText(std::move(t));
  if (const std::optional<GrooveStrip::Period> p = s_.periodChoice()) period_->setIndex(static_cast<int32_t>(*p));
  controls_->refresh();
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
