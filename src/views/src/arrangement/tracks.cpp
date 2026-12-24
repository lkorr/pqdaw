// Track commands of the arrangement (T3.10): insert MIDI / return tracks after the selection (Ctrl+Shift+T, Ctrl+Alt+T),
// group / ungroup (Ctrl+G, Ctrl+Shift+G), rename in place (Ctrl+R), delete, duplicate, copy and paste (BR25.B), colour (the
// palette popover), and the headers' right-click menu. Each edit is one pq::doc::ops builder = one undo step; the resulting tracks become the
// selection.

#include <algorithm>
#include <cmath>

#include "../common/colour_grid.h"
#include "../common/paint.h"
#include "../common/drag.h"
#include "internal.h"
#include "pq/views/render_edit_port.h"
#include "pq/ui/theme.h"
#include "pq/document/edit_tracks.h"

namespace pq::views::arrangement {

using namespace pq::ui;


void Editor::selectTracks(std::vector<doc::TrackId> tracks) {
  using Selection = ArrangementView::Selection;
  Selection s;
  s.tracks = std::move(tracks);
  setSelection(std::move(s), false);
}

bool Editor::newTrack(doc::TrackKind kind) {
  const doc::Project& p = *ctx_.doc();
  // After the last selected track of the same list (main tree / returns), else at the end.
  doc::TrackId after;
  for (auto it = sel_.tracks.rbegin(); it != sel_.tracks.rend() && !after.valid(); ++it) {
    const auto path = doc::findTrack(p, *it);
    if (!path) continue;
    if (kind == doc::TrackKind::Return ? path->list == doc::TrackList::Returns : path->list == doc::TrackList::Main) after = *it;
  }
  const auto e = doc::ops::createTrack(p, ctx_.store().ids(), kind, after, {}, doc::ops::freeTrackColour(p, after));
  const char* what = kind == doc::TrackKind::Return  ? "Insert Return Track"
                     : kind == doc::TrackKind::Audio ? "Insert Audio Track"
                                                     : "Insert MIDI Track";
  if (!apply(e, what, false)) return false;
  selectTracks(e->tracks);
  return true;
}

bool Editor::groupSelection() {
  if (sel_.tracks.empty()) return false;
  const auto e = doc::ops::groupTracks(*ctx_.doc(), ctx_.store().ids(), sel_.tracks);
  if (!apply(e, "Group Tracks", false)) return false;
  selectTracks(e->tracks);
  return true;
}

bool Editor::ungroupSelection() {
  const doc::Project& p = *ctx_.doc();
  std::vector<doc::TrackId> groups;
  for (doc::TrackId id : sel_.tracks)
    if (const doc::Track* t = doc::findTrackPtr(p, id); t && t->kind == doc::TrackKind::Group) groups.push_back(id);
  if (groups.empty()) return false;
  const auto e = doc::ops::ungroupTracks(p, groups);
  if (!apply(e, "Ungroup Tracks", false)) return false;
  selectTracks(e->tracks);
  return true;
}

// ---- dragging tracks (BR23.A) ----

void Editor::pressTrack(doc::TrackId id, const PointerEvent& e) {
  trackDrag_ = {};
  const bool several = (e.mods & (mod::kShift | mod::kCtrl)) == 0 && sel_.tracks.size() > 1 && sel_.clips.empty() && !sel_.time && trackSelected(id);
  if (!several) view_.selectTrack(id, e.mods);  // (one of several selected: a drag takes them all, a click only it)
  trackDrag_.pressed = id;
  trackDrag_.press = e.pos;
  trackDrag_.collapse = several;
  if (!trackSelected(id)) return;  // Ctrl took it out of the selection
  const doc::Project& p = *ctx_.doc();
  const auto draggable = [&](doc::TrackId t) {
    const std::optional<doc::TrackPath> path = doc::findTrack(p, t);
    return path && path->list == doc::TrackList::Main && doc::trackAt(p, *path).kind != doc::TrackKind::Master;
  };
  if (!draggable(id)) return;
  const auto rows = view_.rows();
  for (const doc::TrackId t : sel_.tracks) {
    if (!draggable(t)) continue;
    bool inside = false;  // of another selected group: it goes with it
    if (const int32_t r = rowOf(t); r >= 0)
      for (int32_t up = rows[static_cast<size_t>(r)].parent; up >= 0 && !inside; up = rows[static_cast<size_t>(up)].parent)
        inside = trackSelected(rows[static_cast<size_t>(up)].id);
    if (!inside) trackDrag_.tracks.push_back(t);
  }
}

std::optional<Editor::TrackDrop> Editor::trackDropAt(float y) const {
  const auto rows = view_.rows();
  const std::vector<doc::TrackId>& moving = trackDrag_.tracks;
  if (rows.empty() || moving.empty()) return std::nullopt;
  const auto moves = [&](doc::TrackId t) { return std::find(moving.begin(), moving.end(), t) != moving.end(); };
  const auto bottomOf = [&](const ArrangementRow& r) { return r.y + r.h + r.lanesH; };
  TrackDrop d;
  // The members of row `parent` (-1: the top level).
  const auto members = [&](int32_t parent) {
    std::vector<doc::TrackId> out;
    if (parent >= 0) {
      for (const doc::TrackPtr& c : rows[static_cast<size_t>(parent)].track->children) out.push_back(c->id);
    } else {
      for (const ArrangementRow& r : rows)
        if (r.parent < 0) out.push_back(r.id);
    }
    return out;
  };
  // Into `parent` before its member number `at`.
  std::vector<doc::TrackId> list;
  size_t at = 0;
  const auto place = [&](int32_t parent, size_t index, int32_t line) {
    d.parentRow = parent;
    list = members(parent);
    at = std::min(index, list.size());
    d.y = line;
  };
  const auto indexIn = [&](int32_t parent, doc::TrackId t) {
    const std::vector<doc::TrackId> l = members(parent);
    return static_cast<size_t>(std::find(l.begin(), l.end(), t) - l.begin());
  };
  size_t i = 0;
  while (i < rows.size() && y >= static_cast<float>(bottomOf(rows[i]))) ++i;
  if (i == rows.size()) {  // under the last track
    place(-1, SIZE_MAX, bottomOf(rows.back()));
  } else {
    const ArrangementRow& r = rows[i];
    const float f = std::clamp((y - static_cast<float>(r.y)) / static_cast<float>(std::max(1, bottomOf(r) - r.y)), 0.0f, 0.999f);
    const bool open = r.group && !r.folded && !r.track->children.empty();
    const int32_t row = static_cast<int32_t>(i);
    if (f < (r.group && !open ? 1.0f / 3.0f : 0.5f)) {
      place(r.parent, indexIn(r.parent, r.id), r.y);
    } else if (open) {
      place(row, 0, bottomOf(r));
    } else if (r.group && f < 2.0f / 3.0f) {
      place(row, SIZE_MAX, bottomOf(r));
      d.into = true;
    } else {
      // After it: and, where it ends its group (and that its own), after those.
      std::vector<int32_t> ends{row};
      for (int32_t g = r.parent, last = row; g >= 0; last = g, g = rows[static_cast<size_t>(g)].parent) {
        if (rows[static_cast<size_t>(g)].track->children.back()->id != rows[static_cast<size_t>(last)].id) break;
        ends.push_back(g);
      }
      const float from = r.group ? 2.0f / 3.0f : 0.5f;
      const auto k = std::min(ends.size() - 1, static_cast<size_t>((f - from) / (1.0f - from) * static_cast<float>(ends.size())));
      const ArrangementRow& after = rows[static_cast<size_t>(ends[k])];
      place(after.parent, indexIn(after.parent, after.id) + 1, bottomOf(r));
    }
  }
  for (int32_t up = d.parentRow; up >= 0; up = rows[static_cast<size_t>(up)].parent)
    if (moves(rows[static_cast<size_t>(up)].id)) return std::nullopt;  // into itself
  while (at < list.size() && moves(list[at])) ++at;
  if (at < list.size()) d.before = list[at];
  if (d.parentRow >= 0) d.parent = rows[static_cast<size_t>(d.parentRow)].id;
  // The members as they would be: the same as now: nothing to do there.
  std::vector<doc::TrackId> then;
  for (size_t k = 0; k <= list.size(); ++k) {
    if (k == at) then.insert(then.end(), moving.begin(), moving.end());
    if (k < list.size() && !moves(list[k])) then.push_back(list[k]);
  }
  if (then == list) return std::nullopt;
  return d;
}

void Editor::dragTracks(Vec2 pos) {
  if (trackDrag_.tracks.empty()) return;
  const float scale = view_.tree() ? view_.tree()->scale() : 1.0f;
  if (!trackDrag_.moved && !drag::beyondSlop(pos, trackDrag_.press, scale)) return;
  const bool first = !std::exchange(trackDrag_.moved, true);
  std::optional<TrackDrop> d = trackDropAt(pos.y - static_cast<float>(view_.lanes().rect().y));
  if (!first && d == trackDrag_.drop) return;
  trackDrag_.drop = d;
  const std::string what = trackDrag_.tracks.size() == 1 ? "Move Track" : "Move " + std::to_string(trackDrag_.tracks.size()) + " Tracks";
  const doc::Track* into = d && d->parent.valid() ? doc::findTrackPtr(*ctx_.doc(), d->parent) : nullptr;
  ctx_.setStatus(into != nullptr ? what + " into " + into->name : what);
  if (Widget* stack = view_.lanes().parent()) stack->markDirty();
}

void Editor::releaseTracks() {
  const TrackDrag d = std::exchange(trackDrag_, {});
  if (!d.moved) {
    if (d.collapse) view_.selectTrack(d.pressed, mod::kNone);
    return;
  }
  if (Widget* stack = view_.lanes().parent()) stack->markDirty();
  if (!d.drop) return;
  const auto e = doc::ops::moveTracks(*ctx_.doc(), d.tracks, d.drop->parent, d.drop->before);
  if (apply(e, "Move Track", false)) selectTracks(e->tracks);
}

void Editor::cancelTrackDrag() {
  const TrackDrag d = std::exchange(trackDrag_, {});
  if (!d.moved) return;
  if (Widget* stack = view_.lanes().parent()) stack->markDirty();
  ctx_.setStatus("");
}

bool Editor::deleteTracks() {
  const doc::Project& p = *ctx_.doc();
  std::vector<doc::TrackId> tracks;
  for (doc::TrackId id : sel_.tracks)
    if (const doc::Track* t = doc::findTrackPtr(p, id); t && t->kind != doc::TrackKind::Master) tracks.push_back(id);
  if (tracks.empty()) return false;
  if (!apply(doc::ops::deleteTracks(p, tracks), tracks.size() == 1 ? "Delete Track" : "Delete Tracks", false)) return false;
  selectTracks({});
  return true;
}

bool Editor::duplicateTracks() {
  doc::ops::TrackCopies made;
  std::vector<doc::TrackId> tracks = sel_.tracks;
  if (const doc::TrackPtr& master = ctx_.doc()->master) std::erase(tracks, master->id);
  if (tracks.empty()) return false;
  const doc::ops::EditResult e = doc::ops::duplicateTracks(*ctx_.doc(), ctx_.store().ids(), tracks, &made);
  if (e) ctx_.seedPluginCopies(*e);
  return adoptTracks(e, made, "Duplicate Track");
}

bool Editor::copyTracks() {
  std::vector<doc::TrackId> tracks = sel_.tracks;
  if (const doc::TrackPtr& master = ctx_.doc()->master) std::erase(tracks, master->id);
  Result<doc::ops::TrackSet> set = doc::ops::copyTracks(*ctx_.doc(), tracks);
  if (!set || set->empty()) return false;
  ctx_.setTrackClipboard(std::move(*set));
  return true;
}

bool Editor::cutTracks() { return copyTracks() && deleteTracks(); }

bool Editor::pasteTracks() {
  const TrackClipboard& c = ctx_.clipboards().tracks;
  if (c.set.empty()) return false;
  if (c.document != ctx_.store().serial()) {
    ctx_.setStatus("Paste Track: these tracks were copied in another project. Copy their clips or devices instead");
    return false;
  }
  doc::ops::TrackCopies made;
  const doc::ops::EditResult e = doc::ops::pasteTracks(*ctx_.doc(), ctx_.store().ids(), c.set, sel_.tracks, &made);
  if (e) ctx_.seedPastedTracks(*e);
  if (!adoptTracks(e, made, "Paste Track")) return false;
  ctx_.tracksPasted(made);
  return true;
}

// `e` makes copies of tracks: they come up as their originals look, and selected. What they had to do without is said.
bool Editor::adoptTracks(const doc::ops::EditResult& e, const doc::ops::TrackCopies& made, const char* what) {
  doc::ViewState& view = ctx_.store().view();
  if (e) doc::ops::copyTrackViews(view, *e, made);
  if (!apply(e, what, false)) {
    if (e) doc::ops::forgetTrackViews(view, *e, made);
    return false;
  }
  selectTracks(e->tracks);
  if (const size_t n = made.leftOut.size(); n > 0)
    ctx_.setStatus(std::string(what) + ": without " + made.leftOut.front() + (n > 1 ? " and " + std::to_string(n - 1) + " more" : std::string()));
  return true;
}

// The selected tracks S solos (not the master); none selected here: the track the detail views show.
std::vector<doc::TrackId> Editor::soloTargets() const {
  const doc::Project& p = *ctx_.doc();
  std::vector<doc::TrackId> out;
  const auto add = [&](doc::TrackId id) {
    if (const doc::Track* t = doc::findTrackPtr(p, id); t && t->kind != doc::TrackKind::Master) out.push_back(id);
  };
  for (doc::TrackId id : sel_.tracks) add(id);
  if (sel_.tracks.empty()) add(ctx_.selectedTrack());
  return out;
}

bool Editor::soloSelection() { return apply(ctx_.pressSolo(soloTargets(), false), "Solo", false); }

bool Editor::renameSelection() {
  for (doc::TrackId id : sel_.tracks)
    if (TrackHeader* h = view_.header(id)) {
      h->beginRename();
      return true;
    }
  ctx_.setStatus("Rename: the track is not shown (unfold its group)");
  return false;
}

bool Editor::setTracksColour(doc::Colour c) {
  if (sel_.tracks.empty()) return false;
  return apply(doc::ops::setTracksColour(*ctx_.doc(), sel_.tracks, c), "Track Colour", false);
}

bool Editor::freezeSelection(bool frozen) {
  if (sel_.tracks.empty()) return false;
  return ctx_.setTracksFrozen(sel_.tracks, frozen);
}

namespace {

// The MIDI / audio tracks of a selection (groups: their members, at any depth), row order, each once.
std::vector<const doc::Track*> clipLeaves(const doc::Project& p, std::span<const doc::TrackId> tracks) {
  std::vector<const doc::Track*> out;
  auto walk = [&](auto& self, const doc::Track& t) -> void {
    if (t.kind == doc::TrackKind::Midi || t.kind == doc::TrackKind::Audio) {
      if (std::find(out.begin(), out.end(), &t) == out.end()) out.push_back(&t);
      return;
    }
    for (const doc::TrackPtr& c : t.children) self(self, *c);
  };
  for (doc::TrackId id : tracks)
    if (const doc::Track* t = doc::findTrackPtr(p, id)) walk(walk, *t);
  return out;
}

}  // namespace

// FZ.4: every MIDI / audio track of the selection frozen and playing its render.
bool Editor::flattenSelection() {
  RenderEditJob job;
  job.kind = RenderEditJob::Kind::Flatten;
  for (const doc::Track* t : clipLeaves(*ctx_.doc(), sel_.tracks)) {
    if (!t->frozen || ctx_.freezeStatus(t->id).state != FreezeView::State::Ready) {
      ctx_.setStatus("Flatten: freeze the track and wait for its render first");
      return false;
    }
    job.tracks.push_back(t->id);
  }
  if (job.tracks.empty()) return false;
  return ctx_.startRenderEdit(job);
}

// FZ.4: the active MIDI / audio tracks of the selection, over its time range (else the whole tracks).
bool Editor::bounceSelection() {
  RenderEditJob job;
  job.kind = RenderEditJob::Kind::Bounce;
  for (const doc::Track* t : clipLeaves(*ctx_.doc(), sel_.tracks))
    if (t->active) job.tracks.push_back(t->id);
  if (job.tracks.empty()) {
    ctx_.setStatus("Bounce to New Track: select an active MIDI or audio track");
    return false;
  }
  if (sel_.range && sel_.time && sel_.time->end > sel_.time->start) {
    job.range = true;
    job.from = sel_.time->start;
    job.to = sel_.time->end;
  }
  return ctx_.startRenderEdit(job);
}

void Editor::freezeItems(std::vector<MenuItem>& items) {
  const std::vector<const doc::Track*> leaves = clipLeaves(*ctx_.doc(), sel_.tracks);
  const auto frozen = static_cast<size_t>(std::count_if(leaves.begin(), leaves.end(), [](const doc::Track* t) { return t->frozen; }));
  const bool unfreeze = !leaves.empty() && frozen == leaves.size();
  MenuItem f = MenuItem::item(unfreeze ? "Unfreeze Track" : "Freeze Track", [this, unfreeze] { (void)freezeSelection(!unfreeze); });
  f.enabled = !leaves.empty();
  items.push_back(std::move(f));
  // FZ.4: the render becomes the track's audio (only once it plays it).
  MenuItem flat = MenuItem::item("Flatten", [this] { (void)flattenSelection(); });
  flat.enabled = unfreeze && std::all_of(leaves.begin(), leaves.end(), [&](const doc::Track* t) {
                   return ctx_.freezeStatus(t->id).state == FreezeView::State::Ready;
                 });
  items.push_back(std::move(flat));
  MenuItem bounce = MenuItem::item("Bounce to New Track", [this] { (void)bounceSelection(); });
  bounce.enabled = std::any_of(leaves.begin(), leaves.end(), [](const doc::Track* t) { return t->active; });
  items.push_back(std::move(bounce));
}

Menu* Editor::openTrackMenu(doc::TrackId id, Vec2 at) {
  auto action = [](std::string label, std::string actionId, std::string keys) {
    MenuItem m = MenuItem::item(std::move(label), {}, std::move(keys));
    m.action = std::move(actionId);
    return m;
  };
  const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), id);
  const bool master = t && t->kind == doc::TrackKind::Master;
  std::vector<MenuItem> items;
  items.push_back(action("Rename", "arrangement.rename", "Ctrl+R"));
  items.push_back(MenuItem::sep());
  // BR25.B: the tracks', whatever else is selected (a time range is kept when several headers are clicked).
  const auto own = [&](std::string label, bool (Editor::*run)(), std::string keys, bool enabled) {
    MenuItem m = MenuItem::item(std::move(label), [this, run] { (void)(this->*run)(); }, std::move(keys));
    m.enabled = enabled;
    items.push_back(std::move(m));
  };
  own("Cut", &Editor::cutTracks, "Ctrl+X", !master);
  own("Copy", &Editor::copyTracks, "Ctrl+C", !master);
  own("Paste", &Editor::pasteTracks, "Ctrl+V", !ctx_.clipboards().tracks.set.empty());
  own("Duplicate", &Editor::duplicateTracks, "Ctrl+D", !master);
  own("Delete", &Editor::deleteTracks, "Delete", !master);
  items.push_back(MenuItem::sep());
  items.push_back(action("Insert Audio Track", "track.newAudio", "Ctrl+T"));
  items.push_back(action("Insert MIDI Track", "track.newMidi", "Ctrl+Shift+T"));
  items.push_back(action("Insert Return Track", "track.newReturn", "Ctrl+Alt+T"));
  items.push_back(MenuItem::sep());
  items.push_back(action("Group Tracks", "track.group", "Ctrl+G"));
  items.push_back(action("Ungroup Tracks", "track.ungroup", "Ctrl+Shift+G"));
  items.push_back(MenuItem::sep());
  items.push_back(MenuItem::item("Colour…", [this, at] { (void)openColourPicker(at); }));
  items.push_back(MenuItem::sep());
  items.push_back(action("Open Track Circuit", "view.trackCircuit", "Shift+C"));  // T5.x-circuit-chain
  items.push_back(MenuItem::sep());
  freezeItems(items);  // FZ.3
  return ui::openContextMenu(view_, at, std::move(items));
}

Widget* Editor::openColourPicker(Vec2 at) {
  OverlayLayer* layer = OverlayLayer::of(view_);
  if (!layer || sel_.tracks.empty()) return nullptr;
  const doc::Track* first = doc::findTrackPtr(*ctx_.doc(), sel_.tracks.front());
  auto pop = std::make_unique<Popover>(layer->uniqueName("track-colours"));
  Popover* popPtr = pop.get();
  pop->add<paint::ColourGrid>(first ? first->colour.rgb : 0u, [this, layer, popPtr](uint32_t rgb) {
    (void)setTracksColour(doc::Colour{rgb});
    layer->close(*popPtr);
  });
  const float w = paint::colourGridWidth() + 16.0f;
  const float h = paint::colourGridHeight() + 16.0f;
  pop->setSize(Length::fixed(w), Length::fixed(h));
  OverlayOptions o;
  o.anchor = {static_cast<int32_t>(std::lround(at.x)), static_cast<int32_t>(std::lround(at.y)), 0, 0};
  o.placement = Placement::AtPoint;
  return &layer->open(std::move(pop), std::move(o));
}

}  // namespace pq::views::arrangement
