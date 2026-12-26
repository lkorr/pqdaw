// ArrangementView (T3.8): layout, rows, axis (zoom / scroll), Z / X, follow, playhead, actions, install.

#include <algorithm>
#include <cassert>
#include <cmath>

#include "../common/drag.h"
#include "../common/playhead_pace.h"
#include "groove_strip.h"
#include "groove_window.h"
#include "internal.h"
#include "lane_paint.h"
#include "pq/document/edit_tracks.h"
#include "pq/views/browser/sample_picker.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/shell/shell.h"
#include "pq/views/transform_menu.h"

namespace pq::views {

using namespace pq::ui;
namespace am = arrangement_metrics;
using arrangement::Model;

namespace {

constexpr float kScrollbarFallback = 10.0f;
constexpr size_t kMaxZoomStack = 32;

constexpr std::string_view kActionIds[] = {
    "arrangement.zoomToSelection", "arrangement.zoomBack", "arrangement.zoomIn", "arrangement.zoomOut",
    // T3.9
    "arrangement.selectAll", "arrangement.copy", "arrangement.cut", "arrangement.paste", "arrangement.duplicate",
    "arrangement.delete", "arrangement.split", "arrangement.consolidate", "arrangement.loopSelection",
    "arrangement.insertMidiClip", "arrangement.insertTime", "arrangement.duplicateTime", "arrangement.deleteTime",
    "arrangement.toggleActive", "arrangement.reverse", "arrangement.clipMenu",
    // TF.1
    "arrangement.transform", "arrangement.transformRepeat",
    // T3.x-fix-look: arrow keys
    "arrangement.markerLeft", "arrangement.markerRight", "arrangement.trackUp", "arrangement.trackDown",
    "arrangement.markerHome", "arrangement.markerEnd", "arrangement.pointsUpFine", "arrangement.pointsDownFine",
    // T4.16b: Alt / Shift arrows, Esc
    "arrangement.nudgeFineLeft", "arrangement.nudgeFineRight", "arrangement.extendLeft", "arrangement.extendRight",
    "arrangement.deselect",
    // T3.10
    "track.newMidi", "track.newReturn", "track.solo", "track.group", "track.ungroup", "arrangement.rename",
    // T5.3
    "track.newAudio",
    // T3.15
    "arrangement.toggleAutomationMode",
    // GR.14
    "arrangement.toggleGrooveMode", "arrangement.openGroove"};

// TF.1: the note clip a ref names (nullptr: none, or an audio clip).
const doc::NoteClip* noteClipOf(const doc::Project& p, const doc::ClipRef& r) {
  const doc::Track* t = doc::findTrackPtr(p, r.track);
  if (!t) return nullptr;
  const int32_t i = doc::findClipIndex(*t, r.clip);
  return i < 0 ? nullptr : t->clips[static_cast<size_t>(i)].clip.get();
}

float scrollbarWidth(const UiTree* tree) {
  const PaintResources* res = tree ? tree->resources() : nullptr;
  return res && res->theme ? res->theme->size.scrollbar : kScrollbarFallback;
}

// The tuning a clip's pitches resolve in: its own assignment, else the row's (Inherit resolved up the groups).
const doc::TuningDef* assignmentDef(const doc::Project& p, const doc::TuningAssignment& a, const doc::TuningDef* inherited) {
  switch (a.mode) {
    case doc::TuningMode::Inherit: return inherited;
    case doc::TuningMode::Main: {
      const doc::TuningSlot* s = doc::findTuning(p, a.main);
      return s ? &s->def : inherited;
    }
  }
  return inherited;
}

}  // namespace

// --- construction ---------------------------------------------------------------------------------------

ArrangementView::ArrangementView(ViewContext& ctx)
    : Widget("arrangement"),
      ctx_(ctx),
      model_(std::make_unique<Model>()),
      ownSurface_(std::make_unique<arrangement::ArrangementSurface>(*this)),
      surfaces_(std::make_unique<arrangement::Surfaces>(*ownSurface_)),
      editor_(std::make_unique<arrangement::Editor>(*this)),
      automation_(std::make_unique<ArrangementAutomation>(*this)),
      fileDrop_(std::make_unique<arrangement::FileDrop>(*this)) {
  comper_ = std::make_unique<arrangement::Comper>(*this);
  setLayout(LayoutKind::Custom);
  setClipChildren(true);
  setFocusable(true);
  setKeyScope(ctx_.scope("arrangement"));

  overview_ = &add<arrangement::Overview>(*this);
  overviewCorner_ = &add<arrangement::Corner>();
  ruler_ = &add<arrangement::Ruler>(*this);
  rulerCorner_ = &add<arrangement::Corner>();
  groove_ = std::make_unique<arrangement::GrooveStrip>(*this);  // GU2.1: grooves applied to the selection
  grooveOverlay_ = std::make_unique<arrangement::GrooveOverlay>(*this, *groove_);  // GR.14: groove mode on the rows
  scroll_ = &add<ScrollView>("tracks", false, true);
  stack_ = &scroll_->add<arrangement::TrackStack>(*this);
  lanes_ = &stack_->add<arrangement::LaneCanvas>(*this);
  timeRuler_ = &add<arrangement::TimeRuler>(*this);
  timeCorner_ = &add<arrangement::Corner>();
  bottom_ = &add<arrangement::BottomTracks>(*this);  // T3.10: returns + master, pinned
  reenable_ = &add<arrangement::ReenableButton>(*this);  // T3.15
  vscroll_ = &add<Scrollbar>("vscroll", *scroll_, Scrollbar::Axis::Vertical);
  overview_->attachScroll(*scroll_);

  docSub_ = ctx_.subscribe([this](const doc::StoreEvent& e) { onDocument(e); });
  viewSub_ = ctx_.observe([this](uint32_t bits) { onViewChange(bits); });
  rebuildRows();
  registerActions();
  refreshTransport();
}

ArrangementView::~ArrangementView() {
  ctx_.setClipTimePicker({});
  ctx_.setSampleSync({});
  if (playheadTimer_) cancelTimer(playheadTimer_);
  if (freezeTimer_) cancelTimer(freezeTimer_);
  // Park the actions: the registry outlives the view (a rebuilt shell installs a new arrangement over them).
  for (std::string_view id : kActionIds)
    (void)ctx_.actions().set(std::string(id), [] {}, [] { return false; });
}

const doc::Snapshot& ArrangementView::shown() const noexcept { return model_->shown; }
std::span<const ArrangementRow> ArrangementView::rows() const noexcept { return model_->rows; }
std::span<const ArrangementRow> ArrangementView::bottomRows() const noexcept { return model_->bottomRows; }
std::span<const AutomationLaneRow> ArrangementView::laneRows() const noexcept { return model_->laneRows; }
std::span<const TakeLaneRow> ArrangementView::takeRows() const noexcept { return model_->takeRows; }
const std::optional<ArrangementView::CompSelection>& ArrangementView::compSelection() const noexcept { return comper_->selection(); }
bool ArrangementView::comp(doc::TrackId track, doc::LaneId lane, Ticks t0, Ticks t1) { return comper_->comp(track, lane, t0, t1); }
bool ArrangementView::stepComp(int32_t dir) { return comper_->step(dir); }
bool ArrangementView::auditionTake(doc::TrackId track, doc::LaneId lane) { return comper_->audition(track, lane); }
bool ArrangementView::deleteTake(doc::TrackId track, doc::LaneId lane) { return comper_->remove(track, lane); }

bool ArrangementView::takesFolded(doc::TrackId id) const noexcept {
  const auto& tracks = ctx_.store().view().tracks;
  const auto it = tracks.find(id);
  return it != tracks.end() && it->second.folded;
}
Widget* ArrangementView::reenableButton() const noexcept { return reenable_; }
IRect ArrangementView::bottomRect() const noexcept { return bottom_->visible() ? bottom_->rect() : IRect{}; }
const ArrangementView::Stats& ArrangementView::stats() const noexcept { return model_->stats; }
size_t ArrangementView::previewCacheSize() const noexcept { return model_->previewCount(); }

size_t ArrangementView::previewCacheNotes() const noexcept { return model_->cachedNotes(); }
void ArrangementView::setPreviewCacheLimit(size_t notes) { model_->setCacheLimit(notes); }

void ArrangementView::dropPreviews() {
  model_->dropPreviews();
  lanes_->markDirty();
}

void ArrangementView::registerActions() {
  ActionRegistry& a = ctx_.actions();
  auto set = [&](std::string_view id, ActionRegistry::Handler h) {
    [[maybe_unused]] auto r = a.set(std::string(id), std::move(h));
    assert(r.ok());
  };
  set(kActionIds[0], [this] { zoomToSelection(); });
  set(kActionIds[1], [this] { (void)zoomBack(); });
  set(kActionIds[2], [this] { zoomIn(); });
  set(kActionIds[3], [this] { zoomOut(); });
  // T3.9 editing. A disabled action's chord falls through (Q27), e.g. Delete with nothing selected.
  arrangement::Editor* const ed = editor_.get();
  ctx_.setClipTimePicker([ed](const doc::ClipRef& clip, std::optional<TickRange> r, std::optional<TickRange> group) { ed->pickTime(clip, r, group); });  // ZW.4
  ctx_.setSampleSync([ed] { ed->syncClipPopup(); });  // ZW.6
  auto edit = [&](std::string_view id, std::function<void()> h, std::function<bool()> en, ActionOptions o = {}) {
    [[maybe_unused]] auto r = a.set(std::string(id), std::move(h), std::move(en), o);
    assert(r.ok());
  };
  auto hasTime = [ed] { return ed->selection().time && ed->selection().time->end > ed->selection().time->start; };
  auto hasRange = [ed, hasTime] { return ed->selection().range && hasTime(); };
  auto hasClips = [ed] { return !ed->selection().clips.empty(); };
  auto clipsOrRange = [hasClips, hasRange] { return hasClips() || hasRange(); };
  auto anything = [ed, clipsOrRange] { return clipsOrRange() || ed->tracksPicked(); };  // BR25.B: ... or tracks, by their headers
  edit("arrangement.selectAll", [ed] { ed->selectAll(); }, {});
  // GU3: in groove mode the keys work on the grooves, as on the envelopes in automation mode: copy with the window open
  // or a time range; cut and Delete with a time range (a clip picked by its title stays a clip); paste what was copied last.
  auto grooves = [this, hasRange] { return groove_->mode() && hasRange(); };
  edit("arrangement.copy", [this, ed, grooves] {
    if (groove_->open() || grooves()) return (void)groove_->copy();
    (void)ed->copySelection();  // (and the grooves copied before are gone: setClipClipboard)
  }, [this, anything] { return groove_->open() || anything(); });
  edit("arrangement.cut", [this, ed, grooves] {
    if (grooves()) return (void)groove_->cut();
    (void)ed->cutSelection();
  }, anything);
  edit("arrangement.paste", [this, ed] { (void)(groove_->hasClipboard() ? groove_->paste() : ed->paste()); },
       [this, ed] { return groove_->hasClipboard() || ed->hasClipboard(); });
  // BR22.A: held, it goes on duplicating; not whole tracks (BR25.B: their devices and plugins): one press, one copy.
  edit("arrangement.duplicate", [ed] { (void)ed->duplicateSelection(); }, anything,
       {.repeatable = true, .repeatsWhile = [ed] { return !ed->tracksPicked(); }});
  // Delete: clips or a range; with only tracks selected (a header click: no time selection) the tracks (T3.10);
  // selected breakpoints first (T3.15: one selection at a time).
  ArrangementAutomation* const au = automation_.get();
  edit("arrangement.delete",
       [this, ed, au, grooves] {
         if (grooves()) (void)groove_->clearSelected();
         else if (!au->selectedPoints().empty()) (void)au->deleteSelected();
         else (void)ed->deleteSelection();
       },
       [au, anything] { return !au->selectedPoints().empty() || anything(); });
  edit("arrangement.split", [ed] { (void)ed->splitSelection(); }, [ed] { return ed->selection().time.has_value(); });
  edit("arrangement.consolidate", [ed] { (void)ed->consolidateSelection(); }, clipsOrRange);
  edit("arrangement.loopSelection", [ed] { (void)ed->loopSelection(); }, hasTime);
  edit("arrangement.insertMidiClip", [ed] { (void)ed->insertMidiClip(); },
       [ed] { return ed->selection().time.has_value() && !ed->selection().tracks.empty(); });
  edit("arrangement.insertTime", [ed] { (void)ed->insertTime(); }, hasTime);
  edit("arrangement.duplicateTime", [ed] { (void)ed->duplicateTime(); }, hasTime, {.repeatable = true});
  edit("arrangement.deleteTime", [ed] { (void)ed->deleteTime(); }, hasTime);
  edit("arrangement.toggleActive", [ed] { (void)ed->toggleActive(); },
       [ed] { return !ed->selection().clips.empty() || !ed->selection().tracks.empty(); });
  edit("arrangement.reverse", [ed] { (void)ed->reverseSelection(); }, clipsOrRange);  // BR.E: R
  // SX.6: Ctrl+Space: hides / shows the clip popup of the one selected audio clip.
  edit("arrangement.clipMenu", [ed] { ed->toggleClipPopup(); },
       [this, ed] { return !ctx_.sampleZooms() && ed->popupTarget().clip.valid(); });
  // TF.1: Ctrl+Q / Ctrl+Shift+Q with MIDI clips selected (else the chords fall through).
  auto noteClips = [this, ed] {
    for (const doc::ClipRef& r : ed->selection().clips)
      if (noteClipOf(*ctx_.doc(), r)) return true;
    return false;
  };
  edit("arrangement.transform", [this] { (void)openTransform(); }, noteClips);
  edit("arrangement.transformRepeat", [this] { (void)repeatTransform(); }, noteClips);
  // T3.10 tracks. Ctrl+Shift+T / Ctrl+Alt+T are global chords (Live inserts tracks from anywhere).
  auto hasTracks = [ed] { return !ed->selection().tracks.empty(); };
  edit("track.newMidi", [ed] { (void)ed->newTrack(doc::TrackKind::Midi); }, {});
  edit("track.newAudio", [ed] { (void)ed->newTrack(doc::TrackKind::Audio); }, {});  // T5.3: Ctrl+T
  edit("track.newReturn", [ed] { (void)ed->newTrack(doc::TrackKind::Return); }, {});
  // BR22.A: S tapped solos the selected tracks from any view (held, it resizes blocks: ProjectPatchView::kResizeKey).
  edit("track.solo", [ed] { (void)ed->soloSelection(); }, [ed] { return !ed->soloTargets().empty(); }, {.onTap = true});
  edit("track.group", [ed] { (void)ed->groupSelection(); }, hasTracks);
  edit("track.ungroup", [ed] { (void)ed->ungroupSelection(); }, [this, ed] {
    for (doc::TrackId id : ed->selection().tracks)
      if (const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), id); t && t->kind == doc::TrackKind::Group) return true;
    return false;
  });
  edit("arrangement.rename", [ed] { (void)ed->renameSelection(); }, hasTracks);
  // T3.x-fix-look: arrow keys (Live): Left / Right move the insert marker by a grid cell, Up / Down select the track
  // above / below (Shift extends the selection). T4.16b: with clips selected (not a range) Left / Right move them by
  // a grid cell instead, Alt+Left / Right off the grid; Shift+Left / Right move the time selection's end; Esc drops
  // the clip / time / breakpoint selection.
  // T4.17: selected breakpoints first (one selection at a time), then clips, then the marker.
  auto points = [au] { return !au->selectedPoints().empty(); };
  edit("arrangement.markerLeft", [ed, au] {
    if (!au->selectedPoints().empty()) (void)au->nudgeSelected(-1, 0.0);
    else ed->clipsNudgeable() ? (void)ed->nudgeClips(-1) : ed->nudgeMarker(-1);
  }, {});
  edit("arrangement.markerRight", [ed, au] {
    if (!au->selectedPoints().empty()) (void)au->nudgeSelected(1, 0.0);
    else ed->clipsNudgeable() ? (void)ed->nudgeClips(1) : ed->nudgeMarker(1);
  }, {});
  edit("arrangement.nudgeFineLeft", [ed] { (void)ed->nudgeClipsFine(-1); }, [ed] { return ed->clipsNudgeable(); });
  edit("arrangement.nudgeFineRight", [ed] { (void)ed->nudgeClipsFine(1); }, [ed] { return ed->clipsNudgeable(); });
  edit("arrangement.pointsUpFine", [au] { (void)au->nudgeSelected(0, 0.1); }, points);
  edit("arrangement.pointsDownFine", [au] { (void)au->nudgeSelected(0, -0.1); }, points);
  edit("arrangement.extendLeft", [ed] { ed->extendTime(-1); }, {});
  edit("arrangement.extendRight", [ed] { ed->extendTime(1); }, {});
  // SX.6: with the clip popup shown, Esc first dismisses it (the selection stays).
  edit("arrangement.deselect",
       [ed, au, cp = comper_.get()] {
         if (ed->dismissClipPopup()) return;
         au->clearSelection();
         cp->clearSelection();  // T6.10
         (void)ed->deselect();
       },
       [ed, au, cp = comper_.get()] {
         return ed->clipPopupShown() || au->hasSelection() || cp->selection().has_value() || !ed->selection().clips.empty() ||
                ed->selection().time.has_value();
       });
  // T4.17: with clips selected, Up / Down move them to the neighbouring track that takes them (Live).
  // T6.10: with a comp selection, Up / Down comp its range from the take above / below.
  arrangement::Comper* const cp = comper_.get();
  edit("arrangement.trackUp", [ed, au, cp] {
    if (!au->selectedPoints().empty()) (void)au->nudgeSelected(0, 1.0);  // T4.17: the selected breakpoints' value
    else if (cp->selection()) (void)cp->step(-1);
    else ed->clipsNudgeable() ? (void)ed->moveClipsRows(-1) : ed->stepTrack(-1);
  }, {});
  edit("arrangement.trackDown", [ed, au, cp] {
    if (!au->selectedPoints().empty()) (void)au->nudgeSelected(0, -1.0);
    else if (cp->selection()) (void)cp->step(1);
    else ed->clipsNudgeable() ? (void)ed->moveClipsRows(1) : ed->stepTrack(1);
  }, {});
  edit("arrangement.markerHome", [ed] { ed->markerTo(false); }, {});  // T4.17
  edit("arrangement.markerEnd", [ed] { ed->markerTo(true); }, {});
  // T3.15: A toggles automation mode (Live).
  edit("arrangement.toggleAutomationMode", [au] { au->setMode(!au->mode()); }, {});
  // GU2.1: G opens the groove window on the selection (again: closes it).
  edit("arrangement.openGroove", [this] { groove_->toggle(); }, {});
  // GU3: the groove lines stay on the rows without the window (View menu).
  edit("arrangement.toggleGrooveMode", [this] { setGrooveMode(!groove_->kept()); }, {});
}

