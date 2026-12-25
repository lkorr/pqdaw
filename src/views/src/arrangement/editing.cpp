// Arrangement editing (T3.9): selection, clip move / copy / resize drags, time selection (rubber band), the edit
// commands behind the arrangement's actions, the in-process clipboard and the right-click edit + grid menu.
//
// Every edit is built by pq::doc::ops from the current snapshot and dispatched once: one undo step. Edits that need
// several builders (cut a range out of clips, then consolidate what is left inside it; clear a destination, then add
// pasted clips) chain them on a scratch snapshot (doc::apply) and dispatch the commands as one Batch.
//
// Drags never touch the document while they run: the lanes draw the dragged clips at their target (Editor::preview)
// and skip the originals; each frame damages only the previews' old and new rects. The edit is dispatched on
// release.

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

#include "../common/drag.h"
#include "../common/grid_menu.h"
#include "../common/region_warp.h"
#include "groove_strip.h"
#include "internal.h"
#include "pq/views/render_edit_port.h"
#include "pq/document/audio_clip.h"
#include "pq/document/commands.h"
#include "pq/ui/radial_menu.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/audio_clip/clip_edits.h"
#include "pq/views/audio_clip/clip_menu.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/midi_export.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/pitch_resolve.h"

namespace pq::views::arrangement {

using namespace pq::ui;
namespace am = arrangement_metrics;
using Selection = ArrangementView::Selection;

namespace {

// Logical px at each clip end that resize instead of move (ticket 2026-12-23_18-21-43: 4 px was too fine a target). On
// the title strip wide, and reaching a little past the clip's end; in the body narrower: a time selection from the clip's
// very start begins there.
constexpr float kEdgeGrabTitle = 12.0f, kEdgeGrabOutside = 5.0f;  // (kEdgeGrabBody: edit_surface.h)
constexpr size_t kMaxPreviewRects = 24;  // more dragged clips than this: their bounding box is damaged

Ticks floorMod(Ticks a, Ticks m) noexcept {
  const Ticks r = a % m;
  return r < 0 ? r + m : r;
}

// The start marker a clip has after its start edge moves to `start` (doc::ops::resizeClips' rule, edit_common.cpp
// withBounds): notes keep their arrangement time.
Ticks contentStartAfter(const doc::NoteClip& c, Ticks start) noexcept {
  if (start >= c.start) return doc::clipContentAt(c, start - c.start);
  const Ticks d = c.start - start;
  if (doc::clipLooped(c) && c.contentStart >= c.loop.start && c.contentStart < c.loop.end)
    return c.loop.start + floorMod(c.contentStart - d - c.loop.start, c.loop.end - c.loop.start);
  return c.contentStart - d;
}

// Commands applied to a scratch snapshot one after another and collected into one Batch (one undo step).
struct Chain {
  doc::Snapshot snap;
  doc::Batch batch;
  std::string error;
  doc::ChangeSet scratch;

  explicit Chain(doc::Snapshot s, std::string label) : snap(std::move(s)) { batch.label = std::move(label); }
  bool run(const doc::Command& c) {
    if (!error.empty()) return false;
    Result<doc::Snapshot> r = doc::apply(snap, c, scratch);
    if (!r) {
      error = r.error().message;
      return false;
    }
    snap = std::move(*r);
    batch.commands.push_back(c);
    return true;
  }
  bool run(const doc::ops::EditResult& e) {
    if (!error.empty()) return false;
    if (!e) {
      error = e.error().message;
      return false;
    }
    return e->empty() || run(e->command);
  }
};

bool overlaps(const doc::ClipSlot& c, Ticks s, Ticks e) noexcept { return c.start() < e && c.end() > s; }

// The clips of `tracks` (MIDI or audio: T5.6, either kind) that lie in [s, e) once those crossing its edges are split
// there (in `ch`; each piece plays what the clip played): the material of a time selection as whole clips. `want`
// (none: every clip) picks the clips taking part; the others are neither cut nor returned. Empty on an error (ch.error).
using ClipFilter = bool (*)(const doc::ClipSlot&);
std::vector<doc::ClipRef> cutToRange(Chain& ch, doc::IdSource& ids, std::span<const doc::TrackId> tracks, Ticks s, Ticks e,
                                     ClipFilter want = nullptr) {
  std::vector<doc::ClipRef> crossing, inside;
  if (e <= s) return inside;
  auto takes = [&](const doc::ClipSlot& c) { return overlaps(c, s, e) && (want == nullptr || want(c)); };
  for (doc::TrackId id : tracks)
    if (const doc::Track* t = doc::findTrackPtr(*ch.snap, id))
      for (const doc::ClipSlot& c : t->clips)
        if (takes(c) && (c.start() < s || c.end() > e)) crossing.push_back({id, c.id});
  const Ticks cuts[] = {s, e};
  if (!crossing.empty() && !ch.run(doc::ops::splitClips(*ch.snap, ids, crossing, cuts))) return inside;
  for (doc::TrackId id : tracks)
    if (const doc::Track* t = doc::findTrackPtr(*ch.snap, id))
      for (const doc::ClipSlot& c : t->clips)
        if (takes(c) && c.start() >= s && c.end() <= e) inside.push_back({id, c.id});
  return inside;
}

// Removes whatever lies in [s, e) on a MIDI or audio track: the clips crossing the edges are split there, then the
// pieces inside are deleted. Nothing when no clip meets the range.
bool carve(Chain& ch, doc::IdSource& ids, doc::TrackId track, Ticks s, Ticks e) {
  const std::vector<doc::ClipRef> inside = cutToRange(ch, ids, std::span<const doc::TrackId>(&track, 1), s, e);
  if (!ch.error.empty()) return false;
  if (inside.empty()) return true;
  return ch.run(doc::ops::deleteClips(*ch.snap, inside));
}

// A copy of a clip with fresh clip and note ids at `start` (as doc::ops copies clips). T5.6: an audio clip keeps its
// audio (warp Off: its length re-derived at the new start).
doc::ClipSlot cloneFresh(const doc::ClipSlot& slot, doc::IdSource& ids, Ticks start, const doc::Timeline& timeline) {
  doc::ClipSlot out;
  if (slot.audio) {
    doc::AudioClip a = doc::audioMovedTo(timeline, *slot.audio, start);
    a.id = ids.clip();
    a.crossfadeIn = 0;  // a pasted clip has no neighbour yet
    out.id = a.id;
    out.audio = std::make_shared<const doc::AudioClip>(std::move(a));
    return out;
  }
  doc::NoteClip nc = doc::ops::cloneNoteClip(*slot.clip, ids);  // JI groups, written identities and note curves copied with it
  nc.start = start;
  out.id = nc.id;
  out.clip = std::make_shared<const doc::NoteClip>(std::move(nc));
  return out;
}

const doc::ClipSlot* findClip(const doc::Project& p, const doc::ClipRef& r) noexcept {
  const doc::Track* t = doc::findTrackPtr(p, r.track);
  if (!t) return nullptr;
  const int32_t i = doc::findClipIndex(*t, r.clip);
  return i < 0 ? nullptr : &t->clips[static_cast<size_t>(i)];
}

// SW.6 (SW-A-34): findClip over many refs: each track found once (findTrackPtr walks the project), each clip in its
// track's list.
struct ClipFinder {
  const doc::Project& p;
  std::unordered_map<uint32_t, const doc::Track*> tracks;
  const doc::Track* track(doc::TrackId id) {
    const auto [it, added] = tracks.try_emplace(id.value, nullptr);
    if (added) it->second = doc::findTrackPtr(p, id);
    return it->second;
  }
  const doc::ClipSlot* operator()(const doc::ClipRef& r) {
    const doc::Track* t = track(r.track);
    if (!t) return nullptr;
    const int32_t i = doc::findClipIndex(*t, r.clip);
    return i < 0 ? nullptr : &t->clips[static_cast<size_t>(i)];
  }
};

// BR.E: what a clip edit of the selection (`0`, R) acts on — with a time range, the parts of the selected tracks' clips
// inside it, each clip crossing an edge split there first (in `ch`: the edit then changes only the selected part, one
// undo step with the cuts); else the selected clips. `want` picks the clips the edit applies to (others are not cut).
std::vector<doc::ClipRef> selectedMaterial(Chain& ch, doc::IdSource& ids, const Selection& sel,
                                           std::span<const doc::TrackId> tracks, ClipFilter want) {
  if (sel.range && sel.time && sel.time->end > sel.time->start)
    return cutToRange(ch, ids, tracks, sel.time->start, sel.time->end, want);
  std::vector<doc::ClipRef> out;
  for (const doc::ClipRef& r : sel.clips)
    if (const doc::ClipSlot* c = findClip(*ch.snap, r); c && (want == nullptr || want(*c))) out.push_back(r);
  return out;
}

bool isAudioClip(const doc::ClipSlot& c) { return c.isAudio(); }

void collectMidi(const doc::Track& t, std::vector<doc::TrackId>& out, bool audioToo = false) {
  if (t.kind == doc::TrackKind::Midi || (audioToo && t.kind == doc::TrackKind::Audio)) {
    if (std::find(out.begin(), out.end(), t.id) == out.end()) out.push_back(t.id);
    return;
  }
  for (const doc::TrackPtr& c : t.children) collectMidi(*c, out, audioToo);
}

}  // namespace

// --- construction, geometry ---------------------------------------------------------------------------------

Editor::Editor(ArrangementView& view) : view_(view), ctx_(view.context()) {}

Editor::~Editor() {
  // SX.2: the clip menu ends its gesture and lets go of the document while the views still exist.
  if (ui::RadialMenu* m = clipMenu()) m->close();
  if (hookTree_) hookTree_->removeObserver(&layoutHook_);
}

// --- the clip popup (SX.2 / SX.5 / SX.6) --------------------------------------------------------------------

doc::ClipRef Editor::popupTarget() const {
  if (sel_.clips.size() != 1 || !clip_edits::findAudioClip(*ctx_.doc(), sel_.clips.front())) return {};
  return sel_.clips.front();
}

bool Editor::popupHiddenByDrag() const noexcept {
  return (drag_.kind != DragKind::None && drag_.moved) || view_.automation().dragging() || view_.comper().dragging() ||
         view_.rulerEditing();
}

bool Editor::clipPopupShown() const noexcept {
  const ui::RadialMenu* m = clipMenu();
  return m != nullptr && m->visible();
}

void Editor::dragStateChanged() {
  const bool pressed = drag_.kind != DragKind::None, hidden = popupHiddenByDrag();
  const bool zoom = ctx_.sampleZooms() && (pressed != zoomPressed_ || (zoomStale_ && !pressed && !hidden));  // ZW.1, ZW.6
  if (hidden != popupDragHidden_ || zoom) syncClipPopup();
}

bool Editor::dismissClipPopup() {
  if (!clipPopupShown()) return false;
  popupDismissed_ = true;
  syncClipPopup();
  return true;
}

void Editor::toggleClipPopup() {
  if (!popupTarget().clip.valid()) return;
  popupDismissed_ = clipPopupShown();
  syncClipPopup();
}

// The surface the popup hugs its clip on: the one the clip was last pressed on while it is shown and has the clip's
// row, else the first active one that has it (the arrangement's lanes first). Null: none shows the clip's track.
EditSurface* Editor::popupSurface(doc::TrackId track) const noexcept {
  EditSurface* first = nullptr;
  for (EditSurface* s : view_.surfaces().all()) {
    if (s->magnifies() || !s->active() || s->widget().tree() == nullptr || s->rowOf(track) < 0) continue;
    if (s == popupSurface_) return s;
    if (first == nullptr) first = s;
  }
  return first;
}

static IRect unite(const IRect& a, const IRect& b) noexcept {
  const int32_t x = std::min(a.x, b.x), y = std::min(a.y, b.y);
  return {x, y, std::max(a.right(), b.right()) - x, std::max(a.bottom(), b.bottom()) - y};
}

// Vertical scroll, track heights, the window: what follows the clips does so after every layout.
void Editor::hookLayout(UiTree* tr) {
  if (hookTree_ == tr) return;
  if (hookTree_) hookTree_->removeObserver(&layoutHook_);
  hookTree_ = tr;
  if (tr) tr->addObserver(&layoutHook_);
}

IRect Editor::highlightRect(const EditSurface& s, const Selection& sel) {
  if (!sel.time || sel.time->end <= sel.time->start) return {};
  const IRect v = s.viewport();
  IRect u{};
  for (const doc::TrackId t : sel.tracks) {
    const int32_t row = s.rowOf(t);
    if (row < 0) continue;
    const IRect lane = s.rowLaneRect(row);
    const TimeAxis ax = s.axis(row);
    const float x0 = std::clamp(ax.x(static_cast<double>(sel.time->start)), static_cast<float>(v.x), static_cast<float>(v.right()));
    const float x1 = std::clamp(ax.x(static_cast<double>(sel.time->end)), static_cast<float>(v.x), static_cast<float>(v.right()));
    const auto a = static_cast<int32_t>(std::floor(x0)), b = static_cast<int32_t>(std::ceil(x1));
    const IRect r = intersect(IRect{a, lane.y, b - a, lane.h}, v);
    if (!r.empty()) u = u.empty() ? r : unite(u, r);
  }
  return u;
}

// ZW.5: the clips are every audio clip one track has in the highlighted stretch, and more than one: that stretch.
std::optional<TickRange> Editor::groupOf(std::span<const doc::ClipRef> clips) const {
  if (clips.size() < 2) return std::nullopt;
  for (const doc::ClipRef& r : clips)
    if (r.track != clips.front().track) return std::nullopt;
  const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), clips.front().track);
  if (t == nullptr) return std::nullopt;
  std::unordered_set<uint32_t> chosen;
  for (const doc::ClipRef& r : clips) chosen.insert(r.clip.value);
  Ticks lo = std::numeric_limits<Ticks>::max(), hi = std::numeric_limits<Ticks>::min();
  for (const doc::ClipSlot& c : t->clips)
    if (chosen.contains(c.id.value)) lo = std::min(lo, c.start()), hi = std::max(hi, c.end());
  if (sel_.range && sel_.time) lo = std::max(lo, sel_.time->start), hi = std::min(hi, sel_.time->end);
  if (hi <= lo) return std::nullopt;
  for (const doc::ClipSlot& c : t->clips)
    if (c.isAudio() && c.start() < hi && c.end() > lo && !chosen.contains(c.id.value)) return std::nullopt;  // one between them is left out
  return TickRange{lo, hi};
}

TickRange Editor::settled(const doc::Track& t, TickRange was) const {
  TickRange r{std::numeric_limits<Ticks>::max(), std::numeric_limits<Ticks>::min()};
  for (const doc::ClipSlot& c : t.clips) {
    if (!c.isAudio()) continue;
    TickRange at{c.start(), c.end()};
    const auto it = std::lower_bound(zoomLaid_.begin(), zoomLaid_.end(), c.id.value, [](const auto& a, uint32_t id) { return a.first < id; });
    const bool had = it != zoomLaid_.end() && it->first == c.id.value;
    if (had ? it->second == at : !selected(c.id)) at = {std::max(at.start, was.start), std::min(at.end, was.end)};
    if (at.start < at.end) r = {std::min(r.start, at.start), std::max(r.end, at.end)};
  }
  return r.start < r.end ? r : was;
}

