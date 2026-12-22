// GR.8 / GR.14 (docs/plans/GR.md "GR.8", "GR.14"): the arrangement's groove strip — see groove_strip.h. Cost: nothing
// while closed but one branch per ruler / lanes paint per region (a handful); a gesture dispatches at most once per
// frame (one SetGroove per groove replacing the gesture's previous step); painting the lane walks the visible whole cycles
// only. The rows' overlay (groove mode) is groove_overlay.cpp.

#include "groove_strip.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

#include "../common/groove_chip.h"
#include "../common/groove_controls.h"
#include "internal.h"
#include "pq/core/grid.h"
#include "pq/document/commands.h"
#include "pq/ui/theme.h"
#include "pq/document/edit_notes.h"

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

bool GrooveStrip::isTargetGroove(doc::GrooveId g) const noexcept { return std::find(targets_.begin(), targets_.end(), g) != targets_.end(); }

bool GrooveStrip::isTarget(doc::TrackId t) const noexcept {
  if (targets_.empty()) return false;
  const doc::Snapshot& p = view_.context().doc();
  const doc::GrooveSlot* g = p ? doc::trackGroove(*p, t) : nullptr;
  return g != nullptr && isTargetGroove(g->id);
}

bool GrooveStrip::isOpen(doc::GrooveId g, const doc::GrooveSection& r) const noexcept {
  return !draft_ && r.range.start == start_ && isTargetGroove(g);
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

bool GrooveStrip::openOn(doc::GrooveId target, Ticks start) { return openOnSet({target}, start); }

bool GrooveStrip::openOnSet(std::vector<doc::GrooveId> targets, Ticks start) {
  std::erase_if(targets, [&](doc::GrooveId g) { return !find(g, start); });
  if (targets.empty()) return false;
  if (open_ && !draft_ && targets == targets_ && start == start_) return true;
  close();
  targets_ = std::move(targets);
  start_ = start;
  adoptLayer();
  setOpen(true);
  refresh();
  view_.lanes().markDirty();
  return true;
}

bool GrooveStrip::adopt(std::vector<doc::GrooveId> targets, Ticks start) {
  if (open_) return openOnSet(std::move(targets), start);
  std::erase_if(targets, [&](doc::GrooveId g) { return !find(g, start); });
  if (targets.empty()) return false;
  close();
  targets_ = std::move(targets);
  start_ = start;
  adoptLayer();
  return true;
}

void GrooveStrip::show() {
  if (targets_.empty() || !region()) return;
  setOpen(true);
  refresh();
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

std::vector<doc::GrooveId> GrooveStrip::selectionGrooves() const {
  std::vector<doc::GrooveId> out;
  const doc::Snapshot& p = view_.context().doc();
  if (!p) return out;
  for (const doc::TrackId t : selectionTargets())
    if (const doc::GrooveSlot* g = doc::trackGroove(*p, t); g != nullptr && std::find(out.begin(), out.end(), g->id) == out.end())
      out.push_back(g->id);
  return out;
}

bool GrooveStrip::openFromSelection() {
  ViewContext& ctx = view_.context();
  const doc::Snapshot& p = ctx.doc();
  const auto& t = view_.selection().time;
  if (!p || !t || t->end <= t->start) return false;
  if (selectionTargets().empty()) {  // GR.12: a groove is a track's
    ctx.setStatus("Groove: select the tracks to groove (drag the range over their rows, or click their headers)");
    return false;
  }
  std::vector<doc::GrooveId> targets = selectionGrooves();
  if (targets.empty()) {  // GL.5: every selected track's groove is Off
    ctx.setStatus("Groove: the selected tracks' groove is Off (pick one with their groove chip)");
    return false;
  }
  const Ticks start = std::max<Ticks>(0, t->start);
  // The first existing section there (the earliest; ties: the first target's): its groove is the draft's.
  const doc::GrooveSection* first = nullptr;
  size_t firstAt = targets.size();
  for (size_t at = 0; at < targets.size(); ++at)
    for (const doc::GrooveSection& r : doc::findGroove(*p, targets[at])->sections) {
      if (r.range.end <= start || r.range.start >= t->end) continue;
      if (!first || r.range.start < first->range.start || (r.range.start == first->range.start && at < firstAt)) {
        first = &r;
        firstAt = at;
      }
    }
  doc::GrooveSection d;
  d.warpsAutomation = first ? first->warpsAutomation : true;
  if (first) {
    d.groove = first->groove;
  } else {  // GL.1: the layer edited comes on (straight, the grid's divisions); the other stays off until edited
    const doc::GrooveLayer l = ctx.grooveLayer(targets.front());
    doc::grooveLayer(d.groove, l) = layerDefault(l, start, &d.groove);
  }
  // Whole periods from the start (ops::addGrooveSection's snap: the end to the nearest, at least one).
  const Ticks per = std::max<Ticks>(1, doc::grooveLayersPeriod(d.groove));
  const Ticks cycles = std::max<Ticks>(1, static_cast<Ticks>(std::llround(static_cast<double>(t->end - start) / static_cast<double>(per))));
  d.range = {start, start + cycles * per};
  // Every target already has exactly this section: the strip on them (nothing to draft).
  const bool stored = first != nullptr && std::all_of(targets.begin(), targets.end(), [&](doc::GrooveId g) {
    const doc::GrooveSection* r = find(g, start);
    return r && r->range == d.range && r->groove == d.groove && r->warpsAutomation == d.warpsAutomation;
  });
  if (stored) return openOnSet(std::move(targets), start);
  close();
  targets_ = std::move(targets);
  start_ = start;
  draft_ = std::move(d);
  adoptLayer();
  setOpen(true);
  refresh();
  view_.lanes().markDirty();
  return true;
}

// --- what it shows -----------------------------------------------------------------------------------------------

std::string GrooveStrip::targetLabel() const {
  if (targets_.size() > 1) return std::to_string(targets_.size()) + " grooves";
  const doc::Snapshot& p = view_.context().doc();
  if (targets_.empty() || !p) return {};
  const doc::GrooveSlot* g = doc::findGroove(*p, targets_.front());
  if (g == nullptr) return {};
  const size_t n = doc::grooveUsers(*p, g->id).size();
  return g->name + (g->enabled ? "" : " (off)") + " \xC2\xB7 " + std::to_string(n) + (n == 1 ? " track" : " tracks");
}

doc::TrackId GrooveStrip::chipTrack() const {
  for (const doc::TrackId t : selectionTargets())
    if (isTarget(t)) return t;
  const doc::Snapshot& p = view_.context().doc();
  if (!targets_.empty() && p)
    if (const std::vector<doc::TrackId> u = doc::grooveUsers(*p, targets_.front()); !u.empty()) return u.front();
  return {};
}

ViewContext& GrooveStrip::viewContext() const noexcept { return view_.context(); }

bool GrooveStrip::showAutomation(doc::ParamKind k) {
  const doc::TrackId t = chipTrack();
  if (targets_.empty() || !t.valid()) return false;
  view_.context().showAutomation(t, doc::ParamRef::groove(k, targets_.front(), layer()));
  return true;
}

std::optional<doc::ParamRef> GrooveStrip::paramRef(doc::ParamKind k) const {  // MM.1
  if (targets_.empty()) return std::nullopt;
  return doc::ParamRef::groove(k, targets_.front(), layer());
}

bool GrooveStrip::dimming() const noexcept { return open_; }

bool GrooveStrip::dimsTrack(doc::TrackId id) const noexcept { return dimming() && !isTarget(id); }

bool GrooveStrip::dimsRow(std::span<const ArrangementRow> rows, size_t i) const noexcept {
  return dimming() && i < rows.size() && !isTarget(rows[i].id);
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
  return groove::layerDefault(l, sigs.signatureAt(at), groove::gridCell(Grid(view_.context().grid(), sigs, view_.pxPerTick()), at),
                              section);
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
  if (g.mos.on()) text += " \xC2\xB7 " + doc::grooveMosLabel(doc::grooveSoundingMos(g));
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

bool GrooveStrip::inRuler(doc::GrooveId g, const doc::GrooveSection& r) const {
  if (isOpen(g, r)) return true;
  const doc::Snapshot& p = view_.context().doc();
  if (!p) return false;
  for (const doc::TrackId t : view_.selection().tracks)  // a selected track's groove
    if (const doc::GrooveSlot* s = doc::trackGroove(*p, t); s != nullptr && s->id == g) return true;
  return false;
}

// --- edits -------------------------------------------------------------------------------------------------------

doc::ops::EditResult GrooveStrip::layerEdit(const doc::Groove& g, std::string label) const {
  return doc::ops::setGrooveLayer(*view_.context().doc(), targets_, *region(), layer(), g, std::move(label));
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
  refresh();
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
  return commit(doc::ops::setGrooveSections(*view_.context().doc(), targets_, start_, r, what), what);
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
  if (g.divisions < 2) g = doc::grooveDivide(np, 2);
  return commitLayer(g, "Groove Period", false);
}

bool GrooveStrip::setDivisions(int64_t n) {
  if (!region()) return false;
  n = std::clamp<int64_t>(n, 2, doc::kMaxGrooveDivisions);  // (one division would turn the layer off)
  return commitLayer(doc::grooveSetDivisions(shown(), n), "Groove Divisions", true);
}

bool GrooveStrip::deleteRegion() {
  ViewContext& ctx = view_.context();
  if (!region()) return false;
  if (gesture_) endGesture(false);
  if (draft_) {  // nothing stored: the draft just goes
    close();
    return true;
  }
  // The section in every groove of the set, one step.
  doc::Batch b{targets_.size() > 1 ? "Delete Groove Sections" : "Delete Groove Section", {}};
  for (const doc::GrooveId g : targets_) {
    const doc::ops::EditResult e = doc::ops::deleteGrooveSection(*ctx.doc(), g, start_);
    if (e) b.commands.insert(b.commands.end(), e->batch().commands.begin(), e->batch().commands.end());
  }
  if (b.commands.empty()) return false;
  if (Status s = ctx.store().dispatch(doc::Command{std::move(b)}); !s) {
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
  if (!region()) return;
  const doc::Groove pending = std::move(*gesture_->pending);
  gesture_->pending.reset();
  if (draft_ && !gesture_->open && pending == gesture_->base) return;  // GM.2: the draft, untouched: stays one
  // Every groove of the set in one step (GR.11).
  (void)gesture_->dispatch(view_.context(), layerEdit(pending, gesture_->label));
}

void GrooveStrip::endGesture(bool commitIt) {
  if (!gesture_) return;
  if (commitIt) flush();
  Gesture g = std::move(*gesture_);
  gesture_.reset();
  if (!commitIt) draft_ = std::move(g.draft);  // (a draft again: the cancel takes what the gesture stored back)
  if (g.open) {
    g.finish(view_.context(), commitIt);  // ONE undo step (or none)
    if (commitIt && !targets_.empty() && find(targets_.front(), start_)) draft_.reset();  // GR.14: the draft is stored
  } else if (commitIt && g.shown) {
    if (const doc::GrooveSection* cur = region())  // the store was busy during the gesture: one plain step now
      if (!(doc::ops::grooveSectionWithLayer(*cur, layer(), *g.shown).groove == cur->groove)) (void)commit(layerEdit(*g.shown, g.label), g.label);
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
  if (const doc::GrooveSection* reg = region()) {
    r = {reg->range.start, reg->range.end, reg->range.start};
    n = 1;
  }
  editor.setRanges(std::span<const groove::CycleRange>(&r, n));
  // GL.1: the composed warp (what plays) where the other layer warps too.
  if (n != 0 && otherLayerWarps(shownLayers(), layer())) {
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
    // A section of the set gone (undo, its groove deleted) leaves the set; the strip closes with the last one. A
    // draft's targets are grooves only.
    const doc::Snapshot& p = view_.context().doc();
    std::erase_if(targets_, [&](doc::GrooveId g) { return draft_ ? !(p && doc::findGroove(*p, g)) : !find(g, start_); });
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
  const doc::GrooveSection* reg = s_.region();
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
    if (s_.showsComposed())  // GL.1: what plays (both layers), fainter, under the edited layer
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
  if (e.type == PointerType::Down && e.button == PointerButton::Middle) return false;  // BR.AJ: the view's pan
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
  bool grooveCanAutomate() const override { return s.region() != nullptr; }
  void grooveShowAutomation(doc::ParamKind k) override { (void)s.showAutomation(k); }
  ViewContext* grooveContext() const override { return &s.viewContext(); }  // MM.1
  std::optional<doc::ParamRef> grooveParam(doc::ParamKind k) const override { return s.paramRef(k); }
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
  // GL.5: the groove chip (the selected tracks' groove: assign another to all of them, New, Duplicate, On / Off), then
  // what the strip edits (the groove and how many tracks play it).
  chip_ = &r0.add<groove::GrooveChip>("groove-chip", s_.viewContext());
  chip_->setWidth(Length::flex(1));
  chip_->selection = [this] { return s_.selectionTargets(); };
  target_ = &r0.add<Label>("target", "", FontRoleId::Small, TextTone::Primary);
  target_->setWidth(Length::flex(1));
  target_->setInfo("Groove Target", "The groove this edits and how many tracks play it (their rows are highlighted, the "
                                    "others dimmed). Grooves are shared: every track that inherits or picked it plays "
                                    "the edit. The chip beside it assigns the selected tracks another groove.");
  // GL.1: the layer edited, and its figure over its span.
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
  period_ = &r1.add<Dropdown>("period", std::vector<std::string>(std::begin(groove::kPeriodNames), std::end(groove::kPeriodNames)), 0);
  period_->setWidth(Length::flex(1));
  period_->setFocusable(false);
  period_->setInfo("Groove Period", "How long one cycle of the edited layer is: Beat edits the beat layer (a beat of "
                                    "the signature at the section's start); Bar, 2 Bars and 4 Bars edit the bar layer "
                                    "over that span. The pattern keeps its shape; the section keeps its start and "
                                    "length in whole periods.");
  period_->onChange = [this](int32_t i) {
    (void)s_.setPeriod(static_cast<GrooveStrip::Period>(std::clamp(i, 0, groove::kPeriodCount - 1)));
    refresh();
  };
  // GM.2: the shared controls (divisions, amount, MOS, hardness, rotation, Reset, swing).
  host_ = std::make_unique<StripGrooveHost>(s_);
  controls_ = &add<groove::Controls>(*host_, groove::Controls::Style::Wide);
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
  const doc::GrooveSection* r = s_.region();
  if (!r) {
    markDirty();
    return;
  }
  if (std::string t = s_.targetLabel(); t != target_->text()) target_->setText(std::move(t));
  chip_->setTrack(s_.chipTrack());  // GL.5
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