// --- editing (T3.9: arrangement::Editor, editing.cpp) ----------------------------------------------------

const ArrangementView::Selection& ArrangementView::selection() const noexcept { return editor_->selection(); }
void ArrangementView::setSelection(Selection s, bool showInClipView) { editor_->setSelection(std::move(s), showInClipView); }
void ArrangementView::selectClips(std::span<const doc::ClipRef> clips, bool showInClipView) {
  editor_->setSelection(editor_->selectionOfClips({clips.begin(), clips.end()}), showInClipView);
}
void ArrangementView::clearSelection() { editor_->setSelection({}, false); }
bool ArrangementView::clipSelected(doc::ClipId id) const noexcept { return editor_->selected(id); }
bool ArrangementView::dragging() const noexcept { return editor_->dragging(); }
bool ArrangementView::deleteSelection() { return editor_->deleteSelection(); }
bool ArrangementView::copySelection() { return editor_->copySelection(); }
bool ArrangementView::cutSelection() { return editor_->cutSelection(); }
bool ArrangementView::paste() { return editor_->paste(); }
bool ArrangementView::duplicateSelection() { return editor_->duplicateSelection(); }
bool ArrangementView::splitSelection() { return editor_->splitSelection(); }
bool ArrangementView::consolidateSelection() { return editor_->consolidateSelection(); }
bool ArrangementView::insertMidiClip() { return editor_->insertMidiClip(); }
bool ArrangementView::insertTime() { return editor_->insertTime(); }
bool ArrangementView::duplicateTime() { return editor_->duplicateTime(); }
bool ArrangementView::deleteTime() { return editor_->deleteTime(); }
bool ArrangementView::loopSelection() { return editor_->loopSelection(); }
bool ArrangementView::toggleActive() { return editor_->toggleActive(); }
void ArrangementView::selectTrack(doc::TrackId id, Mods mods, bool takeFocus) {
  comper_->clearSelection();  // T6.10: a header click ends comping (Up / Down step the tracks again)
  automation_->clearSelection();  // one selection at a time: Delete, Ctrl+D, Ctrl+C and Ctrl+X are the tracks' now
  editor_->selectTrack(id, mods, takeFocus);
}
bool ArrangementView::newTrack(doc::TrackKind kind) { return editor_->newTrack(kind); }
bool ArrangementView::groupSelection() { return editor_->groupSelection(); }
bool ArrangementView::ungroupSelection() { return editor_->ungroupSelection(); }
bool ArrangementView::deleteTracks() { return editor_->deleteTracks(); }
bool ArrangementView::renameSelection() { return editor_->renameSelection(); }
bool ArrangementView::setTracksColour(doc::Colour c) { return editor_->setTracksColour(c); }
Menu* ArrangementView::openTrackMenu(doc::TrackId id, Vec2 at) { return editor_->openTrackMenu(id, at); }
Widget* ArrangementView::openColourPicker(Vec2 at) { return editor_->openColourPicker(at); }
void ArrangementView::selectAll() { editor_->selectAll(); }
bool ArrangementView::hasClipboard() const noexcept { return editor_->hasClipboard(); }
Menu* ArrangementView::openContextMenu(Vec2 at) { return editor_->openContextMenu(at); }

std::optional<Vec2> ArrangementView::contextMenuPoint() const {
  const IRect area = rect();
  const Selection& s = selection();
  if (!s.clips.empty()) {
    const IRect r = clipRect(s.clips.front());
    if (r.w > 0 && r.h > 0) {
      const Vec2 p{static_cast<float>(r.x) + std::min(6.0f, static_cast<float>(r.w) * 0.5f),
                   static_cast<float>(r.y) + std::min(7.0f, static_cast<float>(r.h) * 0.5f)};
      if (area.contains(p)) return p;
    }
  }
  for (const doc::TrackId t : s.tracks)
    if (const TrackHeader* h = header(t); h != nullptr && h->visible()) {
      const IRect r = h->titleRect();
      const Vec2 p{static_cast<float>(r.x) + static_cast<float>(r.w) * 0.5f, static_cast<float>(r.y) + static_cast<float>(r.h) * 0.5f};
      if (r.w > 0 && area.contains(p)) return p;
      break;
    }
  return std::nullopt;
}

IRect ArrangementView::clipRect(const doc::ClipRef& ref) const noexcept {
  const int32_t row = [&] {
    for (size_t i = 0; i < model_->rows.size(); ++i)
      if (model_->rows[i].id == ref.track) return static_cast<int32_t>(i);
    return -1;
  }();
  if (row < 0) return {};
  const doc::Track& t = *model_->rows[static_cast<size_t>(row)].track;
  const int32_t i = doc::findClipIndex(t, ref.clip);
  if (i < 0) return {};
  const doc::ClipSlot& c = t.clips[static_cast<size_t>(i)];
  return editor_->playedClipBox(row, c);
}

Rect ArrangementView::audioHandleRect(const doc::ClipRef& ref, AudioHandle which) const noexcept {
  int32_t row = -1;
  for (size_t i = 0; i < model_->rows.size(); ++i)
    if (model_->rows[i].id == ref.track) row = static_cast<int32_t>(i);
  if (row < 0) return {};
  const doc::Track& t = *model_->rows[static_cast<size_t>(row)].track;
  const int32_t i = doc::findClipIndex(t, ref.clip);
  if (i < 0 || !t.clips[static_cast<size_t>(i)].audio) return {};
  const doc::AudioClip& a = *t.clips[static_cast<size_t>(i)].audio;
  const UiScale s = tree() ? tree()->uiScale() : UiScale{};
  const IRect lane = rowLaneRect(row);
  const TimeWarp groove = model_->trackWarp(ref.track);  // GR.13: the clip where its track's groove draws it
  const float x0 = std::round(xOfTick(static_cast<double>(groove.fwd(a.start))));
  const float x1 = std::max(x0 + 1.0f, std::round(xOfTick(static_cast<double>(groove.fwd(a.start + a.length)))));
  const float top = static_cast<float>(lane.y + 1), bottom = static_cast<float>(lane.bottom() - 1);
  const float titleB = std::min(bottom, top + static_cast<float>(s.px(arrangement_metrics::kClipTitleHeight)));
  const arrangement::AudioHandleRects h = arrangement::audioHandles(a, x0, x1, titleB, bottom - 1.0f, devicePxPerTick(), s.factor);
  if (!h.show) return {};
  return which == AudioHandle::FadeIn ? h.fadeIn : which == AudioHandle::FadeOut ? h.fadeOut : h.gain;
}