void Editor::syncSampleZoom() {
  SampleZoom& zoom = *ctx_.sampleZoom();
  popupDragHidden_ = popupHiddenByDrag();
  zoomPressed_ = zoomPress_ || drag_.kind != DragKind::None;
  if (zoomStale_ && !zoomPressed_ && !popupDragHidden_) {
    zoomStale_ = false;
    ClipFinder find{*ctx_.doc(), {}};
    std::vector<doc::ClipRef> clips;
    std::optional<TickRange> group = keptGroup_;
    doc::TrackId track = keptTrack_;
    if (!group) {
      for (const doc::ClipRef& r : sel_.clips)
        if (const doc::ClipSlot* c = find(r); c != nullptr && c->isAudio()) clips.push_back(r);
      group = groupOf(clips);
      if (group) track = clips.front().track;
    }
    zoomKept_ = !group && clips.empty();
    if (zoomKept_) {  // what it had, less what went
      clips = std::move(zoomClips_);
      std::erase_if(clips, [&](const doc::ClipRef& r) {
        const doc::ClipSlot* c = find(r);
        return c == nullptr || !c->isAudio();
      });
      if (!clips.empty() && zoomGroup_) group = zoomGroup_, track = clips.front().track;
    } else {
      zoomSel_ = sel_;
    }
    zoomStays_ = group && (keptGroup_ || zoomKept_);
    std::vector<std::pair<uint32_t, TickRange>> laid;
    if (group) {  // in song order, whichever was pressed
      clips.clear();
      if (const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), track)) {
        if (zoomStays_) group = settled(*t, *group);
        for (const doc::ClipSlot& c : t->clips)
          if (c.isAudio() && c.start() < group->end && c.end() > group->start) {
            clips.push_back({track, c.id});
            laid.emplace_back(c.id.value, TickRange{c.start(), c.end()});
          }
      }
      std::sort(laid.begin(), laid.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
      if (keptGroup_) keptGroup_ = group;
    }
    zoomLaid_ = std::move(laid);
    zoomClips_ = std::move(clips);
    zoomGroup_ = group;
    const auto it = group ? zoomClips_.end() : std::find_if(zoomClips_.begin(), zoomClips_.end(),
                            [&](const doc::ClipRef& r) { return r.clip == popupPress_.clip && r.track == popupPress_.track; });
    if (it != zoomClips_.end()) std::rotate(zoomClips_.begin(), it, it + 1);
  }
  zoomShown_ = true;
  SampleZoom::Target t;
  t.clips = zoomClips_;
  t.serial = zoomSerial_;
  t.pressed = zoomPressed_;
  t.hidden = popupDragHidden_;
  t.kept = zoomKept_;
  t.group = zoomGroup_;
  t.stays = zoomStays_;
  t.pressX = std::numeric_limits<float>::quiet_NaN();
  if (zoomClips_.empty()) return zoom.show(t);
  const doc::ClipRef lead = zoomClips_.front();
  const doc::ClipSlot* c = findClip(*ctx_.doc(), lead);
  const bool ranged = zoomSel_.range && zoomSel_.time.has_value();
  if (zoomGroup_) {
    if (ranged && *zoomSel_.time != *zoomGroup_) t.highlight = zoomSel_.time;
  } else if (zoomClips_.size() == 1 && c != nullptr && ranged && (zoomSel_.time->start > c->start() || zoomSel_.time->end < c->end())) {
    t.highlight = zoomSel_.time;  // part of it
  }
  EditSurface* sp = popupSurface(lead.track);
  if (sp == nullptr) return zoom.show(t);  // drawn nowhere (the mixer over the lanes)
  hookLayout(sp->widget().tree());
  EditSurface& s = *sp;
  const int32_t row = s.rowOf(lead.track);
  const IRect all = highlightRect(s, zoomSel_);
  if (zoomGroup_) {
    if (row >= 0) {
      const IRect v = s.viewport(), lane = s.rowLaneRect(row);
      const TimeAxis ax = s.axis(row);
      const auto at = [&](Ticks x) { return std::clamp(ax.x(static_cast<double>(x)), static_cast<float>(v.x), static_cast<float>(v.right())); };
      const auto a = static_cast<int32_t>(std::floor(at(zoomGroup_->start))), b = static_cast<int32_t>(std::ceil(at(zoomGroup_->end)));
      t.region = intersect(IRect{a, lane.y, b - a, lane.h}, v);
    }
  } else if (zoomClips_.size() == 1 && c != nullptr) {
    if (row >= 0) t.region = intersect(playedClipBox(s, row, *c), s.viewport());
    if (t.highlight) t.region = intersect(t.region, all);
  } else {
    t.region = all;
  }
  t.lanes = s.viewport();
  t.clear = all.empty() ? t.region : t.region.empty() ? all : unite(t.region, all);
  if (zoomKept_)  // (what is highlighted now stays in view too)
    if (const IRect now = highlightRect(s, sel_); !now.empty()) t.clear = t.clear.empty() ? now : unite(t.clear, now);
  if (c != nullptr && row >= 0 && popupPress_.clip == lead.clip && popupPress_.track == lead.track && !t.clear.empty())
    t.pressX = std::clamp(static_cast<float>(s.axis(row).x(static_cast<double>(c->start()) + popupPressDt_)), static_cast<float>(t.clear.x),
                          static_cast<float>(t.clear.right()));
  zoom.show(t);
}

void Editor::syncClipPopup() {
  ui::RadialMenu* m = clipMenu();
  if (ctx_.sampleZooms()) {  // ZW.1: the window under the clip rather than the popup around it
    if (m) m->close();
    syncSampleZoom();
    return;
  }
  if (std::exchange(zoomShown_, false) && ctx_.sampleZoom() != nullptr) ctx_.sampleZoom()->hide();
  const doc::ClipRef ref = popupTarget();
  EditSurface* sp = ref.clip.valid() && !popupDismissed_ ? popupSurface(ref.track) : nullptr;
  UiTree* tr = sp != nullptr ? sp->widget().tree() : nullptr;
  if (tr == nullptr) {
    popupDragHidden_ = false;
    if (m) m->close();
    return;
  }
  popupDragHidden_ = popupHiddenByDrag();
  if (m && !(clipMenuRef_.clip == ref.clip && clipMenuRef_.track == ref.track && clipMenuSurface_ == sp)) {
    m->close();  // another clip, or the clip shown on another surface: its own popup there
    m = nullptr;
  }
  hookLayout(tr);
  // Where: the clip's part in the lanes' view, centred on the press (as a time in the clip: it follows the clip).
  EditSurface& s = *sp;
  const int32_t row = s.rowOf(ref.track);
  const doc::ClipSlot* c = findClip(*ctx_.doc(), ref);
  IRect anchor{};
  if (row >= 0 && c) anchor = intersect(playedClipBox(s, row, *c), s.viewport());
  if (anchor.empty() || popupDragHidden_) {  // out of view (scrolled away, a folded group) or a drag runs: hidden
    if (m && m->visible()) m->setVisible(false);
    return;
  }
  float x = std::numeric_limits<float>::quiet_NaN();
  if (popupPress_.clip == ref.clip && popupPress_.track == ref.track) {
    const float px = static_cast<float>(s.axis(row).x(static_cast<double>(c->start()) + popupPressDt_));
    x = std::clamp(px, static_cast<float>(anchor.x), static_cast<float>(anchor.right()));
  }
  if (m) {
    m->moveAround(s.widget(), anchor, x);
    if (!m->visible()) m->setVisible(true);
    return;
  }
  auto flag = std::make_shared<ui::RadialMenu*>(nullptr);
  m = views::openClipMenu(ctx_, s.widget(), anchor, ref, x, [flag] { *flag = nullptr; }, true);
  if (!m) return;
  *flag = m;
  clipMenu_ = std::move(flag);
  clipMenuRef_ = ref;
  clipMenuSurface_ = sp;
}

Grid Editor::grid() const noexcept {
  const doc::Snapshot& p = view_.shown();
  trackGridSections(*p, gridTrack(), 0, gridSections_);  // (a handful of sections; the arrangement's time is song ticks)
  return Grid(ctx_.grid(), p->timeline->sigMap, geo().gridPxPerTick()).withSections(gridSections_);
}

doc::TrackId Editor::gridTrack() const noexcept {
  const auto& rows = geo().rows();
  if (gridRow_ >= 0 && static_cast<size_t>(gridRow_) < rows.size() && !rows[static_cast<size_t>(gridRow_)].group)
    return rows[static_cast<size_t>(gridRow_)].id;
  for (const ArrangementRow& r : rows)
    if (!r.group && trackSelected(r.id)) return r.id;
  return {};
}

Ticks Editor::snapTick(Ticks t) const noexcept { return grid().snap(t); }

Ticks Editor::tickAt(int32_t row, float x) const noexcept { return static_cast<Ticks>(std::llround(geo().axis(row).tick(x))); }

int32_t Editor::rowOf(doc::TrackId id) const noexcept { return geo().rowOf(id); }

// The row under y, clamped to the first / last row when y is above / below them (the surface's rule).
int32_t Editor::clampRow(float y) const noexcept { return geo().clampRow(y); }

EditSurface& Editor::geo() const noexcept {
  if (drag_.kind != DragKind::None && drag_.surface != nullptr) return *drag_.surface;
  return view_.surfaces().current();
}

IRect Editor::playedClipBox(const EditSurface& s, int32_t row, const doc::ClipSlot& c) const {
  Ticks a = c.start(), b = c.end();
  if (c.audio && row >= 0 && static_cast<size_t>(row) < s.rows().size()) {  // GR.13: where its track's groove plays it
    const TimeWarp groove = view_.model().trackWarp(s.rows()[static_cast<size_t>(row)].id);
    a = groove.fwd(a);
    b = std::max(groove.fwd(b), a + 1);
  }
  return clipBox(s, row, a, b);
}

IRect Editor::clipBox(const EditSurface& s, int32_t row, Ticks start, Ticks end) noexcept {
  const IRect lane = s.rowLaneRect(row);
  const IRect lv = s.viewport();
  const TimeAxis ax = s.axis(row);
  const float lo = static_cast<float>(lv.x - 8), hi = static_cast<float>(lv.right() + 8);
  const float x0 = std::clamp(std::round(ax.x(static_cast<double>(start))), lo, hi);
  const float x1 = std::clamp(std::max(x0 + 1.0f, std::round(ax.x(static_cast<double>(end)))), lo, hi);
  return {static_cast<int32_t>(x0), lane.y, std::max(1, static_cast<int32_t>(x1 - x0)), lane.h};
}

Editor::Hit Editor::hitTest(Vec2 p) const {
  Hit h;
  const EditSurface& g = geo();
  h.row = g.rowAt(p.y);
  if (h.row < 0) return h;
  const ArrangementRow& row = g.rows()[static_cast<size_t>(h.row)];
  if (row.group || row.track->clips.empty()) return h;
  const IRect lane = g.rowLaneRect(h.row);
  const float top = static_cast<float>(lane.y + 1), bottom = static_cast<float>(lane.bottom() - 1);
  if (p.y < top || p.y >= bottom) return h;
  const UiScale s = view_.tree() ? view_.tree()->uiScale() : UiScale{};
  const TimeAxis ax = g.axis(h.row);
  const doc::Track& t = *row.track;
  const ClipIndex& ix = view_.model().clips(t);
  const float titleB = top + static_cast<float>(g.clipTitleHeight(h.row));
  const bool inTitle = p.y < titleB || bottom - titleB < 4.0f;  // a body under 4 px: the clip is all title
  h.inBody = !inTitle;
  const float out = inTitle ? static_cast<float>(s.px(kEdgeGrabOutside)) : 0.0f;
  const auto from = static_cast<Ticks>(std::floor(ax.tick(p.x - 1.0f - out)));
  const auto to = static_cast<Ticks>(std::ceil(ax.tick(p.x + 1.0f + out))) + 1;
  size_t near = t.clips.size();  // the clip whose edge is nearest beside the pointer, when no clip is under it
  float nearD = out;
  int nearZone = 0;
  // GR.13: an audio clip is drawn (and pressed) where its track's groove plays it: its edges at R(edge).
  const TimeWarp groove = t.kind == doc::TrackKind::Audio ? view_.model().trackWarp(t.id) : TimeWarp{};
  const auto [wFrom, wTo] = view_.model().writtenWindow(t, from, to);
  const auto [a, b] = ix.visible(wFrom, wTo);
  for (size_t j = b; j-- > a;) {  // the last drawn is on top
    const float x0 = std::round(ax.x(static_cast<double>(groove.fwd(ix.start[j]))));
    const float x1 = std::max(x0 + 1.0f, std::round(ax.x(static_cast<double>(groove.fwd(ix.end[j])))));
    if (p.x < x0 || p.x >= x1) {
      const float d = p.x < x0 ? x0 - p.x : p.x - x1;
      if (d < nearD) near = j, nearD = d, nearZone = p.x < x0 ? -1 : 1;
      continue;
    }
    h.clip = &t.clips[j];
    h.ref = {t.id, t.clips[j].id};
    const float edge = std::min(static_cast<float>(s.px(inTitle ? kEdgeGrabTitle : kEdgeGrabBody)), std::floor((x1 - x0) / 4.0f));
    // T5.6: an audio clip's handles (fades, gain) at the top of its body take the press before the edges.
    if (const doc::AudioClipPtr& ac = t.clips[j].audio; ac && p.y >= titleB && !g.magnifies() && ctx_.sampleAvailable(ac->sample)) {
      const AudioHandleRects hr = audioHandles(*ac, x0, x1, titleB, bottom - 1.0f, ax.k, s.factor);
      const float slop = std::max(1.0f, std::round(2.0f * s.factor));
      auto in = [&](const Rect& r) { return p.x >= r.x0 - slop && p.x < r.x1 + slop && p.y >= r.y0 - slop && p.y < r.y1 + slop; };
      if (hr.show) {
        if (in(hr.gain)) h.zone = kZoneGain;
        else if (in(hr.fadeIn)) h.zone = kZoneFadeIn;
        else if (in(hr.fadeOut)) h.zone = kZoneFadeOut;
        if (h.zone >= kZoneFadeIn) return h;
      }
    }
    if (edge >= 1.0f && p.x < x0 + edge) h.zone = -1;
    else if (edge >= 1.0f && p.x >= x1 - edge) h.zone = 1;
    else h.zone = inTitle ? 0 : 2;
    return h;
  }
  if (near < t.clips.size()) {
    h.clip = &t.clips[near];
    h.ref = {t.id, t.clips[near].id};
    h.zone = nearZone;
  }
  return h;
}

// --- selection ----------------------------------------------------------------------------------------------

Selection Editor::selectionOfClips(std::vector<doc::ClipRef> clips) const {
  Selection s;
  ClipFinder find{*ctx_.doc(), {}};
  Ticks lo = std::numeric_limits<Ticks>::max(), hi = std::numeric_limits<Ticks>::min();
  std::unordered_set<uint32_t> seen, seenTracks;  // SW.6 (SW-A-34): was a linear search per clip (O(k²))
  seen.reserve(clips.size());
  for (const doc::ClipRef& r : clips) {
    const doc::ClipSlot* c = find(r);
    if (!c || !seen.insert(r.clip.value).second) continue;
    s.clips.push_back(r);
    lo = std::min(lo, c->start());
    hi = std::max(hi, c->end());
    if (seenTracks.insert(r.track.value).second) s.tracks.push_back(r.track);
  }
  std::vector<std::pair<uint32_t, doc::TrackId>> order;  // rows in order, hidden tracks last (each row found once)
  order.reserve(s.tracks.size());
  for (const doc::TrackId t : s.tracks) order.emplace_back(static_cast<uint32_t>(rowOf(t)), t);
  std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  for (size_t i = 0; i < order.size(); ++i) s.tracks[i] = order[i].second;
  if (!s.clips.empty()) s.time = TickRange{lo, hi};
  return s;
}

void Editor::setSelection(Selection s, bool showInClipView) {
  Selection old = std::move(sel_);
  sel_ = std::move(s);
  zoomStale_ = true;
  keptGroup_ = std::exchange(nextGroup_, std::nullopt);
  keepStretch();
  ids_.clear();
  for (const doc::ClipRef& r : sel_.clips) ids_.push_back(r.clip.value);
  std::sort(ids_.begin(), ids_.end());
  trackIds_.clear();
  for (doc::TrackId t : sel_.tracks) trackIds_.push_back(t.value);
  std::sort(trackIds_.begin(), trackIds_.end());
  damageSelection(old, sel_);
  if (old.tracks != sel_.tracks || tracksAlone(old) != tracksAlone(sel_)) {
    view_.syncHeaderSelection();  // T3.10: selected headers are tinted
    for (EditSurface* surface : view_.surfaces().all()) surface->headersChanged();
  }
  view_.setTimeSelection(sel_.time && sel_.time->end > sel_.time->start ? sel_.time : std::nullopt);
  if (showInClipView && !sel_.clips.empty()) {
    // BR23.A: a clip pressed comes up centred on the press (one on show already: at the release, a drag leaves it be).
    const doc::ClipRef& c = sel_.clips.front();
    const doc::ClipRef& shown = ctx_.detailClip();
    const bool pressed = detailAt_ && c.clip == popupPress_.clip && c.track == popupPress_.track;
    ctx_.setDetailClip(c, pressed && !(shown.clip == c.clip && shown.track == c.track) ? detailAt_ : std::nullopt);
  }
  ctx_.setSelectedTracks(sel_.tracks);
  if (old.tracks != sel_.tracks)  // CV.2 (a second track selected leaves the first the selected one)
    for (EditSurface* surface : view_.surfaces().all()) surface->tracksSelected();
  // SX.6: the clip popup follows the selection (Esc's dismissal lasts until the selected clips change).
  if (!std::equal(old.clips.begin(), old.clips.end(), sel_.clips.begin(), sel_.clips.end(),
                  [](const doc::ClipRef& a, const doc::ClipRef& b) { return a.clip == b.clip && a.track == b.track; }))
    popupDismissed_ = false;
  syncClipPopup();
  view_.grooveStrip().selectionChanged();  // GU2.1: an open groove window follows
}

