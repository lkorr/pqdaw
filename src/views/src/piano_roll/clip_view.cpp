// The clip view widget (T3.11): builds its parts, lays them out, follows the document and the context, and installs
// the pianoroll actions.

#include "pq/views/piano_roll/clip_view.h"

#include <algorithm>
#include <cmath>

#include "../macro/macro_overlay.h"
#include "pq/ui/theme.h"
#include "pq/views/macro/macro_mode.h"
#include "roll_help.h"
#include "roll_widgets.h"
#include "pq/document/edit_notes.h"

namespace pq::views {

using namespace pq::ui;
using roll::RollState;

ClipView::ClipView(ViewContext& ctx) : Widget("clip-view"), ctx_(ctx), state_(std::make_unique<RollState>(ctx)) {
  setLayout(LayoutKind::Custom);
  setClipChildren(true);
  setKeyScope(ctx_.scope("pianoroll"));
  RollState& s = *state_;
  s.boxPanel = &add<roll::ClipBoxPanel>(s);
  s.cornerPanel = &add<roll::CornerPanel>(s);
  s.rulerView = &add<roll::RulerWidget>(s);
  s.keysView = &add<roll::KeysWidget>(s);
  s.zoomStrip = &add<roll::RowZoomStrip>(s);  // bug-roll-vzoom
  s.noteArea = &add<roll::NoteAreaWidget>(s);
  s.laneHeaderView = &add<roll::LaneHeaderWidget>(s);
  s.laneView = &add<roll::VelocityLaneWidget>(s);
  s.grooveView = &add<roll::GrooveLaneWidget>(s);  // GR.7: the lane slot in Groove mode
  // T8.1: macro mode's overlays (over the note area and the keys; hidden while the mode is off).
  macroOverlay_ = &add<MacroOverlay>(s);
  macroKeys_ = &add<MacroKeyLabels>(s);
  macroOverlay_->setVisible(false);
  macroKeys_->setVisible(false);
  // KB.help: the help window. KB.help2: a floating window the roll keeps working under; `?` opens and closes it, lit
  // while it is open. After the clip box (drawn over its title).
  help_ = &add<Toggle>("help", "?", ToggleStyle::Accent);
  help_->setFocusable(false);
  help_->setTooltip("Help: every control of the note editor");
  help_->setInfo("Piano Roll Help", "Opens a window that lists every control and command of the note editor: notes, bends "
                                    "between notes, pitch curves, vibrato, detune, harmonics, tuning and just "
                                    "intonation (tuning a chord to JI and back, warps, walking, proportions). It stays "
                                    "open while you work in the roll: drag its title to move it, an edge to resize it. "
                                    "Click again or its \xC3\x97 to close it.");
  help_->onToggle = [this](bool) {
    // The click took the focus away from the roll (the button holds none): give it to the note area, so the roll has
    // its keys again when the panel closes (the overlay restores the focus it found).
    if (UiTree* t = tree(); t && !t->focus() && state_->noteArea) t->setFocus(state_->noteArea);
    (void)toggleHelp();
  };

  // PR.1: the handlers act on the ACTIVE clip view (ViewContext::activeClipView: the one last pressed in, when a
  // floating window's and the docked one both exist); every view installs the same forwarding handlers.
  ViewContext* c = &ctx_;
  ctx_.addClipView(this);
  auto act = [c](std::string_view id, auto fn, auto en) {
    c->setViewAction(id, [c, fn] { if (ClipView* v = c->activeClipView()) fn(*v); },
                     [c, en] { ClipView* v = c->activeClipView(); return v != nullptr && en(*v); });
  };
  auto bind = [&act](std::string_view id, auto fn) { act(id, fn, [](ClipView& v) { return v.hasClip(); }); };
  bind("pianoroll.selectAll", [](ClipView& v) { v.selectAll(); });
  bind("pianoroll.copy", [](ClipView& v) { v.copySelection(); });
  bind("pianoroll.cut", [](ClipView& v) { v.cutSelection(); });
  bind("pianoroll.paste", [](ClipView& v) { v.paste(); });
  bind("pianoroll.duplicate", [](ClipView& v) { v.duplicateSelection(); });
  bind("pianoroll.loopSelection", [](ClipView& v) { v.state().loopSelection(); });  // BR17.C
  bind("pianoroll.delete", [](ClipView& v) { v.deleteSelection(); });
  bind("pianoroll.quantize", [](ClipView& v) { v.quantizeSelection(); });
  // BR.AK: Legato, ×2, ÷2, Arpeggiate (the clip box's buttons; the selection, or the whole clip).
  act("pianoroll.legato", [](ClipView& v) { v.state_->legatoSelection(); }, [](ClipView& v) { return v.hasClip(); });
  act("pianoroll.doubleTime", [](ClipView& v) { v.state_->scaleSelectionTime(2, 1); }, [](ClipView& v) { return v.hasClip(); });
  act("pianoroll.halveTime", [](ClipView& v) { v.state_->scaleSelectionTime(1, 2); }, [](ClipView& v) { return v.hasClip(); });
  act("pianoroll.arpeggiate", [](ClipView& v) { v.state_->arpeggiateSelection(); }, [](ClipView& v) { return v.hasClip(); });
  // TF.1: Ctrl+Q the transform menu at the pointer; Ctrl+Shift+Q the last transform again.
  act("pianoroll.transform", [](ClipView& v) { (void)v.state_->openTransform(); }, [](ClipView& v) { return v.hasClip(); });
  act("pianoroll.transformRepeat", [](ClipView& v) { (void)v.state_->repeatTransform(); }, [](ClipView& v) { return v.hasClip(); });
  bind("pianoroll.stepUp", [](ClipView& v) { v.stepSelection(1, doc::ops::StepUnit::Grid); });
  bind("pianoroll.stepDown", [](ClipView& v) { v.stepSelection(-1, doc::ops::StepUnit::Grid); });
  bind("pianoroll.equaveUp", [](ClipView& v) { v.stepSelection(1, doc::ops::StepUnit::Equave); });
  bind("pianoroll.equaveDown", [](ClipView& v) { v.stepSelection(-1, doc::ops::StepUnit::Equave); });
  bind("pianoroll.zoomIn", [](ClipView& v) { v.state_->keyZoom(2.0); });  // BR22.L
  bind("pianoroll.zoomOut", [](ClipView& v) { v.state_->keyZoom(0.5); });
  bind("pianoroll.toggleActive", [](ClipView& v) { v.toggleSelectionActive(); });
  bind("pianoroll.fold", [](ClipView& v) { v.setFold(!v.fold()); });
  bind("pianoroll.toggleScale", [](ClipView& v) { v.setScaleHighlight(!v.scaleHighlight()); });
  bind("pianoroll.nudgeLeft", [](ClipView& v) { v.nudgeSelection(-1); });  // T3.x-fix-look: arrow keys (Live)
  bind("pianoroll.nudgeRight", [](ClipView& v) { v.nudgeSelection(1); });
  // T4.16b (Live's MIDI editor keys): Alt+arrows nudge off the grid, Shift+arrows change the length, Esc deselects.
  act("pianoroll.nudgeFineLeft", [](ClipView& v) { v.state_->nudgeSelectionFine(-1); }, [](ClipView& v) { return v.hasClip(); });
  act("pianoroll.nudgeFineRight", [](ClipView& v) { v.state_->nudgeSelectionFine(1); }, [](ClipView& v) { return v.hasClip(); });
  act("pianoroll.shorten", [](ClipView& v) { v.state_->lengthenSelection(-1); }, [](ClipView& v) { return v.hasClip(); });
  act("pianoroll.lengthen", [](ClipView& v) { v.state_->lengthenSelection(1); }, [](ClipView& v) { return v.hasClip(); });
  // Only with a selection (or a selected warp marker / the armed proportion tool, T7.14): else Esc falls through (Q27).
  act("pianoroll.deselect",
                     [](ClipView& v) {
                       v.state_->armProportionTool(false);
                       v.state_->selectWarp({});
                       v.state_->clearSelection();
                       v.state_->forgetActiveGroup();  // the guides go: the roll draws on the tuning's rows again
                       v.state_->markAllDirty();       // (the clip box's JI switch too)
                     },
                     [](ClipView& v) {
                       return v.hasClip() && (!v.state_->selection().empty() || v.state_->selectedWarp().valid() || v.state_->proportionArmed() ||
                                            v.state_->activeJiGroup() != nullptr);
                     });
  // T7.6: Ctrl+G: each selected note glides out into the next selected one (two or more notes; else the chord falls
  // through).
  act("pianoroll.glide", [](ClipView& v) { (void)v.state_->glideSelection(); },
                     [](ClipView& v) { return v.hasClip() && v.state_->selection().size() >= 2; });

  // T7.14: Tune to JI and back (a selection), walk the active group (a note of a group selected), the proportion
  // tool (J arms it for one box; again disarms).
  act("pianoroll.tuneToJi", [](ClipView& v) { (void)v.state_->toggleTuneToJi(); },
                     [](ClipView& v) { return v.hasClip() && !v.state_->selection().empty(); });
  act("pianoroll.walkUp", [](ClipView& v) { (void)v.state_->walkActiveGroup(1); },
                     [](ClipView& v) { return v.hasClip() && v.state_->activeJiGroup() != nullptr; });
  act("pianoroll.walkDown", [](ClipView& v) { (void)v.state_->walkActiveGroup(-1); },
                     [](ClipView& v) { return v.hasClip() && v.state_->activeJiGroup() != nullptr; });
  // AP.7: Flatten to Clip (the track's note devices written into its clips, the devices off; one undo step).
  act("pianoroll.flattenArp", [](ClipView& v) { (void)v.state_->flattenNoteDevices(); },
                     [](ClipView& v) { return v.hasClip() && v.state_->hasNoteDevices(); });
  act("pianoroll.proportionTool", [](ClipView& v) { v.state_->armProportionTool(!v.state_->proportionArmed()); },
                     [](ClipView& v) { return v.hasClip(); });

  docSub_ = ctx_.subscribe([this](const doc::StoreEvent&) { onDocument(); });
  viewSub_ = ctx_.observe([this](uint32_t bits) { onView(bits); });
  (void)s.refresh();
  setVisible(s.hasClip());
  s.markAllDirty();
  if (ctx_.clipViews().front() == this) ctx_.macro().attachRoll(state_.get());  // T8.1 (PR.1: the docked view's)
  refreshMacro();
  refreshPlayhead();  // bug-roll-playhead: built while playing
}

ClipView::~ClipView() {
  if (state_->liveOpen()) state_->abortDrag();  // bug-live-shape: a live drag's gesture goes with the view
  if (playheadTimer_) cancelTimer(playheadTimer_);
  ctx_.macro().detachRoll(state_.get());
  ctx_.removeClipView(this);
  if (ctx_.clipViews().empty())
    for (std::string_view id : ViewContext::kPianoRollActions) ctx_.clearViewAction(id);
}

void ClipView::onDocument() {
  RollState& s = *state_;
  if (s.refresh()) {
    if (s.pitchOnlyChange()) {  // a live morph frame (T3.12): rows and notes move, nothing else
      if (s.keysView) s.keysView->markDirty();
      if (s.noteArea) s.noteArea->markDirty();
      if (s.boxPanel) s.boxPanel->refresh();
      ctx_.macro().rollChanged();
      return;
    }
    setVisible(s.hasClip());
    s.markAllDirty();
    s.refreshHoverPart();  // the notes moved under a still pointer (an arrow key, undo)
    if (playheadTimer_ || s.playhead) refreshPlayhead();  // bug-roll-playhead: the clip moved, its loop changed
  }
  s.requestPreviewVisible();   // AP.7: the note devices' ghosts (asks only when the track changed; off the UI thread)
  ctx_.macro().rollChanged();  // T8.1: the anchor note may be gone, the tuning another
}

// T8.1: the overlays are shown only while macro mode takes keys; they repaint whole (a key press, not a frame).
void ClipView::refreshMacro() {
  const bool on = ctx_.macro().active();
  macroOverlay_->setVisible(on);
  macroKeys_->setVisible(on);
  if (on) {
    macroOverlay_->markDirty();
    macroKeys_->markDirty();
  }
}

IRect ClipView::macroCursorRect() const { return macroOverlay_->cursorRect(); }

void ClipView::onView(uint32_t bits) {
  RollState& s = *state_;
  if (bits & view_change::kDetailClip) {
    (void)s.refresh();
    s.takeFocus();
    setVisible(s.hasClip());
    invalidateArrange();  // fits the new clip once laid out
    s.markAllDirty();
  }
  if (bits & view_change::kGrid) {
    s.reportResolvedGrid();  // GZ.1: the control bar has the new step at once, not at the next zoom
    if (s.rulerView) s.rulerView->markDirty();
    s.markNotesDirty();
    if (ctx_.grooveLayerSerial() != grooveLayerSerial_) {  // GL.4: the track's groove layer switched (here or elsewhere)
      grooveLayerSerial_ = ctx_.grooveLayerSerial();
      if (s.laneHeaderView) s.laneHeaderView->refresh();
      if (s.grooveView) s.grooveView->markDirty();
    }
  }
  if ((bits & view_change::kTool) && s.cornerPanel) s.cornerPanel->markDirty();
  if (bits & view_change::kTool) s.refreshHoverPart();  // Draw Mode shows no edges
  // T8.1: macro mode follows the clip shown, the grid and the pointer (each a branch while it is off).
  if (bits & (view_change::kDetailClip | view_change::kGrid | view_change::kLayout)) ctx_.macro().rollChanged();
  if (bits & view_change::kInfo) (void)ctx_.macro().sync();
  if (bits & view_change::kMacro) refreshMacro();
  if (bits & (view_change::kNotePreview | view_change::kDetailClip)) s.requestPreviewVisible();  // AP.7
  if (bits & view_change::kNotePreview) {  // AP.7: a preview arrived, or the switch flipped
    if (s.noteArea) s.noteArea->markDirty();
    if (s.boxPanel) s.boxPanel->refresh();
  }
  // bug-roll-playhead: play / stop / a jump, another clip, the detail view shown or hidden.
  if (bits & (view_change::kTransport | view_change::kDetailClip | view_change::kLayout)) refreshPlayhead();
}

void ClipView::paint(PaintContext& ctx) {
  if (const Theme* th = ctx.res.theme) ctx.dl.addRectFilled(rect().toRect(), th->surface.background);
}

void ClipView::arrange(LayoutPass& pass) {
  const IRect r = rect();
  const int32_t gap = 1;
  const int32_t boxW = std::min(pass.px(roll::kClipBoxWidth), r.w / 3);
  const int32_t keysW = pass.px(roll::kKeysWidth);
  const int32_t rulerH = pass.px(roll::kRulerHeight);
  // The velocity lane gives way first when the detail view is short.
  const bool grooveLane = state_->laneMode() == roll::LaneMode::Groove;
  int32_t laneH = pass.px(grooveLane ? roll::kGrooveLaneHeight : roll::kLaneHeight);
  if (r.h - rulerH - laneH - 2 * gap < pass.px(60)) laneH = std::max(0, r.h - rulerH - 2 * gap - pass.px(60));
  const int32_t ex = r.x + boxW + gap;
  const int32_t ew = std::max(0, r.right() - ex);
  const int32_t gx = ex + keysW + gap;
  const int32_t gw = std::max(0, r.right() - gx);
  const int32_t notesY = r.y + rulerH + gap;
  const int32_t notesH = std::max(0, r.bottom() - notesY - (laneH > 0 ? laneH + gap : 0));
  const int32_t laneY = notesY + notesH + gap;
  RollState& s = *state_;
  pass.place(*s.boxPanel, {r.x, r.y, boxW, r.h});
  const int32_t hb = pass.px(roll::kHelpButton);  // KB.help: in the box's 20-px title bar, beside the corner's Fold
  pass.place(*help_, {r.x + boxW - hb - pass.px(2), r.y + pass.px(2), hb, hb});
  pass.place(*s.cornerPanel, {ex, r.y, std::min(keysW, ew), rulerH});
  pass.place(*s.rulerView, {gx, r.y, gw, rulerH});
  // bug-roll-vzoom: the zoom strip takes the left of the keys column; the keys the rest.
  const int32_t stripW = std::min(pass.px(roll::kZoomStripWidth), std::min(keysW, ew));
  const int32_t kx = ex + stripW, kw = std::max(0, std::min(keysW, ew) - stripW);
  pass.place(*s.zoomStrip, {ex, notesY, stripW, notesH});
  pass.place(*s.keysView, {kx, notesY, kw, notesH});
  pass.place(*s.noteArea, {gx, notesY, gw, notesH});
  pass.place(*macroKeys_, {kx, notesY, kw, notesH});  // T8.1
  pass.place(*macroOverlay_, {gx, notesY, gw, notesH});
  s.laneHeaderView->setVisible(laneH > 0);
  s.laneView->setVisible(laneH > 0 && !grooveLane);
  s.grooveView->setVisible(laneH > 0 && grooveLane);
  if (laneH > 0) {
    pass.place(*s.laneHeaderView, {ex, laneY, std::min(keysW, ew), laneH});
    pass.place(grooveLane ? static_cast<Widget&>(*s.grooveView) : static_cast<Widget&>(*s.laneView), {gx, laneY, gw, laneH});
  }
  s.afterLayout();
}

// --- state ------------------------------------------------------------------------------------------------

bool ClipView::hasClip() const noexcept { return state_->hasClip(); }

void ClipView::setTarget(std::optional<doc::ClipRef> clip) {
  RollState& s = *state_;
  const auto same = [](const std::optional<doc::ClipRef>& a, const std::optional<doc::ClipRef>& b) {
    return a.has_value() == b.has_value() && (!a || (a->track == b->track && a->clip == b->clip));
  };
  if (same(s.target, clip)) return;
  s.target = std::move(clip);
  const bool changed = s.refresh();
  s.takeFocus();
  if (changed) {
    setVisible(s.hasClip());
    invalidateArrange();  // fits the new clip once laid out
    s.markAllDirty();
    refreshPlayhead();
  }
}

const std::optional<doc::ClipRef>& ClipView::target() const noexcept { return state_->target; }
const doc::ClipRef& ClipView::clip() const noexcept { return state_->clipRef(); }
const roll::RowModel& ClipView::rows() const noexcept { return state_->rows(); }
std::span<const uint32_t> ClipView::selection() const noexcept { return state_->selection(); }

void ClipView::select(std::span<const doc::NoteId> ids) {
  std::vector<uint32_t> v;
  v.reserve(ids.size());
  for (doc::NoteId id : ids) v.push_back(id.value);
  state_->select(std::move(v));
}

Grid ClipView::grid() const noexcept { return state_->grid(); }
std::optional<tuning::Rational> ClipView::virtualFundamental() const { return state_->virtualFundamental(); }
double ClipView::pxPerTick() const noexcept { return state_->pxPerTick(); }
double ClipView::scrollTick() const noexcept { return state_->scrollTick(); }

void ClipView::setZoom(double devicePxPerTick, double anchorTick) {
  state_->setZoom(devicePxPerTick, anchorTick, state_->xOfPlayed(anchorTick));
}

void ClipView::scrollToTick(double t) { state_->scrollToTick(t); }

bool ClipView::panBegin(ui::Vec2) {
  panRestY_ = 0.0f;
  return state_->hasClip();
}

void ClipView::panBy(ui::Vec2 d) {
  const float y = panRestY_ - d.y;
  const float whole = std::round(y);
  panRestY_ = y - whole;
  state_->scrollByPx(-d.x, whole);  // (the content follows the pointer: a drag right shows earlier time)
}
int32_t ClipView::rowHeight() const noexcept { return state_->rowPx(); }
void ClipView::setRowHeight(int32_t px) { state_->setRowHeight(px); }
void ClipView::centreOnDegree(int64_t d) { state_->centreOnDegree(d); }
void ClipView::fitToClip() { state_->fitToClip(); }
bool ClipView::fold() const noexcept { return state_->fold(); }
void ClipView::setFold(bool on) { state_->setFold(on); }
bool ClipView::scaleHighlight() const noexcept { return state_->scaleHighlight(); }
void ClipView::setScaleHighlight(bool on) { state_->setScaleHighlight(on); }
bool ClipView::toggleHelp() {
  const IRect over = state_->noteArea ? state_->noteArea->rect() : rect();
  const roll::RollHelpWindow* open = roll::toggleRollHelp(*this, ctx_, over, [this, alive = std::weak_ptr<bool>(alive_)] {
    if (!alive.lock()) return;
    help_->setOn(false);
    // Closed from inside (× or Esc there): the focus it had goes back to the roll.
    if (UiTree* t = tree(); t && !t->focus() && state_->noteArea) t->setFocus(state_->noteArea);
  });
  help_->setOn(open != nullptr);
  return open != nullptr;
}
bool ClipView::helpOpen() const { return roll::openRollHelpWindow(*this) != nullptr; }
roll::LaneMode ClipView::laneMode() const noexcept { return state_->laneMode(); }
void ClipView::setLaneMode(roll::LaneMode m) { state_->setLaneMode(m); }
double ClipView::playedOf(double contentTick) const noexcept { return state_->displayFwd(contentTick); }
bool ClipView::grooved() const noexcept { return state_->displayWarped(); }

Vec2 ClipView::grooveNodePos(Ticks cycleStart, int node) const {
  RollState& s = *state_;
  if (!s.grooveView || !s.grooveView->visible()) return {-1.0f, -1.0f};
  s.syncGrooveEditor(tree() ? tree()->scale() : 1.0f);
  const doc::Groove& g = s.grooveEditor.groove();
  if (g.period < 2 || node < 0 || static_cast<size_t>(node) >= s.grooveEditor.nodes().size()) return {-1.0f, -1.0f};
  return {s.grooveEditor.nodeX(cycleStart, node), s.grooveEditor.phaseY(s.grooveEditor.nodePhase(node), s.grooveView->rect())};
}
roll::RowLayout ClipView::scaleLayout() const noexcept { return state_->scaleLayout(); }
void ClipView::setScaleLayout(roll::RowLayout layout) { state_->setScaleLayout(layout); }
uint32_t ClipView::overlayEdo() const noexcept { return state_->overlayEdo(); }
void ClipView::setOverlayEdo(uint32_t n) { state_->setOverlayEdo(n); }
void ClipView::beginGeneratorMorph() { state_->beginGeneratorMorph(); }
void ClipView::morphGenerator(double g) { state_->morphGenerator(g); }
void ClipView::endGeneratorMorph(bool commit) { state_->endGeneratorMorph(commit); }
uint64_t ClipView::morphLinearFrames() const noexcept { return state_->morphStats().linear; }
uint64_t ClipView::morphRebuilds() const noexcept { return state_->morphStats().rebuilt; }

float ClipView::xOfTick(double t) const noexcept { return state_->xOfTick(t); }

bool ClipView::keyed() const noexcept { return state_->keyed(); }
bool ClipView::keyUnmapped(int32_t key) const noexcept { return state_->keyUnmapped(key); }
float ClipView::yOfKey(int32_t key) const noexcept { return yOfDegree(int64_t{key} - roll::kKeyedRootKey); }
float ClipView::yOfDegree(int64_t d) const noexcept {
  const roll::PitchRow* row = state_->rows().rowOfDegree(d);
  return row ? static_cast<float>(state_->screenY(row->centre)) : -1.0f;
}

IRect ClipView::noteRect(doc::NoteId id) const {
  const RollState& s = *state_;
  const doc::Note* n = s.findNote(id);
  if (!n) return {};
  const roll::NotePlace pl = s.place(n->pitch);
  if (!pl.ok) return {};
  const float x0 = std::round(s.xOfTick(static_cast<double>(n->start)));
  const float x1 = std::max(x0 + 3.0f, std::round(s.xOfTick(static_cast<double>(n->start + n->length))));
  const IRect r{static_cast<int32_t>(x0), s.screenY(pl.top), static_cast<int32_t>(x1 - x0), pl.bottom - pl.top};
  return intersect(r, s.area());
}

Vec2 ClipView::stemHead(doc::NoteId id) const {
  const RollState& s = *state_;
  const doc::Note* n = s.findNote(id);
  if (!n || !s.laneView) return {-1.0f, -1.0f};
  return {std::round(s.xOfTick(static_cast<double>(n->start))), s.laneView->yOfValue(s.previewValue(*n))};
}

ClipView::NoteHover ClipView::noteHover() const noexcept { return {state_->hoverPart().note, state_->hoverPart().zone}; }

void ClipView::stepSelection(int32_t steps, doc::ops::StepUnit unit) { state_->stepSelection(steps, unit); }
void ClipView::nudgeSelection(int32_t cells) { state_->nudgeSelection(cells); }
bool ClipView::showHarmonics() const noexcept { return state_->showHarmonics(); }
void ClipView::setShowHarmonics(bool on) { state_->setShowHarmonics(on); }
void ClipView::deleteSelection() { state_->deleteSelection(); }
void ClipView::duplicateSelection() { state_->duplicateSelection(); }
void ClipView::quantizeSelection() { state_->quantizeSelection(); }
void ClipView::selectAll() { state_->selectAll(); }
void ClipView::toggleSelectionActive() { state_->toggleSelectionActive(); }
void ClipView::copySelection() { state_->copySelection(); }
void ClipView::cutSelection() { state_->cutSelection(); }
void ClipView::paste() { state_->paste(); }

bool ClipView::convertSelection(tuning::PitchKind to) { return state_->convertSelection(to); }
bool ClipView::setSelectionPitch(const tuning::PitchId& p) { return state_->setSelectionPitch(p); }
std::optional<tuning::PitchId> ClipView::parsePitch(std::string_view text) const { return state_->parsePitch(text); }
bool ClipView::enterPitch(std::string_view text) {
  const std::optional<tuning::PitchId> p = state_->parsePitch(text);
  return p && state_->setSelectionPitch(*p);
}
ui::TextEdit* ClipView::openPitchEntry() { return state_->openPitchEntry(); }
bool ClipView::declareHarmonic(doc::NoteId note, uint32_t n) { return state_->declareHarmonic(note, n); }
bool ClipView::removeActiveJiGroup() { return state_->removeActiveJiGroup(); }
doc::JiGroupId ClipView::activeJiGroup() const {
  const doc::JiGroup* g = state_->activeJiGroup();
  return g ? g->id : doc::JiGroupId{};
}
roll::RowLabels ClipView::rowLabels() const noexcept { return state_->rowLabels(); }
void ClipView::setRowLabels(roll::RowLabels mode) { state_->setRowLabels(mode); }
ui::InfoText ClipView::readoutAt(ui::Vec2 p, bool keys) {
  state_->hoverAt(p, keys);
  return {state_->hoverTitle(), state_->hoverBody()};
}

ClipView::PaintStats ClipView::paintStats() const noexcept { return {state_->paintStats.notesMs}; }
Result<std::vector<int64_t>> ClipView::parseProportion(std::string_view text) { return RollState::parseProportion(text); }
std::optional<uint64_t> ClipView::harmonicOf(doc::NoteId note) const {
  const doc::Note* n = state_->findNote(note);
  return n ? state_->harmonicOf(*n) : std::nullopt;
}
std::optional<float> ClipView::harmonicGuideY(uint64_t k, std::optional<double> tick) const {
  const std::optional<RollState::Harmonics> h = state_->harmonics();
  if (!h || k < 1) return std::nullopt;
  const double shift = tick ? state_->harmonicsShift(*h, *tick) : 0.0;
  return state_->yOfCents(h->baseCents + shift + tuning::cents(h->ratio) + 1200.0 * std::log2(static_cast<double>(k)));
}
Vec2 ClipView::notePoint(doc::NoteId id, double frac) const {
  const RollState& s = *state_;
  const doc::Note* n = s.findNote(id);
  if (!n) return {-1.0f, -1.0f};
  if (const std::optional<Vec2> p = s.pathPoint(*n, frac)) return *p;
  const roll::NotePlace pl = s.place(n->pitch);
  if (!pl.ok) return {-1.0f, -1.0f};
  return {s.xOfTick(static_cast<double>(n->start) + frac * static_cast<double>(n->length)), static_cast<float>(s.screenY((pl.top + pl.bottom) / 2))};
}

// --- T7.14: groups, warps, vibrato (tests script the pointer with these) ----------------------------------------------

bool ClipView::toggleTuneToJi() { return state_->toggleTuneToJi(); }
bool ClipView::walkActiveGroup(int32_t steps) { return state_->walkActiveGroup(steps); }
bool ClipView::insertProportion(Ticks start, Ticks length, int64_t bottomDegree, const std::vector<int64_t>& terms) {
  return state_->insertProportion(start, length, bottomDegree, terms);
}
bool ClipView::addNoteAtRatio(doc::NoteId note, std::string_view text) { return state_->addNoteAtRatio(note, text); }
bool ClipView::proportionArmed() const noexcept { return state_->proportionArmed(); }

ClipView::GroupGeometry ClipView::groupGeometry(doc::JiGroupId id) const {
  GroupGeometry out;
  const roll::GroupInfo* g = state_->groupInfo(id);
  if (!g) return out;
  const roll::GroupFrame f = state_->groupFrame(*g);
  if (f.box.x1 <= f.box.x0) return out;
  const float half = 0.5f * RollState::kWarpGrip * (tree() ? tree()->scale() : 1.0f);
  out.valid = true;
  out.box = f.box;
  out.header = f.header;
  out.proportion = {0.5f * (f.proportion.x0 + f.proportion.x1), 0.5f * (f.proportion.y0 + f.proportion.y1)};
  out.leftGrip = {f.box.x0 + half, f.box.y1};
  out.rightGrip = {f.box.x1 - half, f.box.y1};
  out.headerText = g->header;
  out.proportionText = g->proportionText;
  out.tuned = g->tuned;
  out.inJi = g->inJi;
  out.gripsShown = state_->gripsShown(*g);
  if (g->inJi)
    for (const doc::JiWarp& w : state_->shownWarps(*g)) {
    out.markers.push_back({state_->warpX(*g, w), f.box.y1});
    out.glideGrips.push_back({state_->warpGlideX(*g, w), f.box.y1});
  }
  return out;
}

int32_t ClipView::selectedWarp() const noexcept { return state_->selectedWarp().valid() ? state_->selectedWarp().index : -1; }

std::optional<Vec2> ClipView::vibratoGrip(doc::NoteId id) const {
  const doc::Note* n = state_->findNote(id);
  return n ? state_->vibratoGripPos(*n) : std::nullopt;
}
std::optional<Vec2> ClipView::vibratoCorner(doc::NoteId id, int corner) const {
  const doc::Note* n = state_->findNote(id);
  return n ? state_->vibratoCornerPos(*n, corner) : std::nullopt;
}
std::optional<double> ClipView::noteCentsAt(doc::NoteId id, double frac) const {
  const doc::Note* n = state_->findNote(id);
  if (!n) return std::nullopt;
  return state_->pathCents(*n, n->start, n->pitch, std::clamp(frac, 0.0, 1.0) * static_cast<double>(n->length));
}
std::optional<double> ClipView::notePreviewCents(doc::NoteId id) const {
  const doc::Note* n = state_->findNote(id);
  if (!n) return std::nullopt;
  const std::optional<roll::RollState::Preview> pv = state_->preview(*n);
  return state_->centsOf(pv ? pv->pitch : n->pitch);
}
float ClipView::yOfCents(double cents) const noexcept { return state_->yOfCents(cents); }
uint64_t ClipView::pathBuilds() const noexcept { return state_->pathBuilds(); }
std::vector<doc::NoteId> ClipView::bendHighlights() const {
  std::vector<doc::NoteId> out;
  if (state_->drag.bend)
    for (const auto& [id, other] : state_->drag.bendPicks) out.push_back(other);
  return out;
}

}  // namespace pq::views