namespace {
// The row and slot of an audio clip (false: not an audio clip on a row).
bool audioSlot(const arrangement::Model& m, const doc::ClipRef& ref, size_t& row, size_t& slot) {
  for (size_t i = 0; i < m.rows.size(); ++i) {
    if (m.rows[i].id != ref.track || m.rows[i].group) continue;
    const int32_t j = doc::findClipIndex(*m.rows[i].track, ref.clip);
    if (j < 0 || !m.rows[i].track->clips[static_cast<size_t>(j)].audio) return false;
    row = i;
    slot = static_cast<size_t>(j);
    return true;
  }
  return false;
}
}  // namespace

double ArrangementView::audioEnvelopeAt(const doc::ClipRef& ref, double t) const {
  size_t row = 0, slot = 0;
  if (!model_->shown || !audioSlot(*model_, ref, row, slot)) return std::nan("");
  const ArrangementRow& r = model_->rows[row];
  const doc::AudioClip& c = *r.track->clips[slot].audio;
  if (t < static_cast<double>(c.start) || t >= static_cast<double>(doc::clipEnd(c))) return std::nan("");
  return arrangement::laneAudioEnvelope(*model_, r, r.track->clips, slot, model_->shown->timeline->tempoMap).at(t);
}

double ArrangementView::audioDrawnFrameAt(const doc::ClipRef& ref, double t) const {
  size_t row = 0, slot = 0;
  if (!model_->shown || !audioSlot(*model_, ref, row, slot)) return std::nan("");
  const ArrangementRow& r = model_->rows[row];
  const doc::AudioClipPtr& c = r.track->clips[slot].audio;
  const arrangement::AudioLayout& L = model_->audioLayout(r, c);
  // The piece over a narrow window around t at a fine scale (1 px per tick), interpolated as drawWaveform reads it.
  // GR.13: as played (the clip's drawn span, its content through the clip's warp).
  const doc::AudioClip& dc = L.shown();
  const double k = 1.0, x = (t - static_cast<double>(L.playStart)) * k;
  double out = std::nan("");
  arrangement::forEachPlayedPiece(dc, L, k, x - 0.5, x + 0.5, [&](double a, double b, auto&& g) {
    arrangement::forEachAudioPiece(dc, L, *L.tempo, k, a, b, g);
  }, [&](const arrangement::AudioPiece& p) {
    if (x < p.xa || x >= p.xb || !(p.xb > p.xa)) return;
    const double u = (x - p.xa) / (p.xb - p.xa);
    out = !p.reverse ? p.fa + (p.fb - p.fa) * u : p.fb - (p.fb - p.fa) * u;
  });
  return out;
}

ui::RadialMenu* ArrangementView::clipMenu() const noexcept { return editor_->clipMenu(); }
bool ArrangementView::clipPopupShown() const noexcept { return editor_->clipPopupShown(); }
bool ArrangementView::dismissClipPopup() { return editor_->dismissClipPopup(); }
void ArrangementView::syncClipPopup() { editor_->syncClipPopup(); }
// GR.8: the groove strip (src/arrangement/groove_strip.h).
bool ArrangementView::grooveStripOpen() const noexcept { return groove_->open(); }
bool ArrangementView::grooveMode() const noexcept { return groove_->mode(); }
void ArrangementView::setGrooveMode(bool on) { groove_->keep(on); }
Vec2 ArrangementView::grooveRowNodePos(doc::TrackId track, Ticks cycleStart, int node) const {
  return grooveOverlay_->nodePos(track, cycleStart, node);
}
Rect ArrangementView::grooveChipRect() const { return ruler_->grooveChipRect(); }
Rect ArrangementView::grooveBracketRect(Ticks start) const {
  for (const arrangement::GrooveStrip::Mark& m : groove_->rulerMarks())
    if (m.range.start == start) return ruler_->grooveBracketRect(m);
  return {};
}
Vec2 ArrangementView::grooveNodePos(Ticks cycle, int node) const {
  return groove_->window() != nullptr ? groove_->window()->curve().nodePos(cycle, node) : Vec2{};
}

bool ArrangementView::rulerEditing() const noexcept { return ruler_ != nullptr && ruler_->editing(); }

ArrangementView::ClipHover ArrangementView::clipHover() const noexcept {
  const arrangement::Editor::HoverPart& h = editor_->hoverPart();
  return {h.ref, h.zone};
}

// SP.1: the sample picker at device point `at`: over a lane, a placement lands there (the track and the snapped time a
// drop at `at` would take: FileDrop::spotAt); elsewhere on the selected track at the insert marker. BR.X: `atPointer`
// false (the pointer is not over the view: `at` only places the panel) — always the insert marker.
SamplePicker* ArrangementView::openSamplePicker(ui::Vec2 at, bool atPointer) {
  SamplePickerOptions o;
  if (atPointer && lanesViewport().contains(at))
    if (const auto spot = arrangement::FileDrop::spotAt(*this, surfaces_->own(), at); spot && spot->spot.track.valid())
      o.where = SamplePlace{spot->spot.track, spot->at};
  o.onPlaced = [this, alive = std::weak_ptr<char>(pickerLife_)](const std::vector<doc::ClipRef>& made) {
    if (alive.lock() && !made.empty()) selectClips(made, true);  // as a drop selects what it made
  };
  return views::openSamplePicker(*this, at, ctx_, std::move(o));
}

bool ArrangementView::onKeyAtPointer(const KeyEvent& e) {
  if (e.key != key::kTab || (e.mods & mod::kChordMask) != mod::kNone) return false;
  if (const Widget* f = tree()->focus(); f != this && (f == nullptr || !isAncestorOf(*f))) tree()->setFocus(this);
  return onKey(e);
}

bool ArrangementView::onKey(const KeyEvent& e) {
  // T4.16b: a modifier pressed or released with the pointer still changes what a press would do (Alt over a segment
  // curves it): the lanes' hover and cursor follow. Not consumed (the keymap ignores lone modifiers anyway).
  if (isModifierKey(e.key)) lanes_->modsChanged(drag::modsAfterKey(e));
  // SP.1: Tab opens the sample picker at the pointer (the Tab menu of the circuit / patch views, for samples). Not with
  // a text field focused (a track's rename: plain Tab moves the focus there, UiTree::dispatchKey), not during a drag.
  if (e.down && e.key == key::kTab && (e.mods & mod::kChordMask) == mod::kNone && tree() != nullptr) {
    const Widget* f = tree()->focus();
    if ((f == nullptr || !f->acceptsTextInput()) && !tree()->captured()) {
      const Vec2 p = tree()->pointerPos();
      const IRect r = rect();
      // The pointer outside the arrangement (the keyboard came here another way): the panel at the view's upper left,
      // placing on the selected track at the insert marker (BR.X: not on whatever lane that point happens to be over).
      const bool inside = r.contains(p);
      const Vec2 at = inside ? p : Vec2{static_cast<float>(r.x + r.w / 4), static_cast<float>(r.y + r.h / 4)};
      return openSamplePicker(at, inside) != nullptr;
    }
  }
  if (e.down && e.key == key::kEscape && groove_->editor.dragging() && groove_->escape()) {  // GR.8: a node drag
    grooveOverlay_->dragEnded();  // GR.14: (on a row)
    if (tree() && tree()->captured()) tree()->releaseCapture();
    return true;
  }
  if (e.down && e.key == key::kEscape && ruler_->cancelDrag()) {
    if (tree() && tree()->captured()) tree()->releaseCapture();
    editor_->dragStateChanged();  // SX.6: the clip popup comes back
    return true;
  }
  if (e.down && e.key == key::kEscape && automation_->dragging()) {
    automation_->abortDrag();
    if (tree() && tree()->captured()) tree()->releaseCapture();
    editor_->dragStateChanged();  // SX.6: the clip popup comes back
    return true;
  }
  if (e.down && e.key == key::kEscape && comper_->dragging()) {  // T6.10: a swipe
    comper_->abortDrag();
    if (tree() && tree()->captured()) tree()->releaseCapture();
    editor_->dragStateChanged();  // SX.6: the clip popup comes back
    return true;
  }
  if (e.down && e.key == key::kEscape && editor_->draggingTracks()) {  // BR23.A
    editor_->cancelTrackDrag();
    if (tree() && tree()->captured()) tree()->releaseCapture();
    return true;
  }
  if (e.down && e.key == key::kEscape && editor_->dragging()) {
    editor_->abortDrag();
    if (tree() && tree()->captured()) tree()->releaseCapture();
    editor_->dragStateChanged();  // SX.6: the clip popup comes back
    return true;
  }
  if (e.down && e.key == key::kEscape && groove_->escape()) return true;  // GU2.1: the groove window closes (then Esc deselects)
  return false;
}

// --- document and view-state changes --------------------------------------------------------------------

// FZ.3: one poll of the freeze statuses after `delay` s (none while one is pending; nothing without a freeze source).
void ArrangementView::scheduleFreezePoll(double delay) {
  if (freezeTimer_ == 0 && ctx_.hasFreezeSource()) freezeTimer_ = requestTimer(delay);
}