// ZW.7: what is selected in the sample window leaves the stretch it shows on show.
void Editor::keepStretch() {
  const EditSurface& s = geo();
  if (keptGroup_ || !zoomGroup_ || !s.magnifies() || s.rows().empty()) return;
  keptGroup_ = zoomGroup_;
  keptTrack_ = s.rows().front().id;
}

// ZW.7: what an edit made of the clips selected in the sample window stays in it, whatever gave the edit (a key, its menu, an
// undo). Not a selection made by hand in the lanes: the window then shows that one.
Selection Editor::keepMade(Selection s) {
  if (!s.clips.empty() && std::all_of(s.clips.begin(), s.clips.end(), [&](const doc::ClipRef& r) { return r.track == keptTrack_; })) nextGroup_ = keptGroup_;
  return s;
}

void Editor::selectResult(Selection s, bool showInClipView) {
  const std::optional<TickRange> was = sel_.time;
  setSelection(std::move(s), showInClipView);
  if (drag_.kind != DragKind::None || !sel_.time || sel_.time->end <= sel_.time->start) return;
  if (!was || was->end <= was->start || was->start != sel_.time->start) ctx_.startAtRange(*sel_.time);  // (an insert marker is no highlight)
}

// [t0, t1] covering the time selection (or insert marker) and every selected clip. False when there is neither.
bool Editor::spanOf(const Selection& s, double& t0, double& t1) const {
  bool any = false;
  t0 = std::numeric_limits<double>::max();
  t1 = std::numeric_limits<double>::lowest();
  if (s.time) {
    t0 = static_cast<double>(s.time->start);
    t1 = static_cast<double>(s.time->end);
    any = true;
  }
  ClipFinder find{*view_.shown(), {}};  // SW.6: each track found once
  for (const doc::ClipRef& r : s.clips)
    if (const doc::ClipSlot* c = find(r)) {
      t0 = std::min(t0, static_cast<double>(c->start()));
      t1 = std::max(t1, static_cast<double>(c->end()));
      any = true;
    }
  return any;
}

// The selected tracks' rows: whole rows (their tint changes) or only the columns of [t0, t1].
// TX.lane-edit: on every active surface (the arrangement and the lane windows show one selection).
void Editor::damageRows(const Selection& s, double t0, double t1, bool fullRows) {
  UiTree* tr = view_.tree();
  if (!tr) return;
  for (EditSurface* surf : view_.surfaces().all()) {
    if (!surf->active()) continue;
    const IRect lv = surf->viewport();
    for (doc::TrackId t : s.tracks) {
      const int32_t row = surf->rowOf(t);
      if (row < 0) continue;
      const IRect lane = surf->rowLaneRect(row);
      int32_t x0 = lane.x, x1 = lane.right();
      if (!fullRows) {
        const TimeAxis ax = surf->axis(row);
        const float lo = static_cast<float>(lane.x - 4), hi = static_cast<float>(lane.right() + 4);
        x0 = std::max(lane.x, static_cast<int32_t>(std::clamp(std::floor(ax.x(t0)), lo, hi)) - 3);
        x1 = std::min(lane.right(), static_cast<int32_t>(std::clamp(std::ceil(ax.x(t1)), lo, hi)) + 3);
        if (x1 <= x0) continue;
      }
      const IRect r = intersect(IRect{x0, lane.y, x1 - x0, lane.h}, lv);
      if (!r.empty()) tr->damage().add(r.toRect());
    }
  }
}

void Editor::damageSelection(const Selection& a, const Selection& b) {
  if (a.tracks != b.tracks || tracksAlone(a) != tracksAlone(b)) {
    damageRows(a, 0, 0, true);
    damageRows(b, 0, 0, true);
    return;
  }
  double a0 = 0, a1 = 0, b0 = 0, b1 = 0;
  const bool ha = spanOf(a, a0, a1), hb = spanOf(b, b0, b1);
  if (!ha && !hb) return;
  damageRows(b, std::min(ha ? a0 : b0, hb ? b0 : a0), std::max(ha ? a1 : b1, hb ? b1 : a1), false);
}

void Editor::afterDocumentChange(const doc::StoreEvent& e) {
  zoomStale_ = true;
  if (e.kind == doc::StoreEventKind::Reset) {
    drag_ = {};
    hover_ = {};
    sel_ = {};
    ids_.clear();
    trackIds_.clear();
    view_.setTimeSelection(std::nullopt);
    syncClipPopup();
    return;
  }
  // SW-A-21: a clip move / resize survives a change elsewhere (a mapped knob, a recording, another view's edit); it
  // ends, with a word on the status line, only when a dragged clip changed or went, or the rows it indexes changed.
  if ((drag_.kind == DragKind::Move || drag_.kind == DragKind::Resize || (drag_.kind == DragKind::Slide && drag_.changed)) && !clipDragHolds()) {
    const char* const what = drag_.kind == DragKind::Move ? "Move" : drag_.kind == DragKind::Resize ? "Resize" : "Slide";
    cancelDrag();
    ctx_.setStatus(std::string(what) + " stopped: the clips changed under it");
  }
  // T5.6: an audio handle drag edits the document itself (its own gesture); anything else ending the gesture (undo)
  // ends the drag.
  if ((drag_.kind == DragKind::Fade || drag_.kind == DragKind::Gain) && !ctx_.store().inGesture()) drag_ = {};
  // Drop what no longer exists (undo of a creation, a deleted track). The lanes repaint fully after a document
  // change, so nothing needs damaging here.
  const doc::Project& p = *ctx_.doc();
  const size_t nc = sel_.clips.size(), nt = sel_.tracks.size();
  ClipFinder find{p, {}};  // SW.6 (SW-A-34): each track found once, not once per selected clip
  // SEL.1: an undo / redo that moves or resizes the selected clips takes their highlight along (it stayed where they had been),
  // also to another track, where a clip keeps its id.
  const bool follow = (e.kind == doc::StoreEventKind::Undo || e.kind == doc::StoreEventKind::Redo) && !sel_.range && !sel_.clips.empty();
  const auto span = [&](ClipFinder in) {
    TickRange r{std::numeric_limits<Ticks>::max(), std::numeric_limits<Ticks>::min()};
    for (const doc::ClipRef& c : sel_.clips)
      if (const doc::ClipSlot* x = in(c)) r = {std::min(r.start, x->start()), std::max(r.end, x->end())};
    return r;
  };
  TickRange was{};
  bool elsewhere = false;  // a selected clip is on another track now
  if (follow) {
    was = span({*e.before, {}});
    std::unordered_map<uint32_t, doc::ClipRef*> gone;
    for (doc::ClipRef& r : sel_.clips)
      if (find(r) == nullptr) gone.emplace(r.clip.value, &r);
    if (!gone.empty())
      doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
        for (const doc::ClipSlot& c : t.clips)
          if (const auto it = gone.find(c.id.value); it != gone.end()) it->second->track = t.id, elsewhere = true;
      });
  }
  std::erase_if(sel_.clips, [&](const doc::ClipRef& r) { return find(r) == nullptr; });
  std::erase_if(sel_.tracks, [&](doc::TrackId t) { return find.track(t) == nullptr; });
  if (sel_.clips.size() != nc || sel_.tracks.size() != nt) {
    Selection s = std::move(sel_);
    sel_ = {};
    if (s.clips.empty() && s.tracks.empty()) s.time.reset();
    setSelection(std::move(s), false);
  }
  if (follow && !sel_.clips.empty() && (elsewhere || was != span(find))) selectResult(keepMade(selectionOfClips(sel_.clips)), false);
  syncClipPopup();  // SX.6: the clip moved, resized or went (and its popup with it)
}

bool Editor::clipDragHolds() const {
  const auto rows = geo().rows();
  if (rows.size() != drag_.rowIds.size()) return false;
  for (size_t i = 0; i < rows.size(); ++i)
    if (rows[i].id != drag_.rowIds[i]) return false;
  const doc::Project& p = *ctx_.doc();
  for (const DragClip& c : drag_.clips) {  // the snapshot is immutable: the same pointers mean the same clip
    const doc::Track* t = doc::findTrackPtr(p, c.ref.track);
    const int32_t i = t ? doc::findClipIndex(*t, c.ref.clip) : -1;
    if (i < 0) return false;
    const doc::ClipSlot& now = t->clips[static_cast<size_t>(i)];
    if (now.clip != c.clip.clip || now.audio != c.clip.audio) return false;
  }
  return true;
}

void Editor::selectTrack(doc::TrackId id, Mods mods, bool takeFocus) {
  if (UiTree* t = view_.tree(); t != nullptr && takeFocus) t->setFocus(&view_);
  const bool shift = (mods & mod::kShift) != 0, ctrl = (mods & mod::kCtrl) != 0;
  Selection s;
  if (!shift && !ctrl) {
    s.tracks = {id};
  } else {
    // From where a Shift+click reaches: the track clicked last without Shift, else the first selected one.
    const doc::TrackId from = !shift || sel_.tracks.empty() ? id : trackSelected(trackAnchor_) ? trackAnchor_ : sel_.tracks.front();
    // In the order the tracks are listed. Those a folded group hides are not (the group stands for them), but for the group
    // one of the two is in: both have to be met, or the range would go on to the last track.
    const auto& views = ctx_.store().view().tracks;
    const auto holds = [&](const auto& self, const doc::Track& t) -> bool {  // one of the two, at any depth
      return std::any_of(t.children.begin(), t.children.end(), [&](const doc::TrackPtr& c) { return c->id == id || c->id == from || self(self, *c); });
    };
    const auto lists = [&](const doc::Track& t, bool shown) {
      const auto it = views.find(t.id);
      return (shown && (it == views.end() || !it->second.folded)) || holds(holds, t);
    };
    bool in = false;  // between the two
    const auto visit = [&](const auto& self, const doc::Track& t, bool shown) -> void {
      const bool end = t.id == id || t.id == from;
      const bool take = (shown && in) || end;
      if (end && id != from) in = !in;
      const bool had = trackSelected(t.id);
      if (shift ? take || (ctrl && had) : had != (t.id == id)) s.tracks.push_back(t.id);
      const bool open = !t.children.empty() && lists(t, shown);
      for (const doc::TrackPtr& c : t.children) self(self, *c, open);
    };
    const doc::Project& p = *ctx_.doc();
    for (const doc::TrackPtr& t : p.tracks) visit(visit, *t, true);
    for (const doc::TrackPtr& t : p.returns) visit(visit, *t, true);
    if (p.master) visit(visit, *p.master, true);
    // GR.11: they keep a time range (it now spans the tracks chosen), so one can be put on several tracks that are not
    // neighbours (the Groove chip then makes one region per track). A mere insert marker goes, as with a plain click:
    // what is selected are the tracks (tracksPicked).
    if (sel_.range && !s.tracks.empty()) {
      s.time = sel_.time;
      s.range = true;
    }
  }
  if (!shift) trackAnchor_ = id;
  const bool same = s.tracks == sel_.tracks;
  setSelection(std::move(s), false);
  if (same)
    for (EditSurface* surface : view_.surfaces().all()) surface->trackClicked();
}

bool Editor::tracksPicked() const noexcept {
  if (!tracksSelected()) return false;
  const doc::TrackPtr& master = ctx_.doc()->master;
  return sel_.tracks.size() > 1 || !master || sel_.tracks.front() != master->id;
}

void Editor::nudgeMarker(int32_t cells) {
  const Ticks from = sel_.insert ? *sel_.insert : sel_.time ? sel_.time->start : ctx_.startMarker();
  const Ticks t = std::max<Ticks>(0, drag::stepByCells(grid(), from, cells));
  Selection s;
  s.tracks = sel_.tracks;
  s.time = TickRange{t, t};
  setSelection(std::move(s), false);
  placeStart(t);  // BR22.H: play starts there, as after a click on the lane
  geo().revealTick(t);
}

// LK.1 (Live's Lock Envelopes; Project::lockEnvelopes): unlocked, every clip move / copy takes the automation of its
// range on its track along (MoveClipsOptions::moveAutomation).
static doc::ops::MoveClipsOptions followOptions(const doc::Project& p) {
  doc::ops::MoveClipsOptions o;
  o.moveAutomation = !p.lockEnvelopes;
  return o;
}

// T4.16b: the clips move by whole grid cells measured from the earliest one's start (as the piano roll nudges notes);
// moveClipsBy overwrites what lies at the destination, as a drag does.
bool Editor::nudgeClips(int32_t cells) {
  if (sel_.clips.empty() || cells == 0) return false;
  const doc::Project& p = *ctx_.doc();
  Ticks first = std::numeric_limits<Ticks>::max();
  for (const doc::ClipRef& r : sel_.clips)
    if (const doc::ClipSlot* c = findClip(p, r)) first = std::min(first, c->start());
  if (first == std::numeric_limits<Ticks>::max()) return false;
  const Ticks dt = std::max<Ticks>(0, drag::stepByCells(grid(), first, cells)) - first;
  if (dt == 0) return false;
  return apply(doc::ops::moveClipsBy(p, ctx_.store().ids(), sel_.clips, dt, followOptions(p)), "Move", true);
}

bool Editor::nudgeClipsFine(int32_t dir) {
  if (sel_.clips.empty() || dir == 0) return false;
  const doc::Project& p = *ctx_.doc();
  Ticks first = std::numeric_limits<Ticks>::max();
  for (const doc::ClipRef& r : sel_.clips)
    if (const doc::ClipSlot* c = findClip(p, r)) first = std::min(first, c->start());
  if (first == std::numeric_limits<Ticks>::max()) return false;
  const Ticks dt = std::max<Ticks>(dir * drag::kFineNudge, -first);
  if (dt == 0) return false;
  return apply(doc::ops::moveClipsBy(p, ctx_.store().ids(), sel_.clips, dt, followOptions(p)), "Move", true);
}

bool Editor::moveClipsRows(int32_t dir) {
  if (sel_.clips.empty() || dir == 0) return false;
  const doc::Project& p = *ctx_.doc();
  const auto rows = geo().rows();
  struct Item {
    doc::ClipRef ref;
    int32_t row;
    bool audio;
    Ticks start;
  };
  std::vector<Item> items;
  for (const doc::ClipRef& r : sel_.clips) {
    const doc::ClipSlot* c = findClip(p, r);
    const int32_t row = rowOf(r.track);
    if (c == nullptr || row < 0) return false;  // a clip of a hidden (folded) track: nothing moves
    items.push_back({r, row, c->audio != nullptr, c->start()});
  }
  const auto n = static_cast<int32_t>(rows.size());
  auto takes = [&](const Item& it, int32_t to) {
    if (to < 0 || to >= n) return false;
    const ArrangementRow& row = rows[static_cast<size_t>(to)];
    if (row.group || row.track == nullptr) return false;
    return it.audio ? row.track->kind == doc::TrackKind::Audio : row.track->kind == doc::TrackKind::Midi;
  };
  for (int32_t d = dir; std::abs(d) < n; d += dir) {
    bool ok = true, inside = false;
    for (const Item& it : items) {
      ok = ok && takes(it, it.row + d);
      inside = inside || (it.row + d >= 0 && it.row + d < n);
    }
    if (!inside) break;
    if (!ok) continue;
    std::vector<doc::ops::ClipMove> moves;
    moves.reserve(items.size());
    for (const Item& it : items) moves.push_back({it.ref, rows[static_cast<size_t>(it.row + d)].id, it.start});
    if (!apply(doc::ops::moveClips(p, ctx_.store().ids(), moves, followOptions(p)), "Move", true)) return false;
    geo().revealRow(std::clamp(items.front().row + d, 0, n - 1));
    return true;
  }
  ctx_.setStatus(dir < 0 ? "No track above takes the selected clips" : "No track below takes the selected clips");
  return false;
}

void Editor::markerTo(bool end) {
  Ticks t = 0;
  if (end) {
    doc::forEachTrack(*ctx_.doc(), [&](const doc::Track& tr, const doc::Track*) {
      if (!tr.clips.empty()) t = std::max(t, view_.model().clips(tr).maxEnd.back());
    });
  }
  Selection s;
  s.tracks = sel_.tracks;
  s.time = TickRange{t, t};
  setSelection(std::move(s), false);
  placeStart(t);  // BR22.H
  geo().revealTick(t);
}

