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

bool GrooveStrip::isTargetGroove(doc::GrooveId g) const noexcept { return std::find(targets_.begin(), targets_.end(), g) != targets_.end(); }

bool GrooveStrip::isTarget(doc::TrackId t) const noexcept {
  if (!tracks_.empty()) return std::find(tracks_.begin(), tracks_.end(), t) != tracks_.end();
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
  view_.context().setStatus(on ? "Groove curves on tracks: drag a node to warp, click a section to open it (View menu: off)"
                               : "Groove curves hidden");
  view_.grooveOverlay().clearHover();
  view_.lanes().markDirty();
  view_.markAxisDirty();
}

void GrooveStrip::openWindow() {
  if (window_ == nullptr) window_ = openGrooveWindow(view_, *this, self_);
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
  tracks_.clear();  // every track that plays them
  for (const doc::GrooveId g : targets_)
    for (const doc::TrackId t : doc::grooveUsers(*view_.context().doc(), g)) tracks_.push_back(t);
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
  if (GrooveWindow* w = std::exchange(window_, nullptr)) closeGrooveWindow(*w);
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
  if (tracks.empty()) {
    ctx.setStatus("Groove: select what to groove first (a clip, a time range over tracks, or a track)");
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
  // The first section in the range (the earliest; ties: the first target's): its groove is what is shown.
  const doc::GrooveSection* first = nullptr;
  for (const doc::GrooveId g : targets)
    for (const doc::GrooveSection& r : doc::findGroove(*p, g)->sections) {
      if (r.range.end <= start || r.range.start >= range.end) continue;
      if (!first || r.range.start < first->range.start) first = &r;
    }
  doc::GrooveSection d;
  d.warpsAutomation = first ? first->warpsAutomation : true;
  if (first) {
    d.groove = first->groove;
  } else {  // the beat layer comes on (straight, the grid's divisions); the bar layer stays off until edited
    d.groove.beat = layerDefault(doc::GrooveLayer::Beat, start, &d.groove);
  }
  // Whole periods from the start (ops::addGrooveSection's snap: the end to the nearest, at least one).
  const Ticks per = std::max<Ticks>(1, doc::grooveLayersPeriod(d.groove));
  const Ticks cycles = std::max<Ticks>(1, static_cast<Ticks>(std::llround(static_cast<double>(range.end - start) / static_cast<double>(per))));
  d.range = {start, start + cycles * per};
  const bool stored = first != nullptr && split->commands.empty() && std::all_of(targets.begin(), targets.end(), [&](doc::GrooveId g) {
    const doc::GrooveSection* r = find(g, start);
    return r && r->range == d.range && r->groove == d.groove && r->warpsAutomation == d.warpsAutomation;
  });
  if (editor.dragging()) editor.cancelDrag();
  targets_ = std::move(targets);
  tracks_ = std::move(tracks);
  want_ = {from, range.end};
  split_ = std::move(*split);
  seen_ = cur->grooves;
  start_ = start;
  draft_.reset();
  if (!stored) draft_ = std::move(d);
  adoptLayer();
  openWindow();
  return true;
}

// --- what it shows -----------------------------------------------------------------------------------------------

std::string GrooveStrip::trackLabel() const {
  const doc::Snapshot& p = view_.context().doc();
  if (!p) return {};
  std::string names;
  size_t n = 0;
  for (const doc::TrackId t : tracks_)
    if (const doc::Track* x = doc::findTrackPtr(*p, t)) {
      if (++n <= 3) names += (names.empty() ? "" : ", ") + x->name;
    }
  return n <= 3 ? names : std::to_string(n) + " tracks";
}

std::string GrooveStrip::rangeLabel() const {
  const doc::Snapshot& p = view_.context().doc();
  const doc::GrooveSection* r = region();
  if (!p || !r) return {};
  const TimeSigMap& sigs = p->timeline->sigMap;
  const auto a = sigs.ticksToBarBeat(r->range.start), b = sigs.ticksToBarBeat(std::max(r->range.start, r->range.end - 1));
  if (a.bar == b.bar) return "bar " + std::to_string(a.bar + 1);
  return "bars " + std::to_string(a.bar + 1) + " \xE2\x80\x93 " + std::to_string(b.bar + 1);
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

bool GrooveStrip::dimming() const noexcept { return open(); }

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

// --- edits -------------------------------------------------------------------------------------------------------

doc::ops::EditResult GrooveStrip::withSplit(const std::function<doc::ops::EditResult(const doc::Project&)>& edit) const {
  // In a gesture each step replaces the one before it, so it is made from the document the gesture began on.
  const doc::Snapshot& base = gesture_ && gesture_->base_doc ? gesture_->base_doc : view_.context().doc();
  return doc::ops::withGrooveSplit(base, split_, edit);
}

doc::ops::EditResult GrooveStrip::layerEdit(const doc::Groove& g, std::string label) const {
  return withSplit([&](const doc::Project& p) {
    doc::ops::EditResult e = doc::ops::setGrooveLayer(p, targets_, *region(), layer(), g, std::move(label));
    if (e) doc::ops::holdGrooveAutomation(p, view_.context().store().ids(), targets_, layer(), region()->range, g, *e);
    return e;
  });
}

const doc::AutomationLane* GrooveStrip::automation(doc::ParamKind k) const {
  if (targets_.empty() || !split_.commands.empty()) return nullptr;
  const doc::Snapshot& p = view_.context().doc();
  if (!p) return nullptr;
  for (const doc::AutomationLane* l : doc::grooveLanes(*p, targets_.front()))
    if (l->param == doc::ParamRef::groove(k, targets_.front(), layer())) return l;
  return nullptr;
}

namespace {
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
}  // namespace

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
                  groove::storeEdit(view_.context(), doc::ops::setGrooveAutomation(*view_.context().doc(), st.ids(), targets_, k, layer(), r->range, points), "Groove Automation");
  if (ok) (void)st.commitGesture();
  else (void)st.cancelGesture();
  refresh();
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
  return commit(withSplit([&](const doc::Project& p) { return doc::ops::setGrooveSections(p, targets_, start_, r, what); }), what);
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

bool GrooveStrip::removeGroove() {
  const doc::GrooveSection* r = region();
  if (!r) return false;
  if (gesture_) endGesture(false);
  const TickRange range = r->range;
  const doc::ops::EditResult e = withSplit([&](const doc::Project& p) { return doc::ops::clearGrooveRange(p, targets_, range); });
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
  g.base_doc = view_.context().doc();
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
    if (commitIt && !targets_.empty() && find(targets_.front(), start_)) {  // GR.14: the draft is stored
      draft_.reset();
      split_.commands.clear();
    }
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
  if (draft_ && seen_ == p->grooves) return;  // (a mixer move, a note edit: nothing here changed)
  const bool ours = split_.commands.empty() && std::all_of(tracks_.begin(), tracks_.end(), [&](doc::TrackId t) {
    const doc::GrooveSlot* g = doc::trackGroove(*p, t);
    return g != nullptr && g->enabled && isTargetGroove(g->id);
  });
  if (!ours || draft_ || !find(targets_.front(), start_)) {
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
  if (!p) return;
  struct Row {
    doc::TrackId track;
    const doc::GrooveSlot* groove;
    bool clips = false;
  };
  const UiTree* tr = view_.tree();
  const Rgba straightColour = tr != nullptr && tr->resources() != nullptr && tr->resources()->theme != nullptr ? tr->resources()->theme->text.secondary : hex(0x9AA5A8);
  std::vector<Row> play;  // the tracks that hold clips: what "every track" means
  std::vector<Row> all;
  doc::forEachTrack(*p, [&](const doc::Track& t, const doc::Track*) {
    const doc::GrooveSlot* g = doc::trackGroove(*p, t.id);
    if (g != nullptr && !g->enabled) g = nullptr;
    all.push_back({t.id, g, !t.clips.empty()});
    if (t.kind == doc::TrackKind::Midi || t.kind == doc::TrackKind::Audio) play.push_back({t.id, g});
  });
  auto mark = [&](const doc::GrooveSlot& g, const doc::GrooveSection& r) {
    Mark m{g.id, r.range, hex(g.colour.rgb), grooveMarkLabel(r.groove)};
    for (const doc::AutomationLane* l : doc::grooveLanes(*p, g.id))
      if (variesIn(*l, r.range)) {
        m.label += " \xC2\xB7 varies";
        break;
      }
    return m;
  };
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
  if (marks_.rows.empty()) return;
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const EditSurface& surf = view_.surfaces().own();
  const IRect c = intersect(canvas, ctx.clip);
  const float line = static_cast<float>(std::max(2, ctx.scale.px(kMarkLine)));
  for (const auto& [track, marks] : marks_.rows) {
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
  for (const Mark& m : rowMarks(t)) {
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

}  // namespace pq::views::arrangement