void ArrangementView::onDocument(const doc::StoreEvent& e) {
  // FZ.3: a structural change may freeze or unfreeze a track: its status is read at the next poll (after the playback
  // link, which listens after the views, planned its render).
  if (e.kind == doc::StoreEventKind::Reset || e.changes.structural()) scheduleFreezePoll(0.0);
  // BR.Z: a session's commit is a document change: the overlay it replaces goes with it (same repaint), whoever
  // asked the port for the playhead that ended the session.
  if (recording_.active) readRecording();
  if (e.kind == doc::StoreEventKind::Reset) {
    model_->clear();
    zoomStack_.clear();
    timeSelection_.reset();
    automation_->documentReset();
  }
  groove_->afterDocumentChange();  // GR.8: closes when its region is gone
  // T3.x-fix-paint (M3 review M12a): a mixer value change (volume, pan, sends, solo: a Param event per frame of a drag)
  // changes no row, lane or tuning: only the edited tracks' nodes (and their groups') are new. Repoint the rows and
  // rebind just those headers, instead of rebuilding every row and rebinding every header and strip (O(tracks) per
  // drag frame: 93 µs at 256 tracks before).
  if (e.kind != doc::StoreEventKind::Reset && e.changes.paramOnly() && !e.changes.params.empty() && e.changes.tunings.empty() &&
      std::all_of(e.changes.params.begin(), e.changes.params.end(), [](const doc::ParamRef& r) {
        return r.kind == doc::ParamKind::TrackVolume || r.kind == doc::ParamKind::TrackPan || r.kind == doc::ParamKind::TrackSolo ||
               r.kind == doc::ParamKind::TrackSend;
      })) {
    rebindTrackNodes();
    automation_->afterDocumentChange();
    return;
  }
  // OPT B1 / B2: likewise a step of a device's knob, a cable's amount or a module's own param, and an edit of a module's data
  // (a wavetable being drawn, a keyframe): nothing of it is in a row, a lane or a clip. The knob steps rebuilt every row and
  // bound every header and strip, the data edits repainted the whole view as well, also under a circuit over all of it.
  if (e.kind != doc::StoreEventKind::Reset && !e.changes.has(doc::kChangeMeta) &&
      (e.changes.metaDataOnly() ||
       (e.changes.paramOnly() && !e.changes.params.empty() && e.changes.tunings.empty() &&
        std::all_of(e.changes.params.begin(), e.changes.params.end(), [](const doc::ParamRef& r) {
          return r.kind == doc::ParamKind::DeviceParam || r.kind == doc::ParamKind::WireAmount || r.kind == doc::ParamKind::MetaParam;
        })))) {
    rebindTrackNodes();
    automation_->afterDocumentChange();
    editor_->afterDocumentChange(e);
    comper_->afterDocumentChange();
    return;
  }
  // SW.6 (SW-A-30): a clip-content change (a roll live-drag frame, a trim, a fade or gain drag, a clip added or moved)
  // keeps every row, take lane and automation lane: repoint the edited tracks' rows and repaint the lanes, instead of
  // rebuilding every row and re-syncing every header (O(tracks) and a layout pass per drag frame).
  if (e.kind != doc::StoreEventKind::Reset && e.changes.sequenceOnly() && !e.changes.clips.empty() &&
      e.changes.lanes.empty() && e.changes.tunings.empty() && e.changes.locators.empty() && e.changes.devices.empty() &&
      e.changes.wires.empty() && repointClipRows(*e.before)) {
    automation_->afterDocumentChange();
    editor_->afterDocumentChange(e);
    comper_->afterDocumentChange();
    return;
  }
  // T3.10: mixer edits (volume, pan, sends, solo: Param) and header-only Meta edits (track names, colours, arm) do
  // not change what the lanes, ruler or overview show: rebind the rows and headers (whose widgets repaint what
  // changed) without repainting the view. A mute changes the clips' look (muted tracks draw inactive): full repaint.
  const doc::ChangeSet& c = e.changes;
  bool lanesUnchanged = false;
  bool automationOnly = false;
  if (e.kind != doc::StoreEventKind::Reset && !c.empty()) {
    if (c.automationOnly()) {
      // T3.15: breakpoints of existing lanes: only the bands showing those lanes repaint.
      lanesUnchanged = automationOnly = true;
    } else if (c.paramOnly()) {
      // AQ.21: a tuning's param (a MOS generator, the equave, the stretch) moves the notes' previews and the audio clips
      // transposed in steps.
      lanesUnchanged = c.tunings.empty() && std::none_of(c.params.begin(), c.params.end(),
                                                         [](const doc::ParamRef& r) { return r.kind == doc::ParamKind::TrackMute; });
    } else if (c.metaOnly()) {
      lanesUnchanged = c.clips.empty() && c.locators.empty() && c.tunings.empty() && c.lanes.empty();
    }
  }
  // GL.7: breakpoints of a groove's lanes move the warped clips (the groove compile samples them): everything repaints.
  const uint64_t regionGen = model_->regionGeneration();
  rebuildRows(lanesUnchanged);
  automation_->afterDocumentChange();
  if (automationOnly && model_->regionGeneration() != regionGen) {
    automationOnly = false;
    invalidateArrange();
  }
  if (automationOnly) automation_->damageLanes(c.lanes);
  editor_->afterDocumentChange(e);
  comper_->afterDocumentChange();
}

void ArrangementView::onViewChange(uint32_t bits) {
  if (bits & view_change::kTimeWindow) applyTimeWindow();  // TL.1: zoomed or scrolled here or in the project patch view
  if (bits & view_change::kTransport) refreshTransport();
  if ((bits & view_change::kPrefs) && editor_) editor_->syncClipPopup();  // ZW.1: the popup or the sample window
  if (bits & view_change::kGrid) {
    reportResolvedGrid();  // GZ.1: the control bar has the new step at once, not at the next zoom
    lanes_->markDirty();
    ruler_->markDirty();
    if (bottom_->childCount()) bottom_->child(0).markDirty();  // AQ.21: the pinned returns and master show the grid too
    if (groove_) groove_->refresh();  // GL.4: a track's groove layer may have switched (the circuit, the roll): the header
  }
  // T5.6: an overview arrived or grew, or a sample was found / lost (the missing overlay): the audio clips repaint.
  if (bits & (view_change::kWaveforms | view_change::kSamples)) lanes_->markDirty();
  if ((bits & view_change::kSamples) && std::exchange(samplesRewritten_, ctx_.samplesRewritten()) != ctx_.samplesRewritten())
    model_->dropAudioLayouts();  // BR25: their tiles are of what was in the file before, and nothing in the song says so
  if (bits & view_change::kKeyboard) syncHeaders();  // KB.1: the auto-armed track's arm button
  if (bits & view_change::kFreeze) {  // FZ.3: a frozen track's render status: its header's badge, progress, error
    syncHeaders();
    if (ctx_.freezeBusy()) scheduleFreezePoll(0.1);
  }
  if (bits & view_change::kShowAutomation)  // T4.18: a knob's "Show Automation"
    if (const auto r = ctx_.takeShowAutomation()) {
      if (r->reveal) automation_->showParam(r->track, r->param);
      else automation_->touchParam(r->track, r->param);  // PB.7: a plugin's own gesture (the last touched param)
    }
  if (bits & view_change::kAutomation) {
    // T3.15: overridden envelopes turn grey, the LEDs too; "Re-enable Automation" shows while any is overridden.
    automation_->damageAll();
    syncHeaders();
    if (reenable_->visible() != ctx_.anyAutomationOverridden()) {
      reenable_->setVisible(ctx_.anyAutomationOverridden());
      invalidateArrange();
      rulerCorner_->markDirty();
    }
  }
}

// Flattens the track tree into rows (members of folded groups are skipped), with device-px positions from the
// view state's heights (logical px; 0 = the default). Headers are rebound by index.
void ArrangementView::rebuildRows(bool lanesUnchanged) {
  Model& m = *model_;
  const bool docChanged = m.shown != ctx_.doc();
  m.shown = ctx_.doc();
  ++m.stats.rowRebuilds;
  const doc::Project& p = *m.shown;
  const UiScale s = tree() ? tree()->uiScale() : UiScale{};
  rowsScale_ = s.factor;
  const doc::ViewState& vs = ctx_.store().view();
  const doc::TuningSlot* projectSlot = p.tunings ? doc::defaultTuningOf(p) : nullptr;  // TU.3: the explicit default
  const doc::TuningDef* projectDef = projectSlot ? &projectSlot->def : nullptr;

  m.rows.clear();
  // T3.15: every lane of the project by parameter, then the lanes shown under each row.
  m.laneIndex.clear();
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    for (const doc::LanePtr& l : t.lanes) m.laneIndex.push_back({l->param, t.id, l.get()});
  });
  std::sort(m.laneIndex.begin(), m.laneIndex.end(), [](const Model::LaneEntry& a, const Model::LaneEntry& b) { return a.param < b.param; });
  m.laneRows.clear();
  m.takeRows.clear();
  for (RowPanel& rp : rowPanels_) rp.y = rp.h = 0;
  std::vector<doc::ParamRef> laneParams;
  double cum = 0.0;  // logical px
  size_t clipCount = 0;
  struct Walk {
    ArrangementView& v;
    const doc::Project& p;
    const doc::ViewState& vs;
    const UiScale& s;
    std::vector<ArrangementRow>& rows;
    double& cum;
    size_t& clipCount;
    Model& m;
    std::vector<doc::ParamRef>& laneParams;
    void operator()(const std::vector<doc::TrackPtr>& list, int32_t parent, uint16_t depth, const doc::TuningDef* inherited) {
      for (const doc::TrackPtr& t : list) {
        clipCount += t->clips.size();
        for (const doc::TakeLanePtr& l : t->takes) clipCount += l->clips.size();
        const auto it = vs.tracks.find(t->id);
        const doc::TrackView tv = it != vs.tracks.end() ? it->second : doc::TrackView{};
        ArrangementRow r;
        r.id = t->id;
        r.track = t.get();
        r.parent = parent;
        r.depth = depth;
        r.group = t->kind == doc::TrackKind::Group;
        r.tuning = assignmentDef(p, t->tuning, inherited);
        const RowHeights rh = v.rowHeights(p, *t);
        const double h = tv.height > 0 ? std::max<double>(tv.height, rh.least) : rh.normal;
        r.y = s.px(static_cast<float>(cum));
        cum += h;
        r.h = s.px(static_cast<float>(cum)) - r.y;
        // T6.10: the take lanes (unless folded: TrackView::folded of a MIDI / audio track), then the automation lanes.
        r.folded = r.group ? tv.folded : (!t->takes.empty() && tv.folded);
        r.firstTake = static_cast<uint32_t>(m.takeRows.size());
        if (!r.group && !r.folded)
          for (size_t k = 0; k < t->takes.size(); ++k) {
            TakeLaneRow tr;
            tr.track = t->id;
            tr.row = static_cast<int32_t>(rows.size());
            tr.index = static_cast<uint32_t>(k);
            tr.lane = t->takes[k]->id;
            tr.take = t->takes[k].get();
            tr.y = s.px(static_cast<float>(cum));
            cum += am::kTakeLaneHeight;
            tr.h = s.px(static_cast<float>(cum)) - tr.y;
            m.takeRows.push_back(tr);
          }
        r.takeCount = static_cast<uint32_t>(m.takeRows.size()) - r.firstTake;
        r.takesH = s.px(static_cast<float>(cum)) - (r.y + r.h);
        // T3.15: the automation lanes shown under the track.
        v.automation_->lanesFor(p, *t, laneParams);
        r.firstLane = static_cast<uint32_t>(m.laneRows.size());
        for (size_t k = 0; k < laneParams.size(); ++k) {
          AutomationLaneRow lr;
          lr.track = t->id;
          lr.row = static_cast<int32_t>(rows.size());
          lr.index = static_cast<uint32_t>(k);
          lr.param = laneParams[k];
          const LaneLookup l = m.lane(lr.param);
          lr.owner = l.owner;
          lr.lane = l.lane;
          lr.y = s.px(static_cast<float>(cum));
          cum += v.automation_->laneHeight(t->id, lr.param);
          lr.h = s.px(static_cast<float>(cum)) - lr.y;
          m.laneRows.push_back(lr);
        }
        r.laneCount = static_cast<uint32_t>(laneParams.size());
        for (RowPanel& rp : v.rowPanels_)  // CI.1: the widget under the track, below its lanes
          if (rp.track == t->id) {
            rp.y = s.px(static_cast<float>(cum));
            cum += static_cast<double>(rp.height);
            rp.h = s.px(static_cast<float>(cum)) - rp.y;
          }
        r.lanesH = s.px(static_cast<float>(cum)) - (r.y + r.h);
        rows.push_back(r);
        const auto index = static_cast<int32_t>(rows.size() - 1);
        if (r.group && !r.folded) (*this)(t->children, index, static_cast<uint16_t>(depth + 1), r.tuning);
        else if (r.group) countHidden(t->children);
      }
    }
    void countHidden(const std::vector<doc::TrackPtr>& list) {
      for (const doc::TrackPtr& t : list) {
        clipCount += t->clips.size();
        for (const doc::TakeLanePtr& l : t->takes) clipCount += l->clips.size();
        countHidden(t->children);
      }
    }
  } walk{*this, p, vs, s, m.rows, cum, clipCount, m, laneParams};
  walk(p.tracks, -1, 0, projectDef);
  m.contentHeight = s.px(static_cast<float>(cum));
  for (RowPanel& rp : rowPanels_) rp.widget->setVisible(rp.h > 0);

  // T3.10: the returns and the master, pinned at the bottom (their own y origin).
  m.bottomRows.clear();
  double bcum = 0.0;
  auto addBottom = [&](const doc::Track& t) {
    const auto it = vs.tracks.find(t.id);
    const int32_t vh = it != vs.tracks.end() ? it->second.height : 0;
    const RowHeights rh = rowHeights(p, t);
    const double h = vh > 0 ? std::clamp<double>(vh, rh.least, std::max(rh.least, am::kMaxTrackHeight)) : rh.normal;
    ArrangementRow r;
    r.id = t.id;
    r.track = &t;
    r.bottom = true;
    r.y = s.px(static_cast<float>(bcum));
    bcum += h;
    r.h = s.px(static_cast<float>(bcum)) - r.y;
    m.bottomRows.push_back(r);
  };
  for (const doc::TrackPtr& t : p.returns) addBottom(*t);
  if (p.master) addBottom(*p.master);
  const int32_t bottomH = s.px(static_cast<float>(bcum));
  const bool bottomResized = bottomH != m.bottomHeight;
  m.bottomHeight = bottomH;
  if (lanesUnchanged && !bottomResized) {
    // Same rows, new track pointers (an edited track is a new node): rebind the headers only.
    syncHeaders();
    return;
  }
  if (docChanged || m.songEnd == 0) {
    Ticks end = 8 * kTicksPerWhole;
    doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
      if (!t.clips.empty()) end = std::max(end, model_->clips(t).maxEnd.back());
      for (const doc::TakeLanePtr& l : t.takes)  // T6.10: takes reach as far as they go
        if (!l->clips.empty()) end = std::max(end, model_->clips(*l).maxEnd.back());
    });
    end = std::max(end, p.loop.end);
    if (p.locators && !p.locators->empty()) end = std::max(end, p.locators->back().tick);
    m.songEnd = end;
  }
  if (docChanged) m.afterDocumentChange(clipCount);

  syncHeaders();
  overview_->invalidateCache();
  stack_->invalidateLayout();
  stack_->invalidateArrange();
  bottom_->invalidateArrange();
  invalidateArrange();  // the pinned area's height follows its rows
  markDirty();
}