// Shift+Left / Right (Live): the time selection's end one grid cell later / earlier (never before its start); from
// the insert marker it becomes a range. The selected tracks stay; the clips the range touches are selected.
void Editor::extendTime(int32_t cells) {
  const Ticks start = sel_.time ? sel_.time->start : std::max<Ticks>(0, ctx_.startMarker());
  const Ticks end = sel_.time ? sel_.time->end : start;
  const Ticks e = std::max(start, drag::stepByCells(grid(), end, cells));
  Selection s;
  s.tracks = sel_.tracks;
  s.time = TickRange{start, e};
  s.range = e > start;
  if (s.range) s.clips = clipsMeeting(0, static_cast<int32_t>(geo().rows().size()) - 1, true, start, e, {});
  setSelection(std::move(s), false);
  ctx_.startAtRange({start, e});  // (after a click on a clip's body the marker is at the click, the range at the clip's start)
  geo().revealTick(e);
}

bool Editor::deselect() {
  if (sel_.clips.empty() && !sel_.time) return false;
  Selection s;
  s.tracks = sel_.tracks;
  setSelection(std::move(s), false);
  return true;
}

std::vector<doc::ClipRef> Editor::clipsMeeting(int32_t r0, int32_t r1, bool selectedTracksOnly, Ticks s, Ticks e,
                                               std::vector<doc::ClipRef> clips) const {
  const auto rows = geo().rows();
  if (e > s)
    for (int32_t i = std::max(0, r0); i <= r1 && static_cast<size_t>(i) < rows.size(); ++i) {
      const ArrangementRow& row = rows[static_cast<size_t>(i)];
      if (row.group || row.track->clips.empty() || (selectedTracksOnly && !trackSelected(row.id))) continue;
      const ClipIndex& ix = view_.model().clips(*row.track);
      const auto [a, b] = ix.visible(s, e);
      for (size_t j = a; j < b; ++j)
        if (ix.start[j] < e && ix.end[j] > s)
          clips.push_back({row.id, row.track->clips[j].id});
    }
  // De-duplicated by id (a base may repeat clips the range covers).
  std::sort(clips.begin(), clips.end(), [](const doc::ClipRef& a, const doc::ClipRef& b) { return a.clip.value < b.clip.value; });
  clips.erase(std::unique(clips.begin(), clips.end(), [](const doc::ClipRef& a, const doc::ClipRef& b) { return a.clip == b.clip; }),
              clips.end());
  return clips;
}

// --- affordances (T4.16b) -------------------------------------------------------------------------------------

Cursor Editor::cursorAt(Vec2 p) const {
  if (drag_.kind != DragKind::None) {
    switch (drag_.kind) {
      case DragKind::Move: return Cursor::Move;
      case DragKind::Resize:
      case DragKind::Slide: return Cursor::ResizeEW;
      case DragKind::Fade: return drag_.curve ? Cursor::ResizeNS : Cursor::ResizeEW;
      case DragKind::Gain: return Cursor::ResizeNS;
      default: return Cursor::Arrow;  // a time selection
    }
  }
  const Hit h = hitTest(p);
  if (!h.clip) return Cursor::Arrow;  // empty lane space: a drag selects time
  if (frozenTrack(h.ref.track)) return Cursor::Arrow;  // FZ.3: nothing to drag on a frozen track's clip
  if (h.zone == 0) return Cursor::Move;
  if (h.zone == kZoneGain) return Cursor::ResizeNS;
  if (h.zone == kZoneFadeIn || h.zone == kZoneFadeOut) return Cursor::ResizeEW;
  return h.zone == 2 ? Cursor::Arrow : Cursor::ResizeEW;  // the body selects time (Live); the ends trim
}

void Editor::setHover(HoverPart h) {
  if (h == hover_) return;
  if (hover_.ref.clip.valid()) damageClip(hover_.ref);
  if (h.ref.clip.valid()) damageClip(h.ref);
  hover_ = h;
}

void Editor::damageClip(const doc::ClipRef& ref) {
  UiTree* tr = view_.tree();
  if (tr == nullptr) return;
  const doc::ClipSlot* c = findClip(*view_.shown(), ref);
  if (!c) return;
  for (EditSurface* s : view_.surfaces().all()) {
    if (!s->active()) continue;
    const int32_t row = s->rowOf(ref.track);
    if (row < 0) continue;
    IRect b = playedClipBox(*s, row, *c);
    if (c->audio && c->audio->crossfadeIn > 0) {  // the X reaches into the previous clip
      const auto xf = static_cast<int32_t>(std::ceil(static_cast<double>(c->audio->crossfadeIn) * s->axis(row).k));
      b = {b.x - xf, b.y, b.w + xf, b.h};
    }
    if (const IRect v = intersect(IRect{b.x - 1, b.y, b.w + 2, b.h}, s->viewport()); !v.empty()) tr->damage().add(v.toRect());
  }
}

void Editor::hoverAt(Vec2 p) {
  if (drag_.kind != DragKind::None) return;
  const Hit h = hitTest(p);
  HoverPart hp;
  if (h.clip && h.zone != 2 && !frozenTrack(h.ref.track)) {  // FZ.3: no grab highlight on a frozen track's clip
    hp.ref = h.ref;
    hp.zone = static_cast<int8_t>(h.zone);
  }
  setHover(hp);
}

void Editor::clearHover() { setHover({}); }

void Editor::stepTrack(int32_t rows) {
  const auto rs = geo().rows();
  if (rs.empty() || rows == 0) return;
  int32_t cur = sel_.tracks.empty() ? (rows > 0 ? -1 : static_cast<int32_t>(rs.size())) : rowOf(rows > 0 ? sel_.tracks.back() : sel_.tracks.front());
  const int32_t next = std::clamp(cur + rows, 0, static_cast<int32_t>(rs.size()) - 1);
  Selection s;
  s.tracks = {rs[static_cast<size_t>(next)].id};
  s.time = sel_.time;
  setSelection(std::move(s), false);
  geo().revealRow(next);
}

// --- pointer ------------------------------------------------------------------------------------------------

bool Editor::pointer(const PointerEvent& e) {
  if (e.type == PointerType::Down || (e.type == PointerType::Move && drag_.kind != DragKind::None)) gridRow_ = clampRow(e.pos.y);
  switch (e.type) {
    case PointerType::Down:
      if (e.button != PointerButton::Left && e.button != PointerButton::Right) return false;
      zoomPress_ = true;
      press(e);
      zoomPress_ = false;
      if (ctx_.sampleZooms()) dragStateChanged();
      return true;
    case PointerType::Move:
      if (drag_.kind == DragKind::None) return false;
      dragTo(e);
      return true;
    case PointerType::Up:
      if (e.button != PointerButton::Left) return true;
      release(e);
      if (ctx_.sampleZooms()) dragStateChanged();
      return true;
    default: return false;
  }
}

void Editor::press(const PointerEvent& e) {
  if (drag_.kind != DragKind::None) cancelDrag();
  if (UiTree* t = view_.tree()) t->setFocus(&geo().widget());
  clearHover();  // the gesture shows its own preview
  pressSel_ = sel_;
  pressStart_ = ctx_.startMarker();
  drag_ = {};
  drag_.surface = &view_.surfaces().current();  // TX.lane-edit: the gesture stays on this surface
  keepStretch();
  drag_.press = e.pos;
  const Hit h = hitTest(e.pos);
  drag_.pressRow = h.row;
  if (h.row >= 0) drag_.pressTick = geo().axis(h.row).tick(e.pos.x);
  const bool toggle = (e.mods & mod::kCtrl) != 0, add = (e.mods & mod::kShift) != 0;
  detailAt_.reset();
  // SX.6: the clip popup centres on where its clip was pressed (a time in the clip, so it follows the clip).
  if (h.clip) {
    if (h.clip->audio) ++zoomSerial_;
    zoomStale_ = true;  // (the clip pressed leads)
    popupPress_ = h.ref;
    if (!drag_.surface->magnifies()) popupSurface_ = drag_.surface;
    popupPressDt_ = geo().axis(h.row).tick(e.pos.x) - static_cast<double>(h.clip->start());
    if (h.clip->clip) detailAt_ = std::max<Ticks>(0, static_cast<Ticks>(std::llround(popupPressDt_)));
  }

  if (e.button == PointerButton::Right) {
    pointMenu(h, e.pos);
    (void)openContextMenu(e.pos);
    return;
  }

  // BR25.D (Live): Ctrl + Shift and a drag on the body slide what the clip plays under its bounds; a click toggles the clip in the
  // selection, as with Ctrl alone.
  if (h.clip && h.inBody && toggle && add) {
    drag_.kind = DragKind::Slide;
    drag_.pressed = h.ref;
    drag_.origin = h.clip->start();
    return;
  }

  // BR25.D: where a click on the clip puts the marker, whatever part of it is hit: the division nearest the pointer; on the
  // title strip (BR.AD) the clip's start. In the body at the press, on a handle or an edge at the release without a drag.
  std::optional<Ticks> click;
  if (h.clip && !toggle && !add)
    click = std::max<Ticks>(0, h.zone == 0 ? h.clip->start() : snapTick(tickAt(h.row, e.pos.x)));

  // T5.6: an audio clip's handles: a drag edits the fade / gain (double-click on the gain handle: 0 dB).
  if (h.clip && h.clip->audio && h.zone >= kZoneFadeIn && e.button == PointerButton::Left) {
    if (!selected(h.ref.clip)) setSelection(selectionOfClips({h.ref}), true);
    drag_.pressed = h.ref;
    drag_.collapseOnClick = click.has_value() && sel_.clips.size() > 1;
    drag_.clickTick = click;
    drag_.clickInserts = true;
    if (frozenTrack(h.ref.track)) {  // FZ.3: no fade / gain edit of a frozen track's clip
      ctx_.refuseFrozen(h.ref.track);
      clicked(drag_, e.mods);
      return;
    }
    if (h.zone == kZoneGain && e.clickCount >= 2) {
      (void)apply(doc::ops::setAudioClipGain(*ctx_.doc(), std::span<const doc::ClipRef>(&h.ref, 1), 0.0f), "Clip Gain", false);
      clicked(drag_, e.mods);
      return;
    }
    beginAudioDrag(h, e.mods);
    return;
  }

  if (h.clip) {
    // A double click opens the clip in the detail view (Live). BR25.D: it is a click all the same: it returned here before
    // the marker was put anywhere, so of several quick clicks only the first one moved it.
    const bool open = e.clickCount >= 2 && !toggle && !add;
    const bool was = selected(h.ref.clip);
    if (toggle) {
      toggleClip(h.ref);
      if (was) return;  // toggled off: no drag
    } else if (add) {
      if (!was) {
        // BR22.H: Shift EXTENDS the selection to the clip (Live; as on empty lane space): the clips between, on the rows
        // between, with it. The highlight spanned them all while only the two clicked were copied, moved or deleted.
        std::vector<doc::ClipRef> clips = sel_.clips;
        clips.insert(clips.begin(), h.ref);
        const Selection ends = selectionOfClips(clips);
        if (!sel_.clips.empty() && ends.time) {
          int32_t r0 = h.row, r1 = h.row;
          for (const doc::TrackId t : ends.tracks)
            if (const int32_t r = rowOf(t); r >= 0) r0 = std::min(r0, r), r1 = std::max(r1, r);
          const auto rows = geo().rows();
          for (int32_t r = r0; r <= r1 && r < static_cast<int32_t>(rows.size()); ++r) {
            const doc::TrackId id = rows[static_cast<size_t>(r)].id;
            const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), id);
            if (t == nullptr) continue;
            for (const doc::ClipSlot& c : t->clips)
              if (c.start() >= ends.time->start && c.end() <= ends.time->end) clips.push_back({id, c.id});
          }
        }
        setSelection(selectionOfClips(std::move(clips)), true);
        if (sel_.time) ctx_.startAtRange(*sel_.time);
      }
    } else if (h.zone == 2) {
      // The body: select the clip and put the insert marker (where Play starts) there; a drag makes a time selection
      // (Live). BR17.C (ticket 2026-12-17_18-33-33): the click leaves the CLIP'S SPAN as the time selection — the clip
      // is highlighted and Ctrl+L / Ctrl+D act on its length — as a click on its title strip does (before, the body
      // click left an empty time selection: no highlight, Ctrl+L disabled).
      Selection s = selectionOfClips({h.ref});
      const Ticks m = std::max<Ticks>(0, snapTick(tickAt(h.row, e.pos.x)));
      s.insert = m;  // where a paste / a split go (Selection::insert)
      setSelection(std::move(s), true);
      drag_.kind = DragKind::Range;
      drag_.origin = m;
      drag_.anchorRow = h.row;
      drag_.pressed = h.ref;
      // TL.4: the click is where Play starts, as on empty lane space (TL.1 missed it: a click into a MIDI clip left
      // Play behind at the old start marker).
      if (e.button == PointerButton::Left) placeStart(m);
      if (open && view_.onOpenClip) view_.onOpenClip();
      return;
    } else if (!was || open) {
      setSelection(selectionOfClips({h.ref}), true);
    } else {
      ctx_.setDetailClip(h.ref);
      drag_.collapseOnClick = sel_.clips.size() > 1;
    }
    if (h.zone == 2) return;  // Shift / Ctrl on a body: selection only
    drag_.pressed = h.ref;
    drag_.clickTick = click;  // TL.4: released without a move, the click places the start marker
    drag_.clickInserts = h.zone != 0;
    if (open) {
      clicked(drag_, e.mods);
      if (view_.onOpenClip) view_.onOpenClip();
      return;
    }
    beginClipDrag(h.zone == 0 ? DragKind::Move : DragKind::Resize, h);
    if (drag_.kind == DragKind::None) clicked(drag_, e.mods);  // a frozen track's clip: no drag, a click all the same
    return;
  }

  pressLane(e, h.row);
}

// GR.14 (groove mode): a press on a row's body that ignores the clip under it — the time-selection press of empty lane
// space (the clips' title strips keep their own gestures; the groove overlay decides which presses come here).
void Editor::pressTime(const PointerEvent& e) {
  if (drag_.kind != DragKind::None) cancelDrag();
  if (UiTree* t = view_.tree()) t->setFocus(&geo().widget());
  clearHover();
  pressSel_ = sel_;
  pressStart_ = ctx_.startMarker();
  drag_ = {};
  drag_.surface = &view_.surfaces().current();
  drag_.press = e.pos;
  drag_.pressRow = geo().rowAt(e.pos.y);
  if (drag_.pressRow >= 0) drag_.pressTick = geo().axis(drag_.pressRow).tick(e.pos.x);
  pressLane(e, drag_.pressRow);
}

void Editor::pointMenu(const Hit& h, Vec2 pos) {
  if (h.clip && selected(h.ref.clip) && !sel_.range) return;  // (a range selects the clips it cuts across too)
  if (h.row < 0) return setSelection({}, false);
  const Ticks at = tickAt(h.row, pos.x), t = std::max<Ticks>(0, snapTick(at));
  const doc::TrackId track = geo().rows()[static_cast<size_t>(h.row)].id;
  if (sel_.range && sel_.time && at >= sel_.time->start && at < sel_.time->end && trackSelected(track)) return;
  Selection s;
  if (h.clip) {
    s = selectionOfClips({h.ref});
    s.insert = t;
  } else {
    s.tracks = {track};
    s.time = TickRange{t, t};
  }
  setSelection(std::move(s), h.clip != nullptr);
}

// Empty lane space (or a group lane): the insert marker / the start of a time selection.
void Editor::pressLane(const PointerEvent& e, int32_t row) {
  const bool toggle = (e.mods & mod::kCtrl) != 0, add = (e.mods & mod::kShift) != 0;
  if (row < 0) {
    setSelection({}, false);
    return;
  }
  const Ticks t = std::max<Ticks>(0, snapTick(tickAt(row, e.pos.x)));
  drag_.kind = DragKind::Range;
  if (add && sel_.time) {
    // Shift+click extends the time selection to the click (and over the rows between).
    drag_.origin = t < sel_.time->start ? sel_.time->end : sel_.time->start;
    const int32_t first = sel_.tracks.empty() ? -1 : rowOf(sel_.tracks.front());
    drag_.anchorRow = first >= 0 ? first : row;
    drag_.moved = true;
    updateRange(e.pos);
    return;
  }
  drag_.origin = t;
  drag_.anchorRow = row;
  drag_.additive = toggle;
  if (toggle) drag_.base = sel_.clips;
  Selection s;
  s.tracks = {geo().rows()[static_cast<size_t>(row)].id};
  s.time = TickRange{t, t};
  setSelection(std::move(s), false);
  // TL.1 / TL.4 (SPEC §15 2026-11-08: "clicking the lane moves where play starts"): every surface (the arrangement's
  // lanes, the band lanes), stopped or playing.
  if (e.button == PointerButton::Left) placeStart(t);
}