void ArrangementView::rebindTrackNodes(std::vector<size_t>* changedRows) {
  Model& m = *model_;
  m.shown = ctx_.doc();
  const doc::Project& p = *m.shown;
  // The rows are the flattened tree (folded groups skip their members) and a Param change keeps its shape: walk it in
  // the same order and repoint every row whose track node is new.
  size_t i = 0;
  bool shapeOk = true;
  auto walk = [&](auto&& self, const std::vector<doc::TrackPtr>& list) -> void {
    for (const doc::TrackPtr& t : list) {
      if (!shapeOk) return;
      if (i >= m.rows.size() || m.rows[i].id != t->id) {
        shapeOk = false;
        return;
      }
      ArrangementRow& r = m.rows[i];
      const bool changed = r.track != t.get();
      r.track = t.get();
      if (changed && changedRows != nullptr) changedRows->push_back(i);
      if (changed && i < headers_.size()) {
        headers_[i]->bind(r, m.rows);
        if (decorator_) decorator_(*headers_[i], r);
      }
      ++i;
      if (r.group && !r.folded) self(self, t->children);
    }
  };
  walk(walk, p.tracks);
  size_t b = 0;
  auto bottom = [&](const doc::Track& t) {
    if (b >= m.bottomRows.size() || m.bottomRows[b].id != t.id) {
      shapeOk = false;
      return;
    }
    ArrangementRow& r = m.bottomRows[b];
    if (r.track != &t) {
      r.track = &t;
      if (b < bottomHeaders_.size()) {
        bottomHeaders_[b]->bind(r, m.bottomRows);
        if (decorator_) decorator_(*bottomHeaders_[b], r);
      }
    }
    ++b;
  };
  for (const doc::TrackPtr& t : p.returns) bottom(*t);
  if (p.master) bottom(*p.master);
  if (!shapeOk || i != m.rows.size() || b != m.bottomRows.size()) rebuildRows(true);  // not expected: be safe
}

namespace {

// Whether the song overview draws the same for both: where the clips lie, their colours, which are active.
bool sameClipBlocks(const doc::Project& a, const doc::Project& b) {
  std::vector<const doc::Track*> was;
  doc::forEachTrack(a, [&](const doc::Track& t, const doc::Track*) { was.push_back(&t); });
  size_t i = 0;
  bool same = true;
  doc::forEachTrack(b, [&](const doc::Track& t, const doc::Track*) {
    const doc::Track* o = i < was.size() ? was[i] : nullptr;
    ++i;
    if (!same || o == &t) return;
    same = o != nullptr && o->id == t.id &&
           std::equal(o->clips.begin(), o->clips.end(), t.clips.begin(), t.clips.end(), [](const doc::ClipSlot& x, const doc::ClipSlot& y) {
             return (x.clip == y.clip && x.audio == y.audio) ||
                    (x.start() == y.start() && x.length() == y.length() && x.active() == y.active() && x.colour() == y.colour());
           });
  });
  return same && i == was.size();
}

}  // namespace

bool ArrangementView::repointClipRows(const doc::Project& before) {
  Model& m = *model_;
  const doc::Project& p = *ctx_.doc();
  // Same walk as rebindTrackNodes, but nothing is changed until the shape is known to hold: the same tracks in the
  // same order, and an edited track with take lanes falls back (its take rows point into the old node).
  size_t i = 0;
  bool shapeOk = true;
  auto check = [&](auto&& self, const std::vector<doc::TrackPtr>& list) -> void {
    for (const doc::TrackPtr& t : list) {
      if (!shapeOk) return;
      if (i >= m.rows.size() || m.rows[i].id != t->id ||
          (m.rows[i].track != t.get() && (!t->takes.empty() || m.rows[i].takeCount != 0))) {
        shapeOk = false;
        return;
      }
      const ArrangementRow& r = m.rows[i++];
      if (r.group && !r.folded) self(self, t->children);
    }
  };
  check(check, p.tracks);
  if (!shapeOk || i != m.rows.size()) return false;
  size_t b = 0;
  auto checkBottom = [&](const doc::Track& t) {
    if (b >= m.bottomRows.size() || m.bottomRows[b].id != t.id) shapeOk = false;
    ++b;
  };
  for (const doc::TrackPtr& t : p.returns) checkBottom(*t);
  if (p.master) checkBottom(*p.master);
  if (!shapeOk || b != m.bottomRows.size()) return false;
  std::vector<size_t> changed;
  rebindTrackNodes(&changed);  // repoints the rows and rebinds the edited tracks' headers (the shape holds)
  // What rebuildRows does for a new snapshot: the song's end (clips moved or resized), the model's caches.
  size_t clipCount = 0;
  Ticks end = 8 * kTicksPerWhole;
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    clipCount += t.clips.size();
    if (!t.clips.empty()) end = std::max(end, m.clips(t).maxEnd.back());
    for (const doc::TakeLanePtr& l : t.takes) {
      clipCount += l->clips.size();
      if (!l->clips.empty()) end = std::max(end, m.clips(*l).maxEnd.back());
    }
  });
  end = std::max(end, p.loop.end);
  if (p.locators && !p.locators->empty()) end = std::max(end, p.locators->back().tick);
  if (end != m.songEnd) {
    m.songEnd = end;
    invalidateArrange();  // (the scroll range)
  }
  m.afterDocumentChange(clipCount);
  ++m.stats.rowRepoints;
  // AQ.21: what the edit can have changed: the rows whose track is another node (a folded group's is, with a member's), and
  // the song overview if its blocks are others. Each frame of a note's drag painted the whole arrangement.
  if (!sameClipBlocks(before, p)) {
    overview_->invalidateCache();
    overview_->markDirty();
  }
  if (UiTree* t = tree()) {
    const IRect lv = lanesViewport();
    const int32_t top = lanes_->rect().y;
    for (const size_t r : changed)
      if (r < m.rows.size()) t->damagePart(*lanes_, intersect({lv.x, top + m.rows[r].y, lv.w, m.rows[r].h}, lv));
  }
  return true;
}

void ArrangementView::syncHeaders() {
  auto sync = [this](std::vector<TrackHeader*>& headers, Widget& host, const std::vector<ArrangementRow>& rows, const char* base) {
    while (headers.size() > rows.size()) {
      TrackHeader* h = headers.back();
      headers.pop_back();
      (void)host.removeChild(*h);
    }
    while (headers.size() < rows.size())
      headers.push_back(&host.add<TrackHeader>(base + std::to_string(headers.size()) + "]", *this));
    for (size_t i = 0; i < rows.size(); ++i) {
      headers[i]->bind(rows[i], rows);
      if (decorator_) decorator_(*headers[i], rows[i]);
    }
  };
  sync(headers_, *stack_, model_->rows, "track[");
  sync(bottomHeaders_, *bottom_, model_->bottomRows, "bottom[");
  // T3.15: one header per automation lane.
  while (laneHeaders_.size() > model_->laneRows.size()) {
    arrangement::LaneHeader* h = laneHeaders_.back();
    laneHeaders_.pop_back();
    (void)stack_->removeChild(*h);
  }
  while (laneHeaders_.size() < model_->laneRows.size())
    laneHeaders_.push_back(&stack_->add<arrangement::LaneHeader>("lane[" + std::to_string(laneHeaders_.size()) + "]", *this));
  for (size_t i = 0; i < laneHeaders_.size(); ++i) {
    const AutomationLaneRow& lr = model_->laneRows[i];
    laneHeaders_[i]->bind(lr, lr.row >= 0 ? model_->rows[static_cast<size_t>(lr.row)].depth : uint16_t{0});
  }
  // T6.10: one header per take lane.
  while (takeHeaders_.size() > model_->takeRows.size()) {
    arrangement::TakeHeader* h = takeHeaders_.back();
    takeHeaders_.pop_back();
    (void)stack_->removeChild(*h);
  }
  while (takeHeaders_.size() < model_->takeRows.size())
    takeHeaders_.push_back(&stack_->add<arrangement::TakeHeader>("take[" + std::to_string(takeHeaders_.size()) + "]", *this));
  for (size_t i = 0; i < takeHeaders_.size(); ++i) {
    const TakeLaneRow& tr = model_->takeRows[i];
    const ArrangementRow& row = model_->rows[static_cast<size_t>(tr.row)];
    takeHeaders_[i]->bind(tr, row.depth, row.track->auditionTake == tr.lane);
  }
}

TrackHeader* ArrangementView::header(doc::TrackId id) const noexcept {
  for (TrackHeader* h : headers_)
    if (h->trackId() == id) return h;
  for (TrackHeader* h : bottomHeaders_)
    if (h->trackId() == id) return h;
  return nullptr;
}

size_t ArrangementView::sendCount(doc::TrackId id) const noexcept {
  const doc::Track* t = sideWidth_ > 0.0f ? doc::findTrackPtr(*ctx_.doc(), id) : nullptr;
  if (t == nullptr || t->kind == doc::TrackKind::Master) return 0;
  return ctx_.doc()->returns.size() - (t->kind == doc::TrackKind::Return ? 1 : 0);
}

bool ArrangementView::isReturn(doc::TrackId id) const noexcept {
  const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), id);
  return t != nullptr && t->kind == doc::TrackKind::Return;
}

ArrangementView::RowHeights ArrangementView::rowHeights(const doc::Project& p, const doc::Track& t) const noexcept {
  const bool ret = t.kind == doc::TrackKind::Return, master = t.kind == doc::TrackKind::Master;
  const size_t sends = sideWidth_ > 0.0f && !master ? p.returns.size() - (ret ? 1 : 0) : 0;
  const float lines = mixer_metrics::headerSendLines(sends) * am::kHeaderLine;
  return {(master ? am::kMasterTrackHeight : ret ? am::kReturnTrackHeight : am::kTrackHeight) + lines,
          sends > 0 ? 2.0f * am::kHeaderLine + lines : am::kMinTrackHeight};
}

void ArrangementView::setTrackHeight(doc::TrackId id, float logicalPx) {
  const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), id);
  if (t == nullptr) return;
  const float least = rowHeights(*ctx_.doc(), *t).least;
  const auto h = static_cast<int32_t>(std::lround(std::clamp(logicalPx, least, std::max(least, am::kMaxTrackHeight))));
  doc::TrackView& v = ctx_.store().view().tracks[id];
  if (v.height == h) return;
  v.height = h;
  ctx_.viewStateChanged();
  rebuildRows();
}

void ArrangementView::syncHeaderSelection() {
  for (TrackHeader* h : headers_) h->syncSelected();
  for (TrackHeader* h : bottomHeaders_) h->syncSelected();
  // GR.8: the ruler's brackets include the selected tracks' regions; the strip's target choices follow them.
  ruler_->markDirty();
  if (groove_->open()) groove_->refresh();
}

float ArrangementView::trackHeight(doc::TrackId id) const noexcept {
  for (const auto* list : {&model_->rows, &model_->bottomRows})
    for (const ArrangementRow& r : *list)
      if (r.id == id) return static_cast<float>(r.h) / (tree() ? tree()->scale() : 1.0f);
  return 0.0f;
}

void ArrangementView::toggleFold(doc::TrackId id) {
  (void)doc::ops::toggleFolded(ctx_.store().view(), id);
  ctx_.viewStateChanged();
  rebuildRows();
}

void ArrangementView::setHeaderSideWidth(float logicalPx) {
  logicalPx = std::max(0.0f, logicalPx);
  if (logicalPx == sideWidth_) return;
  sideWidth_ = logicalPx;
  for (auto* list : {&headers_, &bottomHeaders_})
    for (TrackHeader* h : *list) {
      h->invalidateArrange();
      h->markDirty();
    }
  rebuildRows();  // BR22.A: the rows' heights count the sends
}

void ArrangementView::setHeaderDecorator(HeaderDecorator d) {
  decorator_ = std::move(d);
  if (decorator_) {
    for (size_t i = 0; i < headers_.size(); ++i) decorator_(*headers_[i], model_->rows[i]);
    for (size_t i = 0; i < bottomHeaders_.size(); ++i) decorator_(*bottomHeaders_[i], model_->bottomRows[i]);
  }
}

// --- layout ---------------------------------------------------------------------------------------------

void ArrangementView::arrange(LayoutPass& pass) {
  if (tree() && tree()->scale() != rowsScale_) rebuildRows();
  const IRect r = rect();
  const UiScale s(pass.scale());
  const int32_t sb = s.px(scrollbarWidth(tree()));
  const int32_t hdr = s.px(headerWidth_);
  const int32_t div = std::max(1, s.px(1.0f));
  const int32_t ovH = std::min(r.h, s.px(am::kOverviewHeight));
  const int32_t ruH = std::min(r.h - ovH, s.px(am::kRulerHeight));
  const int32_t lanesW = std::max(0, r.w - sb - hdr - div);
  // TL.1: the shared time window on this width. Shown, a new width keeps the zoom (the span follows, as the window
  // holds more or less time); hidden (the project patch view in front), the zoom follows the span the other view sets.
  if (lanesW > 0 && (lanesW != axisW_ || pass.scale() != axisScale_)) {
    axisW_ = lanesW;
    axisScale_ = pass.scale();
    if (!ctx_.timeWindowFitted() && (visible() || !(ctx_.timeWindow().span > 0.0))) {  // (BR22.L: a fitted song stays fitted)
      pinnedPpt_ = pxPerTick_;
      ctx_.setTimeWindow(originTick(), axisLogicalWidth() / pxPerTick_);
      pinnedPpt_.reset();
    } else {
      applyTimeWindow();
    }
  }
  pass.place(*overview_, {r.x, r.y, lanesW, ovH});
  pass.place(*overviewCorner_, {r.x + lanesW, r.y, r.w - lanesW, ovH});
  pass.place(*ruler_, {r.x, r.y + ovH, lanesW, ruH});
  pass.place(*rulerCorner_, {r.x + lanesW, r.y + ovH, r.w - lanesW, ruH});
  // T3.15: "Re-enable Automation" in the corner above the headers, while any automation is overridden.
  if (reenable_->visible() != ctx_.anyAutomationOverridden()) reenable_->setVisible(ctx_.anyAutomationOverridden());
  if (reenable_->visible()) {
    const int32_t m = s.px(4.0f);
    pass.place(*reenable_, {r.x + lanesW + div + m, r.y + ovH + m, std::min(s.px(150.0f), std::max(0, r.w - lanesW - div - 2 * m)),
                            std::min(s.px(16.0f), std::max(0, ruH - 2 * m))});
  }
  const int32_t topH = ruH;
  const int32_t bodyY = r.y + ovH + topH;
  const int32_t trH = std::min(std::max(0, r.h - ovH - topH), s.px(am::kTimeRulerHeight));
  const int32_t bodyH = std::max(0, r.h - ovH - topH - trH);
  // T3.10: returns + master pinned under the scrolling rows (at most kBottomMaxFraction of the body).
  const int32_t pinnedRows = model_->bottomHeight;
  const int32_t pinH = pinnedRows > 0
                           ? std::min(pinnedRows + s.px(am::kBottomGap), static_cast<int32_t>(static_cast<float>(bodyH) * am::kBottomMaxFraction))
                           : 0;
  if (bottom_->visible() != (pinH > 0)) bottom_->setVisible(pinH > 0);
  const int32_t scrollH = bodyH - pinH;
  pass.place(*scroll_, {r.x, bodyY, std::max(0, r.w - sb), scrollH});
  if (pinH > 0) pass.place(*bottom_, {r.x, bodyY + scrollH, r.w, pinH});
  pass.place(*timeRuler_, {r.x, bodyY + bodyH, lanesW, trH});
  pass.place(*timeCorner_, {r.x + lanesW, bodyY + bodyH, r.w - lanesW, trH});
  pass.place(*vscroll_, {r.right() - sb, bodyY, sb, scrollH});
}

void ArrangementView::paint(PaintContext&) {}

void ArrangementView::rowsChanged() {
  rebuildRows();
  surfaces_->damageOthers();
}

// --- the lanes as an edit surface (TX.lane-edit) ----------------------------------------------------------------

namespace arrangement {

Widget& ArrangementSurface::widget() const { return view_; }
bool ArrangementSurface::active() const { return view_.visible() && view_.tree() != nullptr; }
std::span<const ArrangementRow> ArrangementSurface::rows() const { return view_.rows(); }
int32_t ArrangementSurface::rowAt(float y) const { return view_.rowAt(y); }

// The row under y, clamped to the first / last row when y is above / below them; in a track's automation lanes
// (T3.15): that track's row.
int32_t ArrangementSurface::clampRow(float y) const {
  const auto rs = view_.rows();
  if (rs.empty()) return -1;
  const int32_t r = view_.rowAt(y);
  if (r >= 0) return r;
  const float local = y - static_cast<float>(view_.rowLaneRect(0).y - rs.front().y);
  const auto it = std::upper_bound(rs.begin(), rs.end(), local,
                                   [](float v, const ArrangementRow& row) { return v < static_cast<float>(row.y + row.h + row.lanesH); });
  if (it != rs.end() && local >= static_cast<float>(it->y)) return static_cast<int32_t>(it - rs.begin());
  return y < static_cast<float>(view_.rowLaneRect(0).y) ? 0 : static_cast<int32_t>(rs.size() - 1);
}

IRect ArrangementSurface::rowLaneRect(int32_t row) const { return view_.rowLaneRect(row); }
IRect ArrangementSurface::viewport() const { return view_.lanesViewport(); }
TimeAxis ArrangementSurface::axis(int32_t) const {
  return {static_cast<double>(view_.lanes().rect().x), view_.originTick(), view_.devicePxPerTick()};
}
double ArrangementSurface::gridPxPerTick() const { return view_.pxPerTick(); }
int32_t ArrangementSurface::clipTitleHeight(int32_t) const {
  return (view_.tree() ? view_.tree()->uiScale() : UiScale{}).px(am::kClipTitleHeight);
}
bool ArrangementSurface::zooming() const { return view_.zooming(); }
void ArrangementSurface::revealTick(Ticks t) { view_.revealTick(t); }
void ArrangementSurface::revealRow(int32_t row) { view_.revealRow(row); }
std::span<const AutomationLaneRow> ArrangementSurface::laneRows() const { return view_.laneRows(); }
IRect ArrangementSurface::laneRect(size_t i) const { return view_.laneRect(i); }
std::span<const ArrangementRow> ArrangementSurface::bottomRows() const { return view_.bottomRows(); }
IRect ArrangementSurface::pinnedRowRect(size_t i) const { return view_.pinnedRowRect(i); }
IRect ArrangementSurface::bottomRect() const { return view_.bottomRect(); }
void ArrangementSurface::damageAll() {
  view_.lanes().markDirty();
  if (const IRect b = view_.bottomRect(); !b.empty())
    if (UiTree* tr = view_.tree()) tr->damage().add(b.toRect());
}

}  // namespace arrangement

IRect ArrangementView::lanesViewport() const noexcept {
  const IRect sv = scroll_->rect();
  const IRect lr = lanes_->rect();
  return {sv.x, sv.y, lr.w, sv.h};
}

// --- axis -----------------------------------------------------------------------------------------------

double ArrangementView::devicePxPerTick() const noexcept { return pxPerTick_ * (tree() ? tree()->scale() : 1.0f); }

float ArrangementView::xOfTick(double tick) const noexcept {
  return static_cast<float>(static_cast<double>(lanes_->rect().x) + (tick - originTick()) * devicePxPerTick());
}

double ArrangementView::tickAtX(float deviceX) const noexcept {
  return originTick() + (static_cast<double>(deviceX) - static_cast<double>(lanes_->rect().x)) / devicePxPerTick();
}

TickRange ArrangementView::visibleTicks() const noexcept {
  const double w = static_cast<double>(lanes_->rect().w);
  const double o = originTick();
  return {static_cast<Ticks>(std::floor(o)), static_cast<Ticks>(std::ceil(o + w / devicePxPerTick()))};
}

Ticks ArrangementView::songEnd() const noexcept { return model_->songEnd; }

// TL.1: the lanes' width in logical px (the last layout that gave them one; before any, a nominal width so a zoom set
// before the first layout keeps its px per tick once the lanes are laid out).
double ArrangementView::axisLogicalWidth() const noexcept {
  constexpr double kNominalWidth = 1000.0;
  return axisW_ > 0 ? static_cast<double>(axisW_) / static_cast<double>(axisScale_ > 0.0f ? axisScale_ : 1.0f) : kNominalWidth;
}

void ArrangementView::setTimeView(double origin, double pxPerTick) {
  if (!std::isfinite(origin) || !std::isfinite(pxPerTick)) return;
  pxPerTick = std::clamp(pxPerTick, am::kMinPxPerTick, am::kMaxPxPerTick);
  origin = std::clamp(origin, 0.0, static_cast<double>(doc::kMaxTicks / 2));
  if (origin == originTick() && pxPerTick == pxPerTick_ && ctx_.timeWindow().span > 0.0) return;
  // TL.1: into the shared window (span = this view's width at this zoom); the notification applies it here (with the
  // exact px per tick asked for) and in the project patch view.
  pinnedPpt_ = pxPerTick;
  ctx_.setTimeWindow(origin, axisLogicalWidth() / pxPerTick);
  applyTimeWindow();  // (nothing when the notification did it: the window did not change)
  pinnedPpt_.reset();
}

void ArrangementView::applyTimeWindow() {
  const ViewContext::TimeWindow& tw = ctx_.timeWindow();
  if (!(tw.span > 0.0)) {  // BR22.L: a short or empty project was opened: the default zoom
    pxPerTick_ = am::kDefaultPxPerTick;
    if (axisW_ > 0) ctx_.setTimeWindow(0.0, axisLogicalWidth() / pxPerTick_);  // (applied by its own notification)
    return;
  }
  const double ppt = pinnedPpt_ ? *pinnedPpt_ : (axisW_ > 0 ? axisLogicalWidth() / tw.span : pxPerTick_);
  if (tw.start == appliedStart_ && ppt == pxPerTick_) return;
  const bool zoomChanged = ppt != pxPerTick_;
  appliedStart_ = tw.start;
  pxPerTick_ = ppt;
  // BR.E: a view change that is not follow's own page is the user's (zoom, scroll, Z / X, the other timeline view):
  // a page held back or due at the start gives way to it (readPlayhead then pages only from a view showing the playhead).
  if (!followPaging_) followStart_ = followHeld_ = false;
  markAxisDirty();
  if (zoomChanged) {
    reportResolvedGrid();
    // A zoom gesture lasts until kZoomSettleSeconds after its last step (dense clips skip their previews meanwhile).
    if (tree()) {
      zooming_ = true;
      if (settleTimer_) cancelTimer(settleTimer_);
      settleTimer_ = requestTimer(am::kZoomSettleSeconds);
    }
  }
}

void ArrangementView::markAxisDirty() {
  if (editor_) editor_->syncClipPopup();  // SX.6: zoomed or scrolled in time: the clip popup follows its clip
  overview_->markDirty();
  ruler_->markDirty();
  timeRuler_->markDirty();
  lanes_->markDirty();
  if (bottom_->childCount()) bottom_->child(0).markDirty();
  if (UiTree* t = tree()) t->contentMoved();
}

void ArrangementView::zoomAt(float anchorX, double factor) {
  if (!(factor > 0.0)) return;
  const double anchor = tickAtX(anchorX);
  const double z = std::clamp(pxPerTick_ * factor, am::kMinPxPerTick, am::kMaxPxPerTick);
  const double dz = z * (tree() ? tree()->scale() : 1.0f);
  setTimeView(anchor - (static_cast<double>(anchorX) - static_cast<double>(lanes_->rect().x)) / dz, z);
}