void Editor::placeStart(Ticks t) {
  ctx_.placeStart(t);
}

void Editor::clicked(const Drag& d, Mods mods) {
  const std::optional<Ticks> at = d.clickTick;  // (d may be drag_)
  const bool alone = d.collapseOnClick && !d.moved && !(mods & (mod::kShift | mod::kCtrl));
  if (at && d.clickInserts) {
    Selection s = alone || sel_.range ? selectionOfClips({d.pressed}) : sel_;
    s.insert = at;
    setSelection(std::move(s), alone);
  } else if (alone) {
    setSelection(selectionOfClips({d.pressed}), true);
  }
  if (at) placeStart(*at);
}

void Editor::toggleClip(const doc::ClipRef& ref) {
  const bool was = selected(ref.clip);
  std::vector<doc::ClipRef> clips = sel_.clips;
  if (was) std::erase_if(clips, [&](const doc::ClipRef& r) { return r.clip == ref.clip; });
  else clips.insert(clips.begin(), ref);
  selectResult(selectionOfClips(std::move(clips)), !was);
}

bool Editor::frozenTrack(doc::TrackId id) const {
  const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), id);
  return t != nullptr && t->frozen;
}

void Editor::beginClipDrag(DragKind kind, const Hit& h) {
  // FZ.3: a frozen track's clips are not offered for a move or a trim (doc::apply refuses it anyway): the press
  // selects, the drag does nothing, the status line says why and offers Unfreeze.
  for (const doc::ClipRef& r : sel_.clips)
    if (frozenTrack(r.track)) {
      ctx_.refuseFrozen(r.track);
      drag_.kind = DragKind::None;
      return;
    }
  drag_.kind = kind;
  drag_.pressRow = h.row;
  drag_.edge = h.zone < 0 ? doc::ops::ClipEdge::Start : doc::ops::ClipEdge::End;
  drag_.origin = (kind == DragKind::Move || h.zone < 0) ? h.clip->start() : h.clip->end();
  const doc::Project& p = *ctx_.doc();
  Ticks minStart = std::numeric_limits<Ticks>::max(), maxEnd = 0, minLen = std::numeric_limits<Ticks>::max();
  Ticks trimLeft = std::numeric_limits<Ticks>::min(), trimRight = std::numeric_limits<Ticks>::max();
  drag_.clips.clear();
  drag_.clips.reserve(sel_.clips.size());
  for (const doc::ClipRef& r : sel_.clips) {
    const doc::Track* t = doc::findTrackPtr(p, r.track);
    const int32_t i = t ? doc::findClipIndex(*t, r.clip) : -1;
    if (i < 0) continue;
    const doc::ClipSlot& c = t->clips[static_cast<size_t>(i)];
    drag_.clips.push_back({r, c, rowOf(r.track)});
    minStart = std::min(minStart, c.start());
    maxEnd = std::max(maxEnd, c.end());
    minLen = std::min(minLen, c.length());
    if (c.audio && kind == DragKind::Resize) {  // T5.6: trimming stops at the file's ends
      Ticks lo = 0, hi = 0;
      audioTrimLimits(*c.audio, lo, hi);
      trimLeft = std::max(trimLeft, lo);
      trimRight = std::min(trimRight, hi);
    }
  }
  if (drag_.clips.empty()) {
    drag_.kind = DragKind::None;
    return;
  }
  drag_.rowIds.clear();
  for (const ArrangementRow& r : geo().rows()) drag_.rowIds.push_back(r.id);  // SW-A-21
  const Ticks far = doc::kMaxTicks / 2;
  if (kind == DragKind::Move) {
    drag_.minDt = -minStart;
    drag_.maxDt = std::max<Ticks>(0, far - maxEnd);
  } else if (drag_.edge == doc::ops::ClipEdge::Start) {
    drag_.minDt = std::min<Ticks>(0, std::max(-minStart, trimLeft));
    drag_.maxDt = minLen - 1;
  } else {
    drag_.minDt = 1 - minLen;
    drag_.maxDt = std::max<Ticks>(0, std::min(far - maxEnd, trimRight));
  }
}

// --- sliding the content (BR25.D) -------------------------------------------------------------------------------

bool Editor::beginSlide() {
  if (!selected(drag_.pressed.clip)) setSelection(selectionOfClips({drag_.pressed}), true);
  for (const doc::ClipRef& r : sel_.clips)
    if (frozenTrack(r.track)) {  // FZ.3
      ctx_.refuseFrozen(r.track);
      drag_ = {};
      return false;
    }
  const doc::Project& p = *ctx_.doc();
  // They stay in time with one another: together as far as each of them goes. A clip that plays all of its file has nothing
  // to slide in and holds none of the others.
  bool room = false;
  for (const doc::ClipRef& r : sel_.clips) {
    const doc::ClipSlot* c = findClip(p, r);
    if (c == nullptr) continue;
    drag_.clips.push_back({r, *c, rowOf(r.track)});
    const doc::ops::SlideRange s = doc::ops::clipSlideRange(p, r);
    if (s.lo == 0 && s.hi == 0) continue;
    drag_.minDt = room ? std::max(drag_.minDt, s.lo) : s.lo;
    drag_.maxDt = room ? std::min(drag_.maxDt, s.hi) : s.hi;
    room = true;
  }
  if (drag_.clips.empty()) {
    drag_ = {};
    return false;
  }
  if (!room) ctx_.setStatus(drag_.clips.size() == 1 ? "The clip plays all of its file: there is nothing to slide in" : "The clips play all of their files: there is nothing to slide in");
  std::sort(drag_.clips.begin(), drag_.clips.end(), [](const DragClip& a, const DragClip& b) { return a.ref.clip.value < b.ref.clip.value; });
  for (const ArrangementRow& r : geo().rows()) drag_.rowIds.push_back(r.id);
  return true;
}

void Editor::slide() {
  const doc::Project& p = *ctx_.doc();
  for (DragClip& c : drag_.clips) {
    const doc::ops::ClipSlid s = doc::ops::slidClip(p, c.ref, drag_.dt);
    c.slid = {c.clip.start(), c.clip.length(), s.contentStart, s.audio};
  }
  damageSlide();
}

void Editor::damageSlide() {
  if (drag_.clips.size() <= kMaxPreviewRects) {
    for (const DragClip& c : drag_.clips) damageClip(c.ref);  // (on every surface that shows it)
    return;
  }
  double t0 = 0, t1 = 0;
  if (spanOf(sel_, t0, t1)) damageRows(sel_, t0, t1, false);
}

ClipGeom Editor::geomOf(const doc::ClipSlot& c) const {
  if (drag_.kind == DragKind::Slide && drag_.dt != 0 && selected(c.id)) {
    const auto it = std::lower_bound(drag_.clips.begin(), drag_.clips.end(), c.id.value,
                                     [](const DragClip& a, uint32_t id) { return a.ref.clip.value < id; });
    if (it != drag_.clips.end() && it->ref.clip == c.id) return it->slid;
  }
  return {c.start(), c.length(), c.clip ? c.clip->contentStart : 0};
}

// Off: the window of source frames may grow until it meets the file's start or end (a reversed clip's left edge shows
// the window's end); RePitch without a loop: content ticks [0, file length); a looped RePitch clip extends through its
// loop (no limit).
void Editor::audioTrimLimits(const doc::AudioClip& c, Ticks& minStartDt, Ticks& maxEndDt) const {
  minStartDt = std::numeric_limits<Ticks>::min();
  maxEndDt = std::numeric_limits<Ticks>::max();
  const doc::Project& p = *ctx_.doc();
  const doc::SampleRef* sref = doc::findSample(p, c.sample);
  if (!sref) return;
  const auto frames = static_cast<double>(sref->frames);
  if (c.warp == doc::AudioWarp::Off) {
    const std::optional<doc::TrackPath> path = [&]() -> std::optional<doc::TrackPath> {
      for (const doc::ClipRef& r : sel_.clips)
        if (r.clip == c.id) return doc::findTrack(p, r.track);
      return std::nullopt;
    }();
    const double speed = sref->rate * (path ? doc::audioRateRatio(p, *path, c) : 1.0);
    if (!(speed > 0.0)) return;
    const double head = std::max(0.0, c.contentStartFrame) / speed;                       // seconds before the window
    const double tail = std::max(0.0, frames - c.contentStartFrame - c.seconds * speed) / speed;  // after it
    const double left = c.reverse ? tail : head, right = c.reverse ? head : tail;
    const TempoMap& tm = p.timeline->tempoMap;
    const double t0 = tm.ticksToSeconds(c.start), t1 = tm.ticksToSeconds(c.start + c.length);
    minStartDt = static_cast<Ticks>(std::ceil(tm.secondsToTicks(t0 - left) - 1e-6)) - c.start;
    maxEndDt = static_cast<Ticks>(std::floor(tm.secondsToTicks(t1 + right) + 1e-6)) - (c.start + c.length);
    return;
  }
  if (contentLooped(doc::contentLoop(c))) return;
  const double fpt = doc::framesPerContentTick(sref->rate, c.sourceBpm);
  if (!(fpt > 0.0)) return;
  const auto contentLen = static_cast<Ticks>(std::floor(frames / fpt));
  const Ticks before = std::max<Ticks>(0, c.contentStart), after = std::max<Ticks>(0, contentLen - (c.contentStart + c.length));
  minStartDt = -(c.reverse ? after : before);
  maxEndDt = c.reverse ? before : after;
}

// --- audio handles (T5.6) -------------------------------------------------------------------------------------

void Editor::beginAudioDrag(const Hit& h, Mods mods) {
  drag_.kind = h.zone == kZoneGain ? DragKind::Gain : DragKind::Fade;
  drag_.audio = h.clip->audio;
  drag_.gain.press(drag_.press, static_cast<double>(drag_.audio->gainDb));
  drag_.zone = h.zone;
  drag_.curve = (mods & mod::kAlt) != 0 && h.zone != kZoneGain;
  drag_.pressed = h.ref;
  drag_.pressRow = h.row;
  const char* label = h.zone == kZoneGain ? "Clip Gain" : "Clip Fade";
  if (const Status st = ctx_.store().beginGesture(label); !st) ctx_.setStatus(std::string(label) + ": " + st.error().message);  // SW-A-03
}

void Editor::audioDragTo(const PointerEvent& e) {
  const doc::AudioClip& c0 = *drag_.audio;
  const doc::Snapshot snap = ctx_.doc();  // held: the dispatches below replace the store's current snapshot
  const doc::Project& p = *snap;
  const doc::ClipRef ref = drag_.pressed;
  const doc::ClipSlot* now = findClip(p, ref);
  if (!now || !now->audio) return;
  const doc::AudioClip& c = *now->audio;
  const float scale = view_.tree() ? view_.tree()->scale() : 1.0f;
  if (drag_.kind == DragKind::Gain) {
    const double db = drag_.gain.move(e.pos, e.mods, 0.0, -0.2 / static_cast<double>(scale), static_cast<double>(doc::kMinClipGainDb),
                                      static_cast<double>(doc::kMaxClipGainDb));
    if (static_cast<float>(db) != c.gainDb) (void)apply(doc::ops::setAudioClipGain(p, std::span<const doc::ClipRef>(&ref, 1), static_cast<float>(db)), "Clip Gain", false);
    return;
  }
  const bool in = drag_.zone == kZoneFadeIn;
  if (drag_.curve) {  // Alt: the curve (up = slower start for a fade-in; as the automation curve law)
    const float dc = static_cast<float>(drag_.press.y - e.pos.y) * 0.01f / scale;
    doc::AudioFade fi = c.fadeIn, fo = c.fadeOut;
    if (in) fi.curve = std::clamp(c0.fadeIn.curve + dc, -1.0f, 1.0f);
    else fo.curve = std::clamp(c0.fadeOut.curve - dc, -1.0f, 1.0f);
    if (!(fi == c.fadeIn) || !(fo == c.fadeOut)) (void)apply(doc::ops::setAudioClipFades(p, ref, fi, fo), "Clip Fade", false);
    return;
  }
  const Ticks t = tickAt(drag_.pressRow, e.pos.x);
  const doc::Track* track = doc::findTrackPtr(p, ref.track);
  if (!track) return;
  if (in) {
    // The clip ending exactly at this one's start (the crossfade's partner).
    const bool leftNeighbour = std::any_of(track->clips.begin(), track->clips.end(),
                                           [&](const doc::ClipSlot& o) { return o.id != c.id && o.audio && o.end() == c.start; });
    if (c0.crossfadeIn > 0 || (t < c.start && leftNeighbour)) {
      const Ticks x = std::clamp<Ticks>(2 * std::abs(t - c.start), 0, 2 * c.length);
      if (x != c.crossfadeIn) {
        doc::ops::EditResult r = doc::ops::setAudioClipCrossfade(p, ref, leftNeighbour ? x : 0);
        if (r) (void)apply(r, "Clip Fade", false);
      }
      return;
    }
    doc::AudioFade fi = c.fadeIn;
    fi.length = std::clamp<Ticks>(t - c.start, 0, c.length);
    if (!(fi == c.fadeIn)) (void)apply(doc::ops::setAudioClipFades(p, ref, fi, c.fadeOut), "Clip Fade", false);
    return;
  }
  // Fade-out; past the end onto the clip starting there: that clip's crossfade.
  const doc::ClipSlot* right = nullptr;
  for (const doc::ClipSlot& o : track->clips)
    if (o.id != c.id && o.audio && o.start() == doc::clipEnd(c)) right = &o;
  const Ticks cEnd = doc::clipEnd(c);
  if (right && t > cEnd) {
    const doc::ClipRef rr{ref.track, right->id};
    const Ticks x = std::clamp<Ticks>(2 * (t - cEnd), 0, 2 * c.length);
    if (x != right->audio->crossfadeIn) (void)apply(doc::ops::setAudioClipCrossfade(p, rr, x), "Clip Fade", false);
    if (c.fadeOut.length != 0) {
      doc::AudioFade fo = c.fadeOut;
      fo.length = 0;
      (void)apply(doc::ops::setAudioClipFades(*ctx_.doc(), ref, c.fadeIn, fo), "Clip Fade", false);
    }
    return;
  }
  if (right && right->audio->crossfadeIn > 0 && c0.fadeOut.length == 0 && t <= cEnd)
    (void)apply(doc::ops::setAudioClipCrossfade(p, {ref.track, right->id}, 0), "Clip Fade", false);
  const doc::ClipSlot* cur = findClip(*ctx_.doc(), ref);
  if (!cur || !cur->audio) return;
  doc::AudioFade fo = cur->audio->fadeOut;
  fo.length = std::clamp<Ticks>(cur->audio->start + cur->audio->length - t, 0, cur->audio->length);
  if (!(fo == cur->audio->fadeOut)) (void)apply(doc::ops::setAudioClipFades(*ctx_.doc(), ref, cur->audio->fadeIn, fo), "Clip Fade", false);
}

uint8_t Editor::dragScrolls() const noexcept {
  if (!drag_.moved) return 0;
  switch (drag_.kind) {
    case DragKind::None: return 0;
    case DragKind::Move:
    case DragKind::Range: return kDragAll;
    case DragKind::Resize: return kDragX;
    case DragKind::Fade: return drag_.curve ? kDragFollows : kDragX;
    default: return kDragFollows;
  }
}