void ArrangementView::scrollByPx(double devicePx) { setTimeView(originTick() + devicePx / devicePxPerTick(), pxPerTick_); }

// CB.2 / BR.AJ: the pan drag. The costs are a scroll's: setTimeView for the time axis, the track scroll view for the rows.
bool ArrangementView::panBegin(Vec2) {
  panOn_ = true;
  panWay_ = {0, 0};
  panOrigin_ = panSetOrigin_ = originTick();
  panScrollY_ = panSetScrollY_ = scrollY();
  return true;
}

void ArrangementView::panBy(Vec2 d) {
  if (!panOn_) return;
  // The view moved under the pan (a wheel step scrolled or zoomed it): the pan goes on from there.
  if (originTick() != panSetOrigin_ || scrollY() != panSetScrollY_) {
    panWay_ = {0, 0};
    panOrigin_ = originTick();
    panScrollY_ = scrollY();
  }
  panWay_.x += d.x;
  panWay_.y += d.y;
  const double dx = static_cast<double>(panWay_.x);
  const auto dy = static_cast<int32_t>(std::lround(panWay_.y));
  if (const double origin = std::max(0.0, panOrigin_ - dx / devicePxPerTick()); origin != originTick()) setTimeView(origin, pxPerTick_);
  if (panScrollY_ - dy != scrollY()) scrollToY(panScrollY_ - dy);
  panSetOrigin_ = originTick();
  panSetScrollY_ = scrollY();
}

int32_t ArrangementView::scrollY() const noexcept { return scroll_->scrollY(); }
void ArrangementView::scrollToY(int32_t devicePx) { scroll_->scrollTo(0, devicePx); }
bool ArrangementView::scrollTracksForDrag(Vec2 pos, double dt) { return scroll_->autoScrollDrag(pos, dt, ui::kDragY); }

void ArrangementView::revealTick(Ticks t) {
  const IRect lv = lanesViewport();
  const float x = xOfTick(static_cast<double>(t));
  if (x >= static_cast<float>(lv.x) && x < static_cast<float>(lv.right())) return;
  // Put it a quarter into the view (as Live pages when the marker leaves it).
  setTimeView(static_cast<double>(t) - 0.25 * static_cast<double>(lv.w) / devicePxPerTick(), pxPerTick_);
}

void ArrangementView::revealRow(int32_t row) {
  const auto rs = rows();
  if (row < 0 || static_cast<size_t>(row) >= rs.size()) return;
  const ArrangementRow& r = rs[static_cast<size_t>(row)];
  const int32_t viewH = scroll_->rect().h, y = scroll_->scrollY();
  if (r.y < y) scrollToY(r.y);
  else if (r.y + r.h > y + viewH) scrollToY(r.y + r.h - viewH);
}

// ---- CI.1: a widget under a track's row ------------------------------------------------------------------------------------

const ArrangementView::RowPanel* ArrangementView::rowPanel(doc::TrackId track) const noexcept {
  for (const RowPanel& rp : rowPanels_)
    if (rp.track == track) return &rp;
  return nullptr;
}

ui::Widget& ArrangementView::setRowPanel(doc::TrackId track, std::unique_ptr<ui::Widget> w, float height) {
  (void)takeRowPanel(track);
  ui::Widget& ref = stack_->addChild(std::move(w));
  rowPanels_.push_back({track, height, &ref, 0, 0});
  rebuildRows();
  return ref;
}

std::unique_ptr<ui::Widget> ArrangementView::takeRowPanel(doc::TrackId track) {
  for (size_t i = 0; i < rowPanels_.size(); ++i) {
    if (rowPanels_[i].track != track) continue;
    std::unique_ptr<ui::Widget> w = stack_->removeChild(*rowPanels_[i].widget);
    rowPanels_.erase(rowPanels_.begin() + static_cast<ptrdiff_t>(i));
    rebuildRows();
    return w;
  }
  return nullptr;
}

void ArrangementView::setRowPanelHeight(doc::TrackId track, float height) {
  for (RowPanel& rp : rowPanels_)
    if (rp.track == track && rp.height != height) {
      rp.height = height;
      rebuildRows();
      return;
    }
}

int32_t ArrangementView::rowAt(float deviceY) const noexcept {
  const IRect sv = scroll_->rect();
  if (deviceY < static_cast<float>(sv.y) || deviceY >= static_cast<float>(sv.bottom())) return -1;
  const float local = deviceY - static_cast<float>(stack_->rect().y);
  const auto& rows = model_->rows;
  const auto it = std::upper_bound(rows.begin(), rows.end(), local,
                                   [](float y, const ArrangementRow& r) { return y < static_cast<float>(r.y + r.h); });
  if (it == rows.end() || local < static_cast<float>(it->y)) return -1;
  return static_cast<int32_t>(it - rows.begin());
}

IRect ArrangementView::laneRect(size_t i) const noexcept {
  if (i >= model_->laneRows.size()) return {};
  const AutomationLaneRow& l = model_->laneRows[i];
  const IRect lr = lanes_->rect();
  return {lr.x, stack_->rect().y + l.y, lr.w, l.h};
}

IRect ArrangementView::takeRect(size_t i) const noexcept {
  if (i >= model_->takeRows.size()) return {};
  const TakeLaneRow& l = model_->takeRows[i];
  const IRect lr = lanes_->rect();
  return {lr.x, stack_->rect().y + l.y, lr.w, l.h};
}

int32_t ArrangementView::takeAt(float deviceY) const noexcept {
  const auto& takes = model_->takeRows;
  if (takes.empty()) return -1;
  const IRect sv = scroll_->rect();
  if (deviceY < static_cast<float>(sv.y) || deviceY >= static_cast<float>(sv.bottom())) return -1;
  const float local = deviceY - static_cast<float>(stack_->rect().y);
  const auto it = std::upper_bound(takes.begin(), takes.end(), local,
                                   [](float y, const TakeLaneRow& r) { return y < static_cast<float>(r.y + r.h); });
  if (it == takes.end() || local < static_cast<float>(it->y)) return -1;
  return static_cast<int32_t>(it - takes.begin());
}

IRect ArrangementView::pinnedRowRect(size_t i) const noexcept {
  if (i >= model_->bottomRows.size() || bottom_->childCount() == 0) return {};
  const ArrangementRow& row = model_->bottomRows[i];
  const IRect lr = bottom_->child(0).rect();
  return {lr.x, lr.y + row.y, lr.w, row.h};
}

IRect ArrangementView::rowLaneRect(int32_t row) const noexcept {
  if (row < 0 || static_cast<size_t>(row) >= model_->rows.size()) return {};
  const ArrangementRow& r = model_->rows[static_cast<size_t>(row)];
  const IRect lr = lanes_->rect();
  return {lr.x, stack_->rect().y + r.y, lr.w, r.h};
}

// --- Z / X ----------------------------------------------------------------------------------------------

void ArrangementView::setTimeSelection(std::optional<TickRange> r) {
  if (r && r->end <= r->start) r.reset();
  if (r != timeSelection_) ruler_->markDirty();  // GR.8: the Groove chip follows the time selection
  timeSelection_ = r;
}

void ArrangementView::pushZoom() {
  if (zoomStack_.size() == kMaxZoomStack) zoomStack_.erase(zoomStack_.begin());
  zoomStack_.push_back({originTick(), pxPerTick_});
}

void ArrangementView::zoomToSelection() {
  const IRect lv = lanesViewport();
  if (lv.w <= 0) return;
  const TickRange range = timeSelection_ ? *timeSelection_ : TickRange{0, songEnd()};
  const double len = static_cast<double>(std::max<Ticks>(1, range.end - range.start));
  const double logicalW = static_cast<double>(lv.w) / (tree() ? tree()->scale() : 1.0f);
  pushZoom();
  setTimeView(static_cast<double>(range.start), logicalW / len);
}

bool ArrangementView::zoomBack() {
  if (zoomStack_.empty()) return false;
  const SavedView v = zoomStack_.back();
  zoomStack_.pop_back();
  setTimeView(v.origin, v.pxPerTick);
  return true;
}

// The middle of the time selection, else the play start, while it is on screen; else the middle of the view. (Always
// the middle of the view: after zooming out over a song, zooming in ended in empty bars far behind it.)
float ArrangementView::keyZoomX() const noexcept {
  const IRect lv = lanesViewport();
  const double left = lv.x, right = lv.right(), ppt = devicePxPerTick();
  const auto at = [&](double tick) { return static_cast<double>(lanes_->rect().x) + (tick - originTick()) * ppt; };
  double x = at(static_cast<double>(ctx_.startMarker()));
  if (timeSelection_) x = at(0.5 * (static_cast<double>(timeSelection_->start) + static_cast<double>(timeSelection_->end)));
  return static_cast<float>(x >= left && x <= right ? x : 0.5 * (left + right));
}

void ArrangementView::zoomIn() { zoomAt(keyZoomX(), 2.0); }

void ArrangementView::zoomOut() { zoomAt(keyZoomX(), 0.5); }

void ArrangementView::reportResolvedGrid() {
  const UiTree* t = tree();
  const bool focusInside = t && t->focus() && (t->focus() == this || isAncestorOf(*t->focus()));
  if (!focusInside && ctx_.gridReporter() != this) return;  // GZ.1: (the last to report goes on, as the piano roll)
  const GridSpec& spec = ctx_.grid();
  if (spec.off) {
    ctx_.setResolvedGrid(std::nullopt, {}, this);
    return;
  }
  const Grid g(spec, model_->shown->timeline->sigMap, pxPerTick_);
  ctx_.setResolvedGrid(g.divisionAt(static_cast<Ticks>(originTick())), {}, this);
}

void ArrangementView::onFocusChanged(bool focused) {
  if (focused) reportResolvedGrid();
}

// --- follow and playhead ----------------------------------------------------------------------------------

void ArrangementView::setFollow(bool on) { ctx_.setFollow(on); }

void ArrangementView::locateAt(Ticks tick, bool snapToGrid) {
  tick = std::max<Ticks>(0, tick);
  if (snapToGrid) {
    const Grid g(ctx_.grid(), model_->shown->timeline->sigMap, pxPerTick_);
    tick = std::max<Ticks>(0, g.snap(tick));
  }
  ctx_.jumpTo(tick);
}

// Called on transport notifications (play/stop requested, start marker moved): the only reads while stopped.
void ArrangementView::refreshTransport() {
  ruler_->markDirty();  // start marker
  ++model_->stats.playheadReads;
  const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
  if (ph.recording || recording_.active) readRecording();  // T6.7: a session starting or ending
  // BR.J: the stopped line where the transport rests (read here, on every transport notification: a click placing
  // the start marker locates first), none while playing.
  const std::optional<Ticks> rest = ph.playing ? std::nullopt : std::optional<Ticks>(std::max<Ticks>(0, ph.tick));
  if (rest != stoppedAt_) {
    if (stoppedAt_) damagePlayheadColumn(*stoppedAt_);
    stoppedAt_ = rest;
    if (stoppedAt_) damagePlayheadColumn(*stoppedAt_);
  }
  if (ph.playing) {
    if (!playhead_) followStart_ = true;  // BR.E: starting playback may page to the playhead
    if (!playhead_ || *playhead_ != ph.tick) {
      if (playhead_) damagePlayheadColumn(*playhead_);
      playhead_ = ph.tick;
      damagePlayheadColumn(ph.tick);
    }
    if (!playheadTimer_) schedulePlayhead(ph.jumpsIn);
    return;
  }
  if (playhead_) {
    damagePlayheadColumn(*playhead_);
    playhead_.reset();
  }
  followStart_ = followHeld_ = false;
  // BR.Z (bug 2026-12-06_12-07-47): Stop while recording — the transport is stopped at once (the port answers
  // optimistically), but the SESSION ends only when the engine has taken the stop, and nothing notifies that: the
  // overlay stayed painted over the committed clips. While the overlay is still active the view keeps asking (the
  // port's playhead() is what ends the session and commits it); a handful of reads, none once it is inactive.
  if (recording_.active) {
    if (!playheadTimer_) playheadTimer_ = requestTimer(kRecordingEndPoll);
    return;
  }
  if (playheadTimer_) {
    cancelTimer(playheadTimer_);
    playheadTimer_ = 0;
  }
}