void Editor::dragTo(const PointerEvent& e) {
  const float scale = view_.tree() ? view_.tree()->scale() : 1.0f;
  if (!drag_.moved && !drag::beyondSlop(e.pos, drag_.press, scale)) return;  // shared click slop (M17)
  drag_.last = e.pos;
  const bool first = !drag_.moved;
  drag_.moved = true;
  // AU.6: the view may have scrolled or zoomed since the press: what was grabbed stays under the pointer.
  if (drag_.pressRow >= 0)
    if (const float x = geo().axis(drag_.pressRow).x(drag_.pressTick); std::fabs(x - drag_.press.x) > 0.01f) drag_.press.x = x;
  if (drag_.kind == DragKind::Fade || drag_.kind == DragKind::Gain) {
    const doc::Snapshot was = ctx_.doc();
    audioDragTo(e);
    drag_.changed = drag_.changed || ctx_.doc() != was;
    return;
  }
  if (drag_.kind == DragKind::Range) {
    updateRange(e.pos);
    return;
  }
  // T5.12: clips dragged out of the arrangement (onto the browser, or out of the window to Explorer) become a Clips
  // drag session: the move is abandoned and the tree routes the payload to drop targets from here on.
  if (drag_.kind == DragKind::Move && !geo().magnifies() && !geo().widget().rect().contains(e.pos) && dragClipsOut()) return;
  const TimeAxis ax = geo().axis(drag_.pressRow);
  const Ticks raw = static_cast<Ticks>(std::llround(ax.tick(e.pos.x) - ax.tick(drag_.press.x)));
  const Grid g = grid();
  // SW.7 (SW-A-12): Shift held = off the grid (read live: it can come and go during the drag). BR25.D: Shift is part of the
  // Slide gesture; there it is Alt, as in Live.
  const bool free = drag_.kind == DragKind::Slide ? (e.mods & mod::kAlt) != 0 : mod::snapFree(e.mods, e.pos.x - drag_.press.x, scale);
  const Ticks want = g.snapping() && !free ? g.snapDelta(drag_.origin, raw) : raw;
  if (drag_.kind == DragKind::Slide) {
    // Until it goes as far as a step it is a click whose hand slipped: the selection stays, and release() toggles the clip.
    if (!drag_.changed) {
      if (want == 0 || !beginSlide()) return;
      drag_.changed = true;
    }
    if (const Ticks to = std::clamp(want, drag_.minDt, drag_.maxDt); to != drag_.dt) {
      drag_.dt = to;
      slide();
    }
    return;
  }
  const Ticks dt = std::clamp(want, drag_.minDt, drag_.maxDt);
  int32_t drow = drag_.drow;
  bool copy = false;
  if (drag_.kind == DragKind::Move) {
    copy = (e.mods & mod::kAlt) != 0;
    const int32_t r = geo().rowAt(e.pos.y);
    if (r >= 0) {
      const auto rows = geo().rows();
      const int32_t cand = r - drag_.pressRow;
      const bool ok = std::all_of(drag_.clips.begin(), drag_.clips.end(), [&](const DragClip& c) {
        if (c.row < 0) return cand == 0;  // a clip of a hidden track only moves in time
        const int32_t to = c.row + cand;
        return to >= 0 && static_cast<size_t>(to) < rows.size() && !rows[static_cast<size_t>(to)].group;
      });
      if (ok) drow = cand;
    }
  }
  // The originals vanish (Move / Resize) or reappear (Copy toggled) and the time overlay hides: their columns.
  if (first || copy != drag_.copy) {
    double t0 = 0, t1 = 0;
    if (spanOf(sel_, t0, t1)) damageRows(sel_, t0, t1, false);
  }
  if (!first && dt == drag_.dt && drow == drag_.drow && copy == drag_.copy) return;
  drag_.changed = drag_.changed || dt != 0 || drow != 0;
  drag_.dt = dt;
  drag_.drow = drow;
  drag_.copy = copy;
  damageDragPreview();
}

void Editor::modsChanged(Mods m) {
  if ((drag_.kind != DragKind::Move && drag_.kind != DragKind::Slide) || !drag_.moved) return;
  ui::PointerEvent e;
  e.type = PointerType::Move;
  e.mods = m;
  e.pos = drag_.last;
  dragTo(e);
}

bool Editor::preview(const DragClip& c, int32_t& row, ClipGeom& g) const noexcept {
  if (c.row < 0 || !drag_.moved) return false;
  const doc::ClipSlot& slot = c.clip;
  row = c.row;
  g = {slot.start(), slot.length(), slot.clip ? slot.clip->contentStart : 0};
  if (drag_.kind == DragKind::Move) {
    row += drag_.drow;
    g.start += drag_.dt;
  } else if (drag_.kind == DragKind::Resize) {
    if (drag_.edge == doc::ops::ClipEdge::Start) {
      const Ticks end = slot.end();
      g.start = std::min(slot.start() + drag_.dt, end - 1);
      if (slot.clip) g.contentStart = contentStartAfter(*slot.clip, g.start);
      g.length = end - g.start;
    } else {
      g.length = std::max<Ticks>(1, slot.length() + drag_.dt);
    }
  } else {
    return false;
  }
  return row >= 0 && static_cast<size_t>(row) < geo().rows().size();
}

void Editor::damageDragPreview() {
  UiTree* tr = view_.tree();
  if (!tr) return;
  const IRect lv = geo().viewport();
  std::vector<IRect> now;
  now.reserve(std::min(drag_.clips.size(), kMaxPreviewRects));
  IRect box{};
  for (const DragClip& c : drag_.clips) {
    int32_t row = 0;
    ClipGeom g;
    if (!preview(c, row, g)) continue;
    IRect r = clipBox(row, g.start, g.start + g.length);
    r = {r.x - 1, r.y, r.w + 2, r.h};
    if (drag_.clips.size() > kMaxPreviewRects) {
      box = box.empty() ? r : IRect{std::min(box.x, r.x), std::min(box.y, r.y),
                                    std::max(box.right(), r.right()) - std::min(box.x, r.x),
                                    std::max(box.bottom(), r.bottom()) - std::min(box.y, r.y)};
    } else {
      now.push_back(r);
    }
  }
  if (!box.empty()) now.push_back(box);
  for (const IRect& r : drag_.damage)
    if (const IRect v = intersect(r, lv); !v.empty()) tr->damage().add(v.toRect());
  for (const IRect& r : now)
    if (const IRect v = intersect(r, lv); !v.empty()) tr->damage().add(v.toRect());
  drag_.damage = std::move(now);
  if (geo().magnifies()) damageRows(sel_, 0, 0, true);  // ZW.7: the lanes it magnifies draw them too
}

void Editor::updateRange(Vec2 p) {
  const auto rows = geo().rows();
  if (rows.empty()) return;
  const int32_t r = clampRow(p.y);
  const Ticks t = std::max<Ticks>(0, snapTick(tickAt(r, p.x)));
  const Ticks s = std::min(drag_.origin, t), e = std::max(drag_.origin, t);
  const int32_t anchor = std::clamp(drag_.anchorRow, 0, static_cast<int32_t>(rows.size() - 1));
  const int32_t r0 = std::min(anchor, r), r1 = std::max(anchor, r);
  Selection sel;
  sel.time = TickRange{s, e};
  sel.range = e > s;
  for (int32_t i = r0; i <= r1; ++i) sel.tracks.push_back(rows[static_cast<size_t>(i)].id);
  sel.clips = clipsMeeting(r0, r1, false, s, e, drag_.additive ? drag_.base : std::vector<doc::ClipRef>{});
  // BR25.D: no further than the division of the press (a click whose hand slipped): still the click on the clip.
  if (!sel.range && r0 == r1 && drag_.pressed.clip.valid()) {
    sel = selectionOfClips({drag_.pressed});
    sel.insert = drag_.origin;
  }
  if (drag_.additive)
    for (const doc::ClipRef& c : drag_.base)
      if (std::find(sel.tracks.begin(), sel.tracks.end(), c.track) == sel.tracks.end()) sel.tracks.push_back(c.track);
  const bool sameClips = std::equal(sel.clips.begin(), sel.clips.end(), sel_.clips.begin(), sel_.clips.end(),
                                    [](const doc::ClipRef& a, const doc::ClipRef& b) { return a.clip == b.clip && a.track == b.track; });
  if (sameClips && sel.tracks == sel_.tracks && sel.time == sel_.time && sel.range == sel_.range && sel.insert == sel_.insert) return;
  setSelection(std::move(sel), false);
}

void Editor::release(const PointerEvent& e) {
  if (drag_.kind == DragKind::None) return;
  if (drag_.kind == DragKind::Fade || drag_.kind == DragKind::Gain) {
    const Drag d = std::move(drag_);
    drag_ = {};
    if (ctx_.store().inGesture()) (void)ctx_.store().commitGesture();
    if (!d.changed) clicked(d, e.mods);
    return;
  }
  if (drag_.kind == DragKind::Slide) {
    if (drag_.changed) return commitDrag();
    const doc::ClipRef ref = drag_.pressed;  // a click
    drag_ = {};
    toggleClip(ref);
    return;
  }
  // BR25.D: a press on an edge or a title that slipped past the click slop and moved nothing is a click too.
  if (!drag_.moved || (drag_.kind != DragKind::Range && !drag_.changed)) {
    const Drag d = drag_;
    cancelDrag();
    clicked(d, e.mods);
    // BR23.A: a click on the clip the clip view shows: centred on the click.
    if (const std::optional<Ticks> at = std::exchange(detailAt_, std::nullopt);
        at && ctx_.detailClip().clip == popupPress_.clip && ctx_.detailClip().track == popupPress_.track)
      ctx_.setDetailClip(popupPress_, at);
    return;
  }
  if (drag_.kind == DragKind::Range) {
    drag_ = {};
    if (sel_.range && sel_.time) ctx_.startAtRange(*sel_.time);  // (the press put the marker at the anchor)
    return;
  }
  commitDrag();
}

bool Editor::dragClipsOut() {
  UiTree* tr = view_.tree();
  if (tr == nullptr || drag_.clips.empty()) return false;
  DragPayload p;
  p.kind = ui::DragKind::Clips;
  for (const DragClip& c : drag_.clips) p.ids.push_back(packClipRef(c.ref));
  p.label = drag_.clips.size() == 1 ? (drag_.clips[0].clip.name().empty() ? std::string("Clip") : drag_.clips[0].clip.name())
                                    : std::to_string(drag_.clips.size()) + " clips";
  cancelDrag();
  return tr->beginDrag(std::move(p));
}

void Editor::cancelDrag() {
  if (drag_.kind == DragKind::None) return;
  if (drag_.kind == DragKind::Fade || drag_.kind == DragKind::Gain) {  // Esc: back to where the gesture began
    drag_ = {};
    if (ctx_.store().inGesture()) (void)ctx_.store().cancelGesture();
    return;
  }
  if (drag_.kind == DragKind::Slide) {
    if (drag_.dt != 0) damageSlide();
    drag_ = {};
    return;
  }
  const bool clipDrag = drag_.moved && drag_.kind != DragKind::Range;
  std::vector<IRect> rects = std::move(drag_.damage);
  const IRect lv = geo().viewport();  // the drag's surface
  if (geo().magnifies()) damageRows(sel_, 0, 0, true);
  drag_ = {};
  if (!clipDrag) return;
  if (UiTree* tr = view_.tree()) {
    for (const IRect& r : rects)
      if (const IRect v = intersect(r, lv); !v.empty()) tr->damage().add(v.toRect());
  }
  double t0 = 0, t1 = 0;
  if (spanOf(sel_, t0, t1)) damageRows(sel_, t0, t1, false);  // the originals and the time overlay come back
}

void Editor::abortDrag() {
  const bool range = drag_.kind == DragKind::Range;
  cancelDrag();
  if (!range) return;
  setSelection(pressSel_, false);
  if (ctx_.startMarker() != pressStart_) placeStart(pressStart_);  // SW-A-22: the press's marker move goes too
}

doc::ops::EditResult Editor::dragEdit(const Drag& d, doc::IdSource& ids) const {
  const doc::Project& p = *ctx_.doc();
  const auto rows = (d.surface ? *d.surface : geo()).rows();
  if (d.kind == DragKind::Move) {
    std::vector<doc::ops::ClipMove> moves;
    moves.reserve(d.clips.size());
    for (const DragClip& c : d.clips) {
      doc::ops::ClipMove m;
      m.clip = c.ref;
      m.start = c.clip.start() + d.dt;
      if (d.drow != 0 && c.row >= 0) m.toTrack = rows[static_cast<size_t>(c.row + d.drow)].id;
      moves.push_back(m);
    }
    doc::ops::MoveClipsOptions o = followOptions(p);  // LK.1: the envelopes follow unless locked
    o.copy = d.copy;
    return doc::ops::moveClips(p, ids, moves, o);
  }
  std::vector<doc::ClipRef> refs;
  refs.reserve(d.clips.size());
  for (const DragClip& c : d.clips) refs.push_back(c.ref);
  if (d.kind == DragKind::Resize) return doc::ops::resizeClips(p, ids, refs, d.edge, d.dt);
  return doc::ops::slideClipContents(p, refs, d.dt);
}

std::optional<Editor::DragResult> Editor::dragResult() const {
  const DragKind kind = dragKind();
  if ((kind != DragKind::Move && kind != DragKind::Resize && kind != DragKind::Slide) || (drag_.dt == 0 && drag_.drow == 0)) return std::nullopt;
  doc::IdSource ids = ctx_.store().ids();  // (a copy: the release hands out the same ones)
  const doc::ops::EditResult e = dragEdit(drag_, ids);
  if (!e || e->empty()) return std::nullopt;
  doc::ChangeSet scratch;
  Result<doc::Snapshot> r = doc::apply(ctx_.doc(), e->command, scratch);
  if (!r) return std::nullopt;
  return DragResult{std::move(*r), e->clips};
}

void Editor::commitDrag() {
  const Drag d = drag_;
  cancelDrag();  // the preview goes; the document change (if any) repaints the lanes
  if (d.dt == 0 && d.drow == 0) return;  // also for a copy: a copy onto itself would overwrite the original
  const char* const what = d.kind == DragKind::Resize ? "Resize" : d.kind == DragKind::Slide ? "Slide" : d.copy ? "Copy" : "Move";
  (void)apply(dragEdit(d, ctx_.store().ids()), what, d.kind != DragKind::Slide);
}

// --- edits --------------------------------------------------------------------------------------------------

bool Editor::dispatch(doc::Batch batch, std::string_view what) {
  if (batch.commands.empty()) return false;
  if (Status s = ctx_.store().dispatch(doc::Command(std::move(batch))); !s) {
    ctx_.setStatus(std::string(what) + ": " + s.error().message);
    return false;
  }
  return true;
}