// While playing, wake in the frame that shows the playhead on its next device pixel (from the tempo at the playhead), at
// the latest after 100 ms: never faster than the display can show it (VS.26: common/playhead_pace.h).
void ArrangementView::schedulePlayhead(double jumpsIn) {
  const Ticks t = playhead_.value_or(0);
  const double bpm = model_->shown->timeline->tempoMap.bpmAt(t);
  const double ticksPerSecond = bpm / 60.0 * static_cast<double>(kPpq);
  const double x = static_cast<double>(xOfTick(static_cast<double>(t)));
  playheadTimer_ = requestFrameTimer(playheadWait(x, devicePxPerTick() * ticksPerSecond, jumpsIn));
}

void ArrangementView::onTimer(uint32_t id) {
  if (id == freezeTimer_) {  // FZ.3
    freezeTimer_ = 0;
    (void)ctx_.pollFreeze();  // notifies kFreeze when a status changed
    if (ctx_.freezeBusy()) scheduleFreezePoll(0.1);
    return;
  }
  if (id == settleTimer_) {
    settleTimer_ = 0;
    zooming_ = false;
    if (model_->skippedForZoom || model_->tilesAfterZoom) {
      model_->skippedForZoom = false;
      model_->tilesAfterZoom = false;
      lanes_->requestFrame();  // builds the dense clips' previews and the tiles at the new zoom, then repaints once
    }
    return;
  }
  if (id != playheadTimer_) return;
  playheadTimer_ = 0;
  readPlayhead();
}

void ArrangementView::onFrame(double) {
  automation_->runPending();
  comper_->runPending();  // T6.10: a take lane deleted from its own header
}

// T6.7: the live recording overlay. The rows of tracks whose regions changed are damaged from the earliest changed x
// on (a growing region repaints only its new columns' part of the row and whatever moved).
void ArrangementView::readRecording() {
  // What the damage compares (not the waveform and the notes: a long take has many, and the overlay says which are new).
  RecordingOverlay before;
  before.active = recording_.active;
  before.regions = recording_.regions;
  before.ranges = recording_.ranges;
  const size_t notesBefore = recording_.notes.size();
  if (!ctx_.transport().recordingOverlay(recording_)) return;
  UiTree* tr = tree();
  if (!tr) return;
  const IRect lv = lanesViewport();
  const auto rs = rows();
  auto damageRow = [&](uint32_t trackId, double fromTick) {
    for (const ArrangementRow& row : rs) {
      if (row.id.value != trackId) continue;
      const IRect lr = lanes_->rect();
      const int32_t x0 = std::max(lv.x, static_cast<int32_t>(std::floor(xOfTick(fromTick))) - 1);
      const IRect box{x0, lr.y + row.y, lv.right() - x0, row.h};
      tr->damagePart(*lanes_, intersect(box, lv));  // (AQ.21: none while the circuit or the mixer is in front)
    }
  };
  auto damageTrack = [&](uint32_t trackId) {  // all it has recorded so far
    for (const RecordingOverlay::Region& g : recording_.regions)
      if (g.trackId == trackId) damageRow(trackId, static_cast<double>(g.start));
  };
  // A region that is new, gone or changed damages its row from its start (or its old end when it only grew).
  const size_t n = std::max(before.regions.size(), recording_.regions.size());
  for (size_t i = 0; i < n; ++i) {
    const RecordingOverlay::Region* a = i < before.regions.size() ? &before.regions[i] : nullptr;
    const RecordingOverlay::Region* b = i < recording_.regions.size() ? &recording_.regions[i] : nullptr;
    if (a && b && a->trackId == b->trackId && a->start == b->start) {
      if (a->end != b->end || a->peakCount != b->peakCount) damageRow(b->trackId, static_cast<double>(std::min(a->end, b->end)) - 1.0);
      continue;
    }
    if (a) damageRow(a->trackId, static_cast<double>(a->start));
    if (b) damageRow(b->trackId, static_cast<double>(b->start));
  }
  // New notes, and held ones that grew; a new lowest or highest one moves all of its track's bars (AQ.21: those already
  // drawn stayed where they were).
  for (size_t i = recording_.kept; i < recording_.notes.size(); ++i)
    damageRow(recording_.notes[i].trackId, static_cast<double>(recording_.notes[i].start));
  for (const RecordingOverlay::Grown& g : recording_.grown) {
    const RecordingOverlay::Note& nn = recording_.notes[g.note];
    damageRow(nn.trackId, static_cast<double>(nn.start + std::min(nn.length, g.was)) - 1.0);
  }
  for (const RecordingOverlay::Range& r : before.ranges)
    if (const RecordingOverlay::Range* now = recording_.range(r.trackId); now == nullptr || !(*now == r)) damageTrack(r.trackId);
  if (recording_.kept < notesBefore)  // all placed again
    for (const RecordingOverlay::Region& g : before.regions) damageRow(g.trackId, static_cast<double>(g.start));
  if (before.active && !recording_.active)  // the session ended: its clips come with the document change
    for (const RecordingOverlay::Region& g : before.regions) damageRow(g.trackId, static_cast<double>(g.start));
}

void ArrangementView::readPlayhead() {
  ++model_->stats.playheadReads;
  const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
  if (ph.recording || recording_.active) readRecording();  // T6.7
  if (!ph.playing) {
    refreshTransport();
    return;
  }
  const IRect lv = lanesViewport();
  auto inView = [&](Ticks t) {
    const float x = xOfTick(static_cast<double>(t));
    return x >= static_cast<float>(lv.x) && x < static_cast<float>(lv.right() - 1);
  };
  if (ctx_.follow() && lv.w > 0 && !inView(ph.tick)) {
    // BR.E: page only when the user was watching the playhead — it was in view at the last read (judged in the view as
    // it is now: after a zoom or scroll away from it the view stays the user's), playback just started, or a page was
    // held back by a gesture and the view has not changed since — and never while a pointer gesture in the view runs
    // (a ruler zoom drag fought every page: the drag put its pressed tick back under the pointer, follow paged again).
    const bool watching = followStart_ || followHeld_ || !playhead_ || inView(*playhead_);
    if (watching && gestureInView()) {
      followHeld_ = true;
    } else if (watching) {
      // Page: the playhead goes to the left edge (Live's Follow scrolls in pages).
      followStart_ = followHeld_ = false;
      playhead_ = ph.tick;
      followPaging_ = true;
      setTimeView(static_cast<double>(ph.tick), pxPerTick_);
      followPaging_ = false;
      schedulePlayhead(ph.jumpsIn);
      return;
    }
  }
  followStart_ = false;
  if (!playhead_ || *playhead_ != ph.tick) {
    const bool moved = !playhead_ || std::floor(xOfTick(static_cast<double>(*playhead_))) !=
                                         std::floor(xOfTick(static_cast<double>(ph.tick)));
    if (moved && playhead_) damagePlayheadColumn(*playhead_);
    playhead_ = ph.tick;
    if (moved) damagePlayheadColumn(ph.tick);
  }
  schedulePlayhead(ph.jumpsIn);
}

bool ArrangementView::gestureInView() const noexcept {
  const UiTree* t = tree();
  const Widget* c = t ? t->captured() : nullptr;
  return c && (c == this || isAncestorOf(*c));
}

// The playhead line's pixels in the ruler and the lanes (plus a pixel either side), clipped to what is visible.
void ArrangementView::damagePlayheadColumn(Ticks t) {
  UiTree* tr = tree();
  if (!tr) return;
  const IRect lv = lanesViewport();
  const IRect ru = ruler_->rect();
  const float x = std::floor(xOfTick(static_cast<double>(t)));
  const int32_t w = std::max(1, tr->uiScale().px(1.0f));
  if (x + static_cast<float>(w) < static_cast<float>(lv.x) || x >= static_cast<float>(lv.right())) return;
  const IRect bt = bottomRect();
  const int32_t bottomY = bt.empty() ? lv.bottom() : bt.bottom();  // through the pinned returns / master too
  const IRect col{static_cast<int32_t>(x) - 1, ru.y, w + 2, bottomY - ru.y};
  tr->damagePart(*this, intersect(intersect(col, {lv.x, ru.y, lv.w, bottomY - ru.y}), rect()));
}

// --- install --------------------------------------------------------------------------------------------

ArrangementView& installArrangement(Shell& shell) {
  Widget& slot = shell.slot(ShellSlot::TrackArea);
  auto& view = slot.add<ArrangementView>(shell.context());
  shell.tree().setFocus(&view);
  // Double-click on a clip: the clip view comes up (detail view shown, Clip mode) and takes the keyboard (Live).
  // BR.E: a note clip's piano roll only — an audio clip's view has no keys of its own, so the arrangement keeps them
  // (R, 0, Ctrl+E… act on the clip); it used to focus the hidden piano roll, where every clip key did nothing.
  view.onOpenClip = [&shell] {
    ViewContext& ctx = shell.context();
    if (ctx.openFloatingClip(ctx.detailClip(), true)) return;  // PR.1: Floating: its window takes the keyboard
    ctx.setDetailVisible(true);
    ctx.setDetailMode(DetailMode::Clip);
    const doc::ClipRef open = ctx.detailClip();
    const doc::Track* t = doc::findTrackPtr(*ctx.doc(), open.track);
    const int32_t i = t ? doc::findClipIndex(*t, open.clip) : -1;
    if (i >= 0 && t->clips[static_cast<size_t>(i)].isAudio()) return;
    if (Widget* notes = shell.slot(ShellSlot::ClipDetail).find("clip-view/notes")) {
      shell.tree().layoutNow();
      shell.tree().setFocus(notes);
    }
  };
  return view;
}

// --- TF.1: the transform menu over the selected MIDI clips -----------------------------------------------------------

namespace {

TransformHost arrangementHost(ArrangementView& v, ViewContext& ctx, arrangement::Editor& ed, ui::Vec2 at,
                              const std::shared_ptr<char>& life) {
  TransformHost h;
  ui::IRect around{};
  for (const doc::ClipRef& r : ed.selection().clips) {
    const doc::NoteClip* c = noteClipOf(*ctx.doc(), r);
    if (!c) continue;
    // Arrangement grid lines at content tick + (start − content start).
    h.targets.push_back({r, {}, c->start - c->contentStart});
    const ui::IRect cr = v.clipRect(r);
    if (cr.empty()) continue;
    if (around.empty()) {
      around = cr;
    } else {
      const int32_t x0 = std::min(around.x, cr.x), y0 = std::min(around.y, cr.y);
      around = {x0, y0, std::max(around.right(), cr.right()) - x0, std::max(around.bottom(), cr.bottom()) - y0};
    }
  }
  if (around.empty()) around = {static_cast<int32_t>(std::lround(at.x)) - 1, static_cast<int32_t>(std::lround(at.y)) - 1, 2, 2};
  h.around = around;
  h.what = h.targets.size() == 1 ? std::string("1 clip") : std::to_string(h.targets.size()) + " clips";
  const std::weak_ptr<char> w = life;
  arrangement::Editor* const e = &ed;
  h.alive = [w] { return !w.expired(); };
  h.grid = [w, e]() -> std::optional<Grid> { return w.expired() ? std::nullopt : std::optional<Grid>(e->grid()); };
  return h;
}

}  // namespace

ui::RadialMenu* ArrangementView::openTransform(std::optional<ui::Vec2> at) {
  UiTree* t = tree();
  if (!t) return nullptr;
  ui::Vec2 p = at ? *at : t->pointerPos();
  if (!at) {
    const IRect r = rect();
    if (!(p.x >= static_cast<float>(r.x) && p.x < static_cast<float>(r.right()) && p.y >= static_cast<float>(r.y) &&
          p.y < static_cast<float>(r.bottom())))
      p = {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)};
  }
  TransformHost h = arrangementHost(*this, ctx_, *editor_, p, transformLife_);
  if (h.targets.empty()) return nullptr;
  return openTransformMenu(ctx_, *this, p, std::move(h));
}

bool ArrangementView::repeatTransform() {
  const ui::Vec2 p = tree() ? tree()->pointerPos() : ui::Vec2{0, 0};
  TransformHost h = arrangementHost(*this, ctx_, *editor_, p, transformLife_);
  return !h.targets.empty() && views::repeatTransform(ctx_, h);
}

}  // namespace pq::views