bool Editor::apply(const doc::ops::EditResult& e, std::string_view what, bool adoptClips) {
  if (!e) {
    ctx_.setStatus(std::string(what) + ": " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  const bool was = std::exchange(zoomPress_, zoomPress_ || adoptClips);  // ZW.7: the window follows once, with the clips made selected
  const Status s = ctx_.store().dispatch(e->command);
  zoomPress_ = was;
  if (!s) {
    ctx_.setStatus(std::string(what) + ": " + s.error().message);
    return false;
  }
  if (adoptClips) selectResult(keepMade(selectionOfClips(e->clips)), true);
  return true;
}

bool Editor::needRange(std::string_view what) const {
  if (sel_.time && sel_.time->end > sel_.time->start) return true;
  ctx_.setStatus(std::string(what) + ": select a time range first");
  return false;
}

std::vector<doc::TrackId> Editor::midiTracks() const {
  std::vector<doc::TrackId> out;
  const doc::Project& p = *ctx_.doc();
  for (doc::TrackId id : sel_.tracks)
    if (const doc::Track* t = doc::findTrackPtr(p, id)) collectMidi(*t, out);
  return out;
}

std::vector<doc::TrackId> Editor::clipTracks() const {
  std::vector<doc::TrackId> out;
  const doc::Project& p = *ctx_.doc();
  for (doc::TrackId id : sel_.tracks)
    if (const doc::Track* t = doc::findTrackPtr(p, id)) collectMidi(*t, out, true);
  return out;
}

std::vector<doc::TrackId> Editor::rowClipTracks() const {
  std::vector<doc::TrackId> out;
  for (const ArrangementRow& r : geo().rows())
    if (!r.group || r.folded) collectMidi(*r.track, out, true);
  return out;
}

int32_t Editor::firstClipTrack(const std::vector<doc::TrackId>& list) const {
  const auto rows = geo().rows();
  int32_t first = -1;
  for (const doc::TrackId t : sel_.tracks) {
    auto it = std::find(list.begin(), list.end(), t);
    for (size_t i = static_cast<size_t>(std::max(0, rowOf(t))); it == list.end() && rowOf(t) >= 0 && i < rows.size(); ++i) {
      std::vector<doc::TrackId> in;
      collectMidi(*rows[i].track, in, true);
      if (!in.empty()) it = std::find(list.begin(), list.end(), in.front());
    }
    if (it == list.end()) continue;
    const auto at = static_cast<int32_t>(it - list.begin());
    first = first < 0 ? at : std::min(first, at);
  }
  return first;
}

bool Editor::deleteSelection() {
  doc::IdSource& ids = ctx_.store().ids();
  if (sel_.range && sel_.time && sel_.time->end > sel_.time->start) {
    Chain ch(ctx_.doc(), "Delete");
    for (doc::TrackId t : clipTracks()) carve(ch, ids, t, sel_.time->start, sel_.time->end);
    if (!ch.error.empty()) {
      ctx_.setStatus("Delete: " + ch.error);
      return false;
    }
    if (!dispatch(std::move(ch.batch), "Delete")) return false;
    Selection s = sel_;
    s.clips.clear();
    setSelection(std::move(s), false);
    return true;
  }
  if (tracksPicked()) return deleteTracks();  // T3.10
  if (sel_.clips.empty()) return false;
  if (!apply(doc::ops::deleteClips(*ctx_.doc(), sel_.clips), "Delete", false)) return false;
  Selection s;
  s.tracks = sel_.tracks;
  if (sel_.time) s.time = TickRange{sel_.time->start, sel_.time->start};
  setSelection(std::move(s), false);
  return true;
}

// Whole selected clips, or (a range) the parts of the selected tracks' clips inside it, cut on a scratch snapshot.
// Offsets count the clip tracks (rowClipTracks) from the first selected one, even if it has no clip there: pasted where they
// were cut, the clips lie on their own tracks again.
bool Editor::fillClipboard(Clipboard& out) const {
  out = {};
  out.document = ctx_.store().serial();
  const std::vector<doc::TrackId> list = rowClipTracks();
  auto trackIndex = [&](doc::TrackId id) -> int32_t {
    const auto it = std::find(list.begin(), list.end(), id);
    return it == list.end() ? -1 : static_cast<int32_t>(it - list.begin());
  };
  struct Src {
    int32_t index;
    doc::ClipSlot clip;
    doc::TrackId track;  // LK.1: where it was copied from
  };
  std::vector<Src> src;
  Ticks origin = 0;
  if (sel_.range && sel_.time && sel_.time->end > sel_.time->start) {
    const Ticks s = sel_.time->start, e = sel_.time->end;
    Chain ch(ctx_.doc(), "Copy");
    const std::vector<doc::TrackId> tracks = clipTracks();
    const std::vector<doc::ClipRef> inside = cutToRange(ch, ctx_.store().ids(), tracks, s, e);
    if (!ch.error.empty()) return false;
    for (const doc::ClipRef& r : inside)
      if (const int32_t mi = trackIndex(r.track); mi >= 0)
        if (const doc::ClipSlot* c = findClip(*ch.snap, r)) src.push_back({mi, *c, r.track});
    origin = s;
    out.length = e - s;
  } else {
    if (sel_.clips.empty()) return false;
    const doc::Project& p = *ctx_.doc();
    Ticks lo = std::numeric_limits<Ticks>::max(), hi = std::numeric_limits<Ticks>::min();
    for (const doc::ClipRef& r : sel_.clips) {
      const doc::Track* t = doc::findTrackPtr(p, r.track);
      const int32_t i = t ? doc::findClipIndex(*t, r.clip) : -1;
      const int32_t mi = trackIndex(r.track);
      if (i < 0 || mi < 0) continue;
      const doc::ClipSlot& c = t->clips[static_cast<size_t>(i)];
      src.push_back({mi, c, r.track});
      lo = std::min(lo, c.start());
      hi = std::max(hi, c.end());
    }
    if (src.empty()) return false;
    origin = lo;
    out.length = hi - lo;
  }
  int32_t first = std::max(0, firstClipTrack(list));
  for (const Src& x : src) first = std::min(first, x.index);
  for (Src& x : src) x.index -= first;
  for (const Src& x : src) {
    doc::ClipSlot c = x.clip;
    const Ticks from = c.start();
    if (c.audio) {  // the start relative to the origin; pasting re-derives a warp-Off clip's length at its new start
      auto a = std::make_shared<doc::AudioClip>(*c.audio);
      a->start -= origin;
      c.audio = std::move(a);
    } else {
      auto n = std::make_shared<doc::NoteClip>(doc::withNotes(*c.clip, c.clip->notes));
      n->start -= origin;
      c.clip = std::move(n);
    }
    out.clips.push_back({static_cast<uint32_t>(x.index), std::move(c), x.track, from});
  }
  return !out.clips.empty() || out.length > 0;
}

bool Editor::copySelection() {
  if (tracksPicked()) return copyTracks();  // BR25.B
  Clipboard cb;
  if (!fillClipboard(cb) || cb.clips.empty()) {
    ctx_.setStatus("No clips in the selection: nothing was copied");
    return false;
  }
  ctx_.setClipClipboard(std::move(cb));
  return true;
}

bool Editor::cutSelection() {
  if (!copySelection()) return false;
  return deleteSelection();
}

// Pastes `cb` at `at`, its first track on number `firstTrack` of rowClipTracks (those beyond the last are dropped); what lies
// under the pasted clips is overwritten. Selects the pasted clips over [at, at + length).
bool Editor::pasteAt(const Clipboard& cb, Ticks at, int32_t firstTrack, std::string_view what, bool selectRange) {
  const std::vector<doc::TrackId> list = rowClipTracks();
  const bool here = cb.document == ctx_.store().serial();
  doc::IdSource& ids = ctx_.store().ids();
  Chain ch(ctx_.doc(), std::string(what));
  std::vector<doc::ClipRef> made;
  std::vector<std::pair<const ClipboardEntry*, doc::TrackId>> go;
  for (const ClipboardEntry& e : cb.clips) {
    const size_t mi = static_cast<size_t>(firstTrack) + e.rowOffset;
    if (firstTrack < 0 || mi >= list.size()) continue;
    const doc::Track* to = doc::findTrackPtr(*ctx_.doc(), list[mi]);
    // T5.6: a clip goes only onto a track of its kind (note clips: MIDI, audio clips: audio).
    if (to != nullptr && (e.clip.audio != nullptr) == (to->kind == doc::TrackKind::Audio)) go.emplace_back(&e, to->id);
  }
  const size_t dropped = cb.clips.size() - go.size();
  // TB.10: the samples those play, as this project's own.
  std::vector<doc::CarriedSample> play;
  for (const doc::CarriedSample& s : cb.samples)
    if (std::any_of(go.begin(), go.end(), [&](const auto& g) { return g.first->clip.audio && g.first->clip.audio->sample == s.ref.id; })) play.push_back(s);
  std::vector<std::string> placed;
  const Result<doc::AdoptedSamples> samples = ctx_.sampleEntries(play, cb.document, placed);
  if (!samples) {
    ViewContext::dropPlaced(placed);
    ctx_.setStatus(std::string(what) + ": " + samples.error().message);
    return false;
  }
  for (const doc::SampleRef& r : samples->added) (void)ch.run(doc::AddSample{r});
  size_t tunings = 0;  // added
  std::unordered_set<uint32_t> covered;  // clips of a folded group that lie under a pasted one
  for (const auto& [entry, track] : go) {
    const ClipboardEntry& e = *entry;
    const Ticks start = at + e.clip.start();
    doc::ClipSlot c = cloneFresh(e.clip, ids, start, *ch.snap->timeline);
    if (rowOf(track) < 0)
      for (const doc::ClipSlot& there : doc::findTrackPtr(*ctx_.doc(), track)->clips)
        if (overlaps(there, start, start + c.length())) covered.insert(there.id.value);
    if (!here) {
      // It sounds as it did: a tuning of its own stays one, the track's is written down only where this track has another.
      doc::TuningAssignment in = doc::TuningAssignment::inherit();
      const std::optional<doc::TrackPath> path = doc::findTrack(*ch.snap, track);
      const bool own = (e.clip.audio ? e.clip.audio->tuning : e.clip.clip->tuning).mode == doc::TuningMode::Main;
      const doc::TuningId plays = !own && path ? doc::effectiveTuningRef(*ch.snap, *path).main : doc::TuningId{};
      if (e.tuning && !doc::playsAs(*ch.snap, plays, *e.tuning, e.tuningCurves)) {
        const doc::AdoptedTuning t = doc::adoptTuning(*ch.snap, ids, *e.tuning, e.tuningCurves);
        if (t.added && !ch.run(doc::AddTuning{*t.added})) break;
        if (t.added)
          for (const doc::Command& curve : doc::curvesAgain(ids, e.tuningCurves, t.id.value, track)) (void)ch.run(curve);  // (an error stops the paste below)
        tunings += t.added ? 1 : 0;
        in = doc::TuningAssignment::mainTuning(t.id);
      }
      if (c.audio) {
        auto a = std::make_shared<doc::AudioClip>(*c.audio);
        a->tuning = in;
        for (const auto& [there, now] : samples->ids)
          if (there == e.clip.audio->sample.value) a->sample = doc::SampleId{now};
        c.audio = std::move(a);
      } else {
        auto n = std::make_shared<doc::NoteClip>(*c.clip);
        n->tuning = in;
        c.clip = std::move(n);
      }
    }
    if (!carve(ch, ids, track, start, start + c.length())) break;
    const doc::ClipRef ref{track, c.id};
    if (!ch.run(doc::AddClip{track, c.clip, c.audio})) break;
    made.push_back(ref);
    // LK.1: on the track it was copied from, the clip brings the envelopes of its source range (unless locked).
    if (here && !ch.snap->lockEnvelopes && e.track == track && e.from != start) {
      const doc::ops::AutomationCopy one[1] = {{e.from, start, c.length()}};
      const doc::ops::EditResult a = doc::ops::copyTrackAutomation(*ch.snap, ids, track, one);
      if (!a) {
        ch.error = a.error().message;
        break;
      }
      if (!a->empty() && !ch.run(a->command)) break;
    }
  }
  if (!ch.error.empty()) {
    ViewContext::dropPlaced(placed);
    ctx_.setStatus(std::string(what) + ": " + ch.error);
    return false;
  }
  std::string note = dropped ? std::to_string(dropped) + " clip(s) had no track of their kind to go to" : std::string();
  const auto added = [&](size_t n, const char* thing) {
    if (n > 0) note += (note.empty() ? "" : "; ") + std::to_string(n) + " " + thing + (n == 1 ? "" : "s") + " added to the project";
  };
  if (!here) added(samples->added.size(), "sample"), added(tunings, "tuning");
  if (const auto n = std::count_if(go.begin(), go.end(), [&](const auto& g) { return rowOf(g.second) < 0; }); n > 0)
    note += (note.empty() ? "" : "; ") + std::to_string(n) + (n == 1 ? " clip" : " clips") + " in a folded group";
  if (const size_t n = covered.size(); n > 0) note += ", over " + std::to_string(n) + (n == 1 ? " clip" : " clips") + " that lay there";
  if (!note.empty()) ctx_.setStatus(std::string(what) + ": " + note);
  const bool was = std::exchange(zoomPress_, true);  // ZW.7 (as in apply)
  const bool done = dispatch(std::move(ch.batch), what);
  zoomPress_ = was;
  if (!done) {
    ViewContext::dropPlaced(placed);
    return false;
  }
  Selection s = selectionOfClips(made);
  // The first track pasted from stays selected without a clip of its own: the next paste starts there too.
  if (const doc::TrackId top = !made.empty() ? list[static_cast<size_t>(firstTrack)] : doc::TrackId{};
      top.valid() && std::find(s.tracks.begin(), s.tracks.end(), top) == s.tracks.end())
    s.tracks.insert(s.tracks.begin(), top);
  s.time = TickRange{at, at + cb.length};
  if (selectRange) {  // a duplicated time selection: the same tracks, the range after it
    s.range = cb.length > 0;
    s.tracks = sel_.tracks;
    selectResult(keepMade(std::move(s)), true);
    return true;
  }
  setSelection(keepMade(std::move(s)), true);
  return true;
}

bool Editor::paste() {
  if (!hasClipboard()) return false;
  if (!ctx_.clipboards().tracks.set.empty()) return pasteTracks();  // BR25.B: copied last
  if (!sel_.time || sel_.tracks.empty()) {
    ctx_.setStatus("Paste: click a track to choose where");
    return false;
  }
  const int32_t first = firstClipTrack(rowClipTracks());
  if (first < 0) {
    ctx_.setStatus("Paste: no clip track there");
    return false;
  }
  // Pasting again right after a paste goes after it (the pasted clips are still selected), like the clip view.
  const Ticks at = (lastPaste_ && sel_.time == lastPaste_ && !sel_.range) ? sel_.time->end
                   : sel_.insert && !sel_.range                              ? *sel_.insert  // BR17.C: the click in the clip
                                                                             : sel_.time->start;
  if (!pasteAt(ctx_.clipboards().clips, at, first, "Paste", false)) return false;
  lastPaste_ = sel_.time;
  return true;
}

bool Editor::duplicateSelection() {
  if (tracksPicked()) return duplicateTracks();  // BR25.B
  if (sel_.range && sel_.time && sel_.time->end > sel_.time->start) {
    // A time selection: its material on the selected tracks goes right after it, and the selection follows.
    Clipboard cb;
    if (!fillClipboard(cb)) return false;
    const int32_t first = firstClipTrack(rowClipTracks());
    const Ticks start = sel_.time->start, end = sel_.time->end;
    // BR17.B: one undo step for the clips and — envelopes unlocked — the WHOLE range's automation on the selected
    // tracks (also where no clip lies: Live duplicates the time selection, not the clips in it).
    std::vector<doc::TrackId> lanes = sel_.tracks;
    for (doc::TrackId t : clipTracks())
      if (std::find(lanes.begin(), lanes.end(), t) == lanes.end()) lanes.push_back(t);
    doc::DocumentStore& st = ctx_.store();
    const bool own = !st.inGesture() && st.beginGesture("Duplicate").ok();
    bool any = false;
    if (cb.clips.empty()) {
      Selection s = sel_;
      s.time = TickRange{end, end + cb.length};
      s.clips.clear();
      selectResult(std::move(s), false);
    } else {
      any = pasteAt(cb, end, first, "Duplicate", true);
    }
    if (!ctx_.doc()->lockEnvelopes) {
      const doc::ops::AutomationCopy one[1] = {{start, end, end - start}};
      for (doc::TrackId t : lanes) {
        const doc::ops::EditResult a = doc::ops::copyTrackAutomation(*ctx_.doc(), st.ids(), t, one);
        if (a && !a->empty() && st.dispatch(a->command).ok()) any = true;
      }
    }
    if (own) {
      if (any) (void)st.commitGesture();
      else (void)st.cancelGesture();
    }
    return any;
  }
  if (sel_.clips.empty()) return false;
  return apply(doc::ops::duplicateClips(*ctx_.doc(), ctx_.store().ids(), sel_.clips, !ctx_.doc()->lockEnvelopes), "Duplicate", true);
}

void Editor::pickTime(const doc::ClipRef& ref, std::optional<TickRange> r, std::optional<TickRange> group) {
  if (drag_.kind != DragKind::None) return;
  std::vector<doc::ClipRef> clips;
  if (ref.clip.valid()) {
    if (findClip(*ctx_.doc(), ref) == nullptr) return;
    clips.push_back(ref);
  } else if (const doc::Track* t = group ? doc::findTrackPtr(*ctx_.doc(), ref.track) : nullptr) {
    for (const doc::ClipSlot& c : t->clips)
      if (c.isAudio() && c.start() < group->end && c.end() > group->start) clips.push_back({ref.track, c.id});
  }
  Selection s = selectionOfClips(std::move(clips));
  if (r && r->end > r->start) {
    s.time = *r;
    s.range = true;
  } else if (r) {
    s.insert = r->start;
  }
  nextGroup_ = group;  // (setSelection syncs the window)
  keptTrack_ = ref.track;
  setSelection(std::move(s), false);
  if (r) ctx_.startAtRange(*r);
}

bool Editor::splitSelection() {
  const auto nothing = [this] {
    ctx_.setStatus("Split: click in a clip or select a time range");
    return false;
  };
  if (!sel_.time) return nothing();
  std::vector<Ticks> at;
  // The clicked place first: a click in a clip's body (BR17.C) or on a groove in groove mode (BR23.A) selects a span
  // around the marker, but the cut goes where the click was. A range drag has no marker: cut at its edges.
  if (sel_.insert) at = {*sel_.insert};
  else if (sel_.range && sel_.time->end > sel_.time->start) at = {sel_.time->start, sel_.time->end};
  else if (sel_.time->end == sel_.time->start) at = {sel_.time->start};
  else return nothing();  // whole clips selected: nothing to cut at (Live)
  const doc::Project& p = *ctx_.doc();
  std::vector<doc::ClipRef> clips;
  for (doc::TrackId id : clipTracks())
    if (const doc::Track* t = doc::findTrackPtr(p, id))
      for (const doc::ClipSlot& c : t->clips)
        if (std::any_of(at.begin(), at.end(), [&](Ticks x) { return c.start() < x && c.end() > x; }))
          clips.push_back({id, c.id});
  if (clips.empty()) return nothing();
  const doc::ops::EditResult e = doc::ops::splitClips(p, ctx_.store().ids(), clips, at);
  if (!apply(e, "Split", false)) return false;
  if (sel_.insert && !sel_.range) {
    // ZW.4: cut at a click in a clip: the piece after the cut is selected, so the clip's editor and the next edit have a
    // clip (nothing was: the sample window closed at every cut).
    std::vector<doc::ClipRef> after;
    for (const doc::ClipRef& r : e->clips)
      if (const doc::ClipSlot* c = findClip(*ctx_.doc(), r); c && c->start() == at.front()) after.push_back(r);
    if (!after.empty()) {
      Selection n = selectionOfClips(std::move(after));
      n.insert = at.front();
      setSelection(keepMade(std::move(n)), true);
      return true;
    }
  }
  Selection s = sel_;
  s.clips.clear();
  if (s.range) {
    const doc::Project& q = *ctx_.doc();
    for (const doc::ClipRef& r : e->clips)
      if (const doc::ClipSlot* c = findClip(q, r); c && c->start() >= s.time->start && c->end() <= s.time->end)
        s.clips.push_back(r);
  }
  setSelection(std::move(s), false);
  return true;
}

bool Editor::consolidateSelection() {
  const doc::Project& p = *ctx_.doc();
  const bool ranged = sel_.range && sel_.time && sel_.time->end > sel_.time->start;
  // FZ.4: audio tracks are rendered — what each one's clip player plays over the range (the time selection, else the
  // selected audio clips' span) becomes one clip (the app's render edit, its own undo step when the render is done).
  RenderEditJob audio;
  audio.kind = RenderEditJob::Kind::Consolidate;
  audio.range = true;
  std::vector<doc::ClipRef> noteClips;
  if (ranged) {
    audio.from = sel_.time->start;
    audio.to = sel_.time->end;
    for (doc::TrackId id : clipTracks())
      if (const doc::Track* t = doc::findTrackPtr(p, id); t && t->kind == doc::TrackKind::Audio)
        if (std::any_of(t->clips.begin(), t->clips.end(), [&](const doc::ClipSlot& c) { return c.start() < audio.to && c.end() > audio.from; }))
          audio.tracks.push_back(id);
  } else {
    audio.from = doc::kMaxTicks;
    audio.to = -doc::kMaxTicks;
    for (const doc::ClipRef& r : sel_.clips) {
      const doc::ClipSlot* c = findClip(p, r);
      if (c == nullptr) continue;
      if (!c->isAudio()) {
        noteClips.push_back(r);
        continue;
      }
      audio.from = std::min(audio.from, c->start());
      audio.to = std::max(audio.to, c->end());
      if (std::find(audio.tracks.begin(), audio.tracks.end(), r.track) == audio.tracks.end()) audio.tracks.push_back(r.track);
    }
  }
  for (doc::TrackId id : audio.tracks)
    if (const doc::Track* t = doc::findTrackPtr(p, id); t && t->frozen) {
      ctx_.refuseFrozen(id);
      return false;
    }
  bool did = false;
  if (ranged) {
    const Ticks s = sel_.time->start, e = sel_.time->end;
    doc::IdSource& ids = ctx_.store().ids();
    Chain ch(ctx_.doc(), "Consolidate");
    const std::vector<doc::ClipRef> inside = cutToRange(ch, ids, midiTracks(), s, e);
    if (!ch.error.empty()) {
      ctx_.setStatus("Consolidate: " + ch.error);
      return false;
    }
    if (!inside.empty()) {
      const doc::ops::EditResult r = doc::ops::consolidateClips(*ch.snap, ids, inside);
      (void)ch.run(r);
      if (!ch.error.empty()) {
        ctx_.setStatus("Consolidate: " + ch.error);
        return false;
      }
      if (!dispatch(std::move(ch.batch), "Consolidate")) return false;
      if (audio.tracks.empty()) selectResult(selectionOfClips(r->clips), true);
      did = true;
    }
  } else if (!noteClips.empty()) {
    did = apply(doc::ops::consolidateClips(*ctx_.doc(), ctx_.store().ids(), noteClips), "Consolidate", audio.tracks.empty());
  }
  if (!audio.tracks.empty()) did = ctx_.startRenderEdit(audio) || did;
  return did;
}

bool Editor::insertMidiClip() {
  const std::vector<doc::TrackId> tracks = midiTracks();
  if (tracks.empty() || !sel_.time) {
    ctx_.setStatus("Insert MIDI Clip: select a MIDI track first");
    return false;
  }
  const Ticks s = sel_.time->start;
  Ticks e = sel_.time->end;
  if (e <= s) e = s + ticksPerBar(ctx_.doc()->timeline->sigMap.signatureAt(s));  // at the insert marker: one bar
  doc::IdSource& ids = ctx_.store().ids();
  Chain ch(ctx_.doc(), "Insert MIDI Clip");
  std::vector<doc::ClipRef> made;
  for (doc::TrackId t : tracks) {
    const doc::ops::EditResult r = doc::ops::insertEmptyClip(*ch.snap, ids, t, s, e);
    if (!ch.run(r)) break;
    made.insert(made.end(), r->clips.begin(), r->clips.end());
  }
  if (!ch.error.empty()) {
    ctx_.setStatus("Insert MIDI Clip: " + ch.error);
    return false;
  }
  if (!dispatch(std::move(ch.batch), "Insert MIDI Clip")) return false;
  setSelection(selectionOfClips(made), true);
  return true;
}

bool Editor::insertTime() {
  if (!needRange("Insert Time")) return false;
  const TickRange r = *sel_.time;
  if (!apply(doc::ops::insertTime(*ctx_.doc(), ctx_.store().ids(), r.start, r.end - r.start), "Insert Time", false))
    return false;
  Selection s = sel_;
  s.clips.clear();
  s.range = true;
  setSelection(std::move(s), false);
  return true;
}

bool Editor::duplicateTime() {
  if (!needRange("Duplicate Time")) return false;
  const TickRange r = *sel_.time;
  if (!apply(doc::ops::duplicateTime(*ctx_.doc(), ctx_.store().ids(), r.start, r.end), "Duplicate Time", false)) return false;
  Selection s = sel_;
  s.clips.clear();
  s.range = true;
  s.time = TickRange{r.end, r.end + (r.end - r.start)};  // the copy is selected (Live)
  selectResult(std::move(s), false);
  return true;
}

bool Editor::deleteTime() {
  if (!needRange("Delete Time")) return false;
  const TickRange r = *sel_.time;
  if (!apply(doc::ops::deleteTime(*ctx_.doc(), ctx_.store().ids(), r.start, r.end), "Delete Time", false)) return false;
  Selection s = sel_;
  s.clips.clear();
  s.range = false;
  s.time = TickRange{r.start, r.start};
  setSelection(std::move(s), false);
  return true;
}

bool Editor::loopSelection() {
  if (!needRange("Loop Selection")) return false;
  // BR17.C: Ctrl+L again on the same selection switches the loop off (Live toggles); the brace stays where it is.
  const doc::LoopRegion& l = ctx_.doc()->loop;
  if (l.enabled && l.start == sel_.time->start && l.end == sel_.time->end) {
    if (const Status s = ctx_.store().dispatch(doc::Batch{"Loop Off", {doc::SetLoop{doc::LoopRegion{l.start, l.end, false}}}}); !s) {
      ctx_.setStatus("Loop Selection: " + s.error().message);
      return false;
    }
    return true;
  }
  return apply(doc::ops::loopArrangementToSelection(*ctx_.doc(), sel_.time->start, sel_.time->end), "Loop Selection", false);
}

// BR17.C: the time range [start, end) over every row with the clips wholly inside it (a click on the loop brace).
void Editor::selectTime(Ticks start, Ticks end) {
  const auto rows = geo().rows();
  if (rows.empty() || end <= start) return;
  Selection s;
  s.time = TickRange{start, end};
  s.range = true;
  for (const ArrangementRow& r : rows) s.tracks.push_back(r.id);
  s.clips = clipsMeeting(0, static_cast<int32_t>(rows.size()) - 1, false, start, end, {});
  setSelection(std::move(s), false);
  ctx_.startAtRange({start, end});
}

// `0` (Q15): the selected clips are deactivated if any is active, else reactivated; with no clip selected, the
// selected tracks' activators toggle the same way. A track's activator is its mute (T3.10, Q15's answer: a Param,
// no recompile), like the activator button in its header; TA.1: switched on, a deactivated track is activated too. BR.E: with a time range only the selected part changes —
// the clips crossing its edges are split there first (MIDI and audio, on every selected track), one undo step.
bool Editor::toggleActive() {
  Chain ch(ctx_.doc(), "");
  const std::vector<doc::ClipRef> clips = selectedMaterial(ch, ctx_.store().ids(), sel_, clipTracks(), nullptr);
  if (!ch.error.empty()) {
    ctx_.setStatus("Deactivate: " + ch.error);
    return false;
  }
  if (!clips.empty()) {
    bool anyActive = false;
    for (const doc::ClipRef& r : clips)
      if (const doc::ClipSlot* c = findClip(*ch.snap, r)) anyActive = anyActive || c->active();
    ch.batch.label = anyActive ? "Deactivate Clips" : "Activate Clips";
    // Straight into the batch (not one scratch apply each: O(n) for n clips); the store checks them on dispatch.
    for (const doc::ClipRef& r : clips) ch.batch.commands.push_back(doc::SetClipActive{r, !anyActive});
    if (!dispatch(std::move(ch.batch), "Activate")) return false;
    adoptRangeClips();
    return true;
  }
  if (sel_.tracks.empty()) return false;
  return apply(doc::ops::toggleTracksMute(*ctx_.doc(), sel_.tracks), "Track Activator", false);
}

// BR.E: `R` (Live's Reverse) — each selected audio clip plays its audio backwards (a reversed one forwards again); with a
// time range only the selected part: the audio clips crossing its edges are split there first. One undo step. MIDI clips
// are left alone.
bool Editor::reverseSelection() {
  Chain ch(ctx_.doc(), "");
  const std::vector<doc::ClipRef> clips = selectedMaterial(ch, ctx_.store().ids(), sel_, clipTracks(), isAudioClip);
  if (!ch.error.empty()) {
    ctx_.setStatus("Reverse: " + ch.error);
    return false;
  }
  if (clips.empty()) {
    ctx_.setStatus("Reverse: select audio clips, or a time range over them");
    return false;
  }
  ch.batch.label = clips.size() == 1 ? "Reverse Clip" : "Reverse Clips";
  std::vector<doc::ClipRef> fwd, back;  // to reverse / to play forwards again
  for (const doc::ClipRef& r : clips)
    if (const doc::ClipSlot* c = findClip(*ch.snap, r)) (c->audio->reverse ? back : fwd).push_back(r);
  if (!fwd.empty()) (void)ch.run(doc::ops::setAudioClipsReverse(*ch.snap, fwd, true));
  if (!back.empty()) (void)ch.run(doc::ops::setAudioClipsReverse(*ch.snap, back, false));
  if (!ch.error.empty()) {
    ctx_.setStatus("Reverse: " + ch.error);
    return false;
  }
  if (!dispatch(std::move(ch.batch), "Reverse")) return false;
  adoptRangeClips();
  return true;
}

// After an edit that cut clips at the time range's edges: the range selects the clips it touches now (the pieces).
void Editor::adoptRangeClips() {
  if (!(sel_.range && sel_.time && sel_.time->end > sel_.time->start)) return;
  const doc::Project& p = *ctx_.doc();
  Selection s = sel_;
  s.clips.clear();
  for (doc::TrackId id : clipTracks())
    if (const doc::Track* t = doc::findTrackPtr(p, id))
      for (const doc::ClipSlot& c : t->clips)
        if (overlaps(c, s.time->start, s.time->end)) s.clips.push_back({id, c.id});
  setSelection(std::move(s), false);
}

void Editor::selectAll() {
  std::vector<doc::ClipRef> all;
  doc::forEachTrack(*ctx_.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (t.kind != doc::TrackKind::Midi && t.kind != doc::TrackKind::Audio) return;
    for (const doc::ClipSlot& c : t.clips) all.push_back({t.id, c.id});
  });
  Selection s = selectionOfClips(std::move(all));
  s.tracks.clear();
  for (const ArrangementRow& r : geo().rows()) s.tracks.push_back(r.id);
  setSelection(std::move(s), false);
}

// --- the right-click menu -----------------------------------------------------------------------------------

// MF.3: Export MIDI > MPE… / 12edo… / Degrees… over the selected note clips (the last mode chosen is checked; the file
// dialog and the write: pq/views/midi_export.h). Disabled without a note clip in the selection.
MenuItem Editor::exportMidiItem() {
  const std::vector<doc::ClipRef> clips = noteClipsOf(*ctx_.doc(), sel_.clips);
  ViewContext& ctx = ctx_;
  std::vector<MenuItem> modes;
  for (const doc::MidiExportMode m : {doc::MidiExportMode::Mpe, doc::MidiExportMode::TwelveEdo, doc::MidiExportMode::Degrees}) {
    MenuItem it = MenuItem::item(std::string(doc::kMidiExportModeNames[static_cast<size_t>(m)]) + "…",
                                 [&ctx, clips, m] { exportMidiClips(ctx, clips, m); });
    it.checked = ctx.viewPrefs().midiExportMode == m;
    modes.push_back(std::move(it));
  }
  MenuItem sub = MenuItem::sub("Export MIDI", std::move(modes));
  sub.enabled = !clips.empty();
  return sub;
}

Menu* Editor::openContextMenu(Vec2 at) {
  auto action = [](std::string label, std::string id, std::string keys) {
    MenuItem m = MenuItem::item(std::move(label), {}, std::move(keys));
    m.action = std::move(id);
    return m;
  };
  ViewContext& ctx = ctx_;
  std::vector<MenuItem> items;
  items.push_back(action("Cut", "arrangement.cut", "Ctrl+X"));
  items.push_back(action("Copy", "arrangement.copy", "Ctrl+C"));
  items.push_back(action("Paste", "arrangement.paste", "Ctrl+V"));
  items.push_back(action("Duplicate", "arrangement.duplicate", "Ctrl+D"));
  items.push_back(action("Delete", "arrangement.delete", "Del"));
  items.push_back(MenuItem::sep());
  items.push_back(action("Split", "arrangement.split", "Ctrl+E"));
  items.push_back(action("Consolidate", "arrangement.consolidate", "Ctrl+J"));
  items.push_back(action("Insert MIDI Clip", "arrangement.insertMidiClip", "Ctrl+Shift+M"));
  items.push_back(action("Loop Selection", "arrangement.loopSelection", "Ctrl+L"));
  items.push_back(action("Groove\xE2\x80\xA6", "arrangement.openGroove", "G"));  // GU2.1
  items.push_back(action("Deactivate / Activate", "arrangement.toggleActive", "0"));
  items.push_back(action("Reverse", "arrangement.reverse", "R"));
  items.push_back(exportMidiItem());  // MF.3
  items.push_back(MenuItem::sep());
  freezeItems(items);  // FZ.3: the selected clips' tracks
  items.push_back(MenuItem::sep());
  items.push_back(action("Insert Time", "arrangement.insertTime", "Ctrl+I"));
  items.push_back(action("Duplicate Time", "arrangement.duplicateTime", "Ctrl+Shift+D"));
  items.push_back(action("Delete Time", "arrangement.deleteTime", "Ctrl+Shift+X"));
  items.push_back(MenuItem::sep());
  for (MenuItem& m : gridMenuItems(ctx)) items.push_back(std::move(m));
  // TX.lane-edit: the surface's own entries (a lane window: its automation).
  EditSurface& s = geo();
  if (std::vector<MenuItem> extra = s.menuItems(); !extra.empty()) {
    items.push_back(MenuItem::sep());
    for (MenuItem& m : extra) items.push_back(std::move(m));
  }
  return ui::openContextMenu(s.widget(), at, std::move(items));
}

}  // namespace pq::views::arrangement
