// The project patch view (T4.13): rebuilding the model on document changes, the morph from / to the arrangement, the
// semantic-zoom animations, the edits and the menus. The canvas (gestures, painting) is canvas.cpp. See
// pq/views/project_patch/project_patch_view.h.

#include <algorithm>
#include <numbers>
#include <chrono>
#include <cmath>
#include <string>
#include <utility>

#include "../common/covered_by.h"
#include "../common/eq_menu.h"
#include "../common/groove_chip.h"
#include "../common/items_menu.h"
#include "../common/paint.h"
#include "../common/playhead_pace.h"
#include "internal.h"
#include "path_bar.h"
#include "saved_places.h"
#include "space_layer.h"
#include "pq/document/plugin_devices.h"
#include "pq/views/depth_arcs.h"
#include "pq/views/plugin_editors.h"
#include "pq/views/device_chain/plugin_param_picker.h"
#include "pq/views/file_probes.h"
#include <cstdio>
#include <unordered_map>
#include "pq/views/browser/library_load.h"
#include "pq/views/browser/preset_menu.h"
#include "pq/document/edit_circuit.h"
#include "pq/document/edit_devices.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/racks.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_math.h"
#include "pq/document/lanes.h"
#include "pq/document/wire_depth.h"
#include "pq/views/browser/library.h"
#include "pq/ui/overlay.h"
#include "pq/ui/theme.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/devices/knob_curve_menu.h"
#include "pq/views/device_chain/wiring.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/mixer/audio_from.h"
#include "pq/views/mos_wheel/mos_wheel.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/math_equation.h"
#include "pq/views/panel/panel_window.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/project_patch/circuit_window.h"
#include "pq/views/project_patch/inline_circuit.h"
#include "pq/views/shell/shell.h"

namespace pq::views::project_patch {

using ui::Rect;
using ui::Vec2;

namespace {

ArrangementView* arrangementNear(const ProjectPatchView& self) {
  const ui::Widget* slot = self.home();  // CW.1: also while the view floats in its window
  const ui::Widget* area = slot ? slot->parent() : nullptr;
  return area ? dynamic_cast<ArrangementView*>(area->find("arrangement")) : nullptr;
}

// VS.27: no block of the track is off its main path and in no group: the free rack has nothing in it (buildProjectPatch's pruneFree).
bool nothingFree(const doc::Project& p, doc::TrackId track) {
  const doc::Track* t = track.valid() ? doc::findTrackPtr(p, track) : nullptr;
  if (t == nullptr || t->devices.empty()) return true;
  const doc::MainPath path = doc::mainPath(p, *t);
  const std::vector<const doc::Device*> top = doc::topLevelBlocks(*t);
  return std::all_of(top.begin(), top.end(), [&](const doc::Device* d) { return path.contains(d->id); });
}
// … what is built of it: the rack's band, without a block.
ProjectPatch emptyRack(const doc::Project& p, doc::TrackId track) {
  doc::Project lone;
  if (const doc::Track* t = track.valid() ? doc::findTrackPtr(p, track) : nullptr; t != nullptr) {
    auto bare = std::make_shared<doc::Track>(*t);
    std::unordered_map<uint32_t, bool> active;  // (as its band is in the project: off in a group that is)
    doc::forEachTrack(p, [&](const doc::Track& x, const doc::Track* parent) { active[x.id.value] = x.active && (parent == nullptr || active[parent->id.value]); });
    bare->active = active[track.value];
    bare->devices.clear(), bare->children.clear(), bare->clips.clear(), bare->lanes.clear();
    lone.tracks.push_back(std::move(bare));
  }
  LayoutOptions o;
  o.freeTrack = track.valid() ? track : doc::TrackId{0xFFFFFFFFu};
  return buildProjectPatch(lone, {}, nullptr, o);
}

// VS.53: the graph of `was` is that of `is`, between which only values changed: a value can still bring a send into it or take one
// out (a return's, one that closes a loop), and so can an Audio In that is heard or not.
bool sameGraph(const doc::Project& was, const doc::Project& is) { return doc::conditionalSendsKey(was) == doc::conditionalSendsKey(is); }

float smooth(float t) noexcept {
  t = std::clamp(t, 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

Rect lerpRect(const Rect& a, const Rect& b, float t) noexcept {
  return {a.x0 + (b.x0 - a.x0) * t, a.y0 + (b.y0 - a.y0) * t, a.x1 + (b.x1 - a.x1) * t, a.y1 + (b.y1 - a.y1) * t};
}

}  // namespace

ProjectPatchView::ProjectPatchView(ViewContext& ctx) : Widget("project-patch"), ctx_(ctx) {
  setLayout(ui::LayoutKind::Custom);
  setClipChildren(true);
  canvas_ = &add<ProjectCanvas>(*this);
  ruler_ = &addLaneRuler(*canvas_, *this);
  laneRuler_ = &addCompactLaneRuler(*canvas_, *this);  // TL.4: every lane's thin scrub ruler  // TL.1: over the lanes (hidden in an embedded view: ProjectCanvas::arrange)
  // TX.cables: the cables glow with their signal (polled by the canvas only while a source is live).
  canvas_->cableLevels = [this](std::span<const uint32_t> wires, std::span<float> levels) { cableLevels(wires, levels); };
  canvas_->cableSignalLive = [this] { return cableSignalLive(); };
  // The arrangement's clip popup, shown on a band lane, follows a pan / zoom (an embedded view: overwritten, no lanes).
  canvas_->onSelectionChanged = [this] { syncModulationFocus(); };  // MD.1: the depth arcs follow the selection
  canvas_->onPinsMoved = [this] {
    if (ArrangementView* arr = laneArrangement()) arr->syncClipPopup();
  };
  // MX.18: the view's zoom is relative to the interior it is rooted in (root.cpp): no fixed limits; a step's cap by
  // what is under the pointer.
  canvas_->setZoomLimits(1e-12, 1e12);
  canvas_->onZoomCap = [this](ui::Vec2 device) {
    const double beyond = space_ != nullptr ? space_->zoomCap(device) : 0.0;  // SS.1
    return beyond > 0.0 ? beyond : zoomCapAt(device);
  };
  canvas_->onZoomFloor = [this] { return space_ != nullptr ? space_->zoomFloor() : 0.0; };  // SS.1
  canvas_->onViewMoved = [this] { viewMoved(); };
  canvas_->onMovedByHand = [this] {  // IS.5: the wheel on the way somewhere: the user has the view (it flew on, over what the wheel did)
    if (space_ != nullptr) space_->movedByHand();  // SS.1
    if (!viewAnim_.active) return;
    viewAnim_.active = false;
    animTarget_ = {};
  };
  docSub_ = ctx_.subscribe([this](const doc::StoreEvent& e) { onDocument(e); });
  circuitsSub_ = ctx_.addCircuitsShown([this](std::vector<doc::TrackId>& out) { circuitsShown(out); });  // AF.2
  viewSub_ = ctx_.observe([this](uint32_t bits) {
    if ((bits & view_change::kProject) && stale_ && shown()) sync();  // a project opened: laid out with its view state
    if ((bits & view_change::kProject) && space_ != nullptr) space_->projectChanged();  // SS.1
    if (bits & view_change::kTransport) refreshTransport();
    if (bits & (view_change::kMidiMap | view_change::kKeyboard)) canvas_->markDirty();  // MM.1: the map tints, labels, the pick; VS.19: the S lamps
    if (bits & view_change::kAutomation) refreshAutomation();  // TL.6: overridden / re-enabled
    else if ((bits & view_change::kTransport) && !autoControls_.empty()) applyAutomation();  // TL.6: played, located
    if (bits & view_change::kPrefs) followLayout(ctx_.viewPrefs().circuitLayout), followOrder();  // IS.5, IS.16
    if (bits & view_change::kTimeWindow) timeWindowChanged();  // TL.1: zoomed / scrolled here or in the arrangement
    if (bits & view_change::kModFocus) {  // MD.1: the knobs' depth arcs (faces and opened panels) follow the focus
      // MD.5: another view set the focus (the Device view's cable layer): the selection here sets it again when it is
      // next touched, also to the block it was last set from (the key said "unchanged" and the rings stayed unlit).
      if (ctx_.modulationFocus() != focusSet_) focusKey_.clear();
      canvas_->markDirty();
      for (panel::PanelWindow* w : windows_)
        if (w->visible()) w->markDirty();
    }
    if ((bits & view_change::kWaveforms) && shown()) {  // an overview or a sample window arrived or grew
      damageLanes();
      canvas_->markDirty();  // WF.1: and the faces that draw a sample (a Sampler's well and editor)
      canvas_->wakeFaces();  // CB.1: … whose elements compare their state when polled (nothing else may be running frames)
      for (panel::PanelWindow* w : windows_)
        if (w->visible()) w->markDirty();
    }
    if (bits & view_change::kAnalysis) wakeFaces();  // TX.spectrum: a Spectrum face's tap appeared
    if (bits & view_change::kSignal) {  // KB.3: the engine is active again (a key, MIDI in): the glow, faces, costs poll
      wakeFaces();
      for (panel::PanelWindow* w : windows_)  // bug-mod-ghost: the panel windows' voices and ghosts too
        if (w->visible()) w->wakePanel();
      if (costSource_ != nullptr && showCosts_ && shown() && !costTimer_) pollCosts();
    }
    if (bits & view_change::kPanelFolds) {  // SM.9: a panel's section folded: its block's size (the others stay)
      relayout();
      for (panel::PanelWindow* w : windows_) w->markDirty();
    }
    if (bits & view_change::kWireErrors) {  // WI.2: the link cut (or restored) a wire: its look
      stale_ = true;
      if (shown()) sync();
    }
    if ((bits & view_change::kFreeze) && lowered_ && ctx_.doc() && doc::frozenParts(*ctx_.doc(), ctx_.frozenSlotOf()) != frozen_) {
      stale_ = true;  // VS.53: a frozen track's render plays, or stopped playing (its progress alone changes nothing here)
      if (shown()) sync();
    }
    if (bits & view_change::kResponses) {  // EQ.4b: the response displays on its panels draw the new structure
      canvas_->readWarnings();  // IS.8d: and after a plugin was loaded, or was not found
      canvas_->markDirty();
      for (panel::PanelWindow* w : windows_) w->markDirty();
    }
    if (bits & view_change::kLaneTab) {  // FD.10: the tabs, and every face / panel window showing the module's lane
      canvas_->startPageFlip();  // FD.11: the front page flips in
      canvas_->markDirty();
      wakeFaces();
      for (panel::PanelWindow* w : windows_) w->markDirty();
    }
  });
}

ProjectPatchView::ProjectPatchView(ViewContext& ctx, doc::DeviceId scope) : ProjectPatchView(ctx) {
  scope_ = scope;  // TX.groups: the Device view's group panel (the constructor above bound nothing global)
}

ProjectPatchView::ProjectPatchView(ViewContext& ctx, FreeRack) : ProjectPatchView(ctx) {
  freeRack_ = true;  // TX.free-rack: the Device view's free-device rack (setRackTrack picks the track)
  // TMM.13-fix2 (MM review "UI and aesthetic" 9): it reads from the left, as the chain under it (centred, its left
  // 300 px stayed empty).
  canvas_->setFitAlignLeft(true);
}

void ProjectPatchView::setRackTrack(doc::TrackId track) {
  if (!freeRack_ || track == rackTrack_) return;
  rackTrack_ = track;
  stale_ = true;
  fitted_ = false;  // another track's devices: fit them
  invalidateArrange();
  markDirty();
}

ProjectPatchView::~ProjectPatchView() {
  if (editorsListening_ != nullptr && editorsListening_ == ctx_.pluginEditors()) editorsListening_->setLayoutListener(this, {});  // VP.6
  laneAbort();  // TX.lane-edit: no drag of the arrangement's editor may outlive the windows' surface
  if (valueGesture_ && ctx_.store().inGesture()) (void)ctx_.store().cancelGesture();
  if (embedded()) return;  // TX.groups / TX.free-rack: an embedded view bound no actions of the main one
  ctx_.clearViewAction("view.togglePatch");
  ctx_.clearViewAction("view.trackCircuit");
  ctx_.setCircuitOpener({});
}

void ProjectPatchView::circuitsShown(std::vector<doc::TrackId>& out) const {
  if (!shown() || tree() == nullptr) return;
  const ui::IRect on = tree()->shownPart(*canvas_, canvas_->rect());
  if (on.empty()) return;
  const ProjectPatch& pp = patch();
  const double zoom = canvas_->view().zoom;
  uint32_t last = kNone;
  for (const Node& n : pp.nodes) {
    if (n.kind != NodeKind::Device || n.folded || n.band >= pp.bands.size() || n.band == last) continue;
    const bool area = n.circuit && zoom >= n.minZoom && zoom * static_cast<double>(n.areaScale) >= static_cast<double>(metrics::kAreaEditZoom);
    if (!(embedded() || n.expanded || (n.group && n.groupOpen) || area)) continue;
    const ui::Rect r = canvas_->deviceRect(n.x, n.y, n.w, n.h);
    if (r.x1 <= static_cast<float>(on.x) || r.x0 >= static_cast<float>(on.right()) || r.y1 <= static_cast<float>(on.y) ||
        r.y0 >= static_cast<float>(on.bottom()))
      continue;
    out.push_back(pp.bands[n.band].track);
    last = n.band;
  }
}

// ---- shown and the morph --------------------------------------------------------------------------------------------

bool ProjectPatchView::shown() const noexcept {
  if (embedded()) {  // TX.free-rack: an embedded view is shown while every ancestor is (the detail area, its mode)
    for (const Widget* w = this; w != nullptr; w = w->parent())
      if (!w->visible()) return false;
    return tree() != nullptr;
  }
  const Widget* slot = parent();
  return slot && slot->visible() && visible();
}

void ProjectPatchView::toggle() {
  if (morph_.active) {  // reverse the running morph
    beginMorph(!morph_.in);
    return;
  }
  setShown(!shown(), true);
}

void ProjectPatchView::setShown(bool on, bool animate) {
  Widget* slot = home();
  if (slot == nullptr) return;
  if (!animate && morph_.active) {
    morph_.active = false;
    canvas_->setVisible(true);
  }
  if (on == shown() && !morph_.active) return;
  ArrangementView* arr = arrangementNear(*this);
  // CW.1: Floating: in its window beside the arrangement (which stays shown), no morph.
  const bool canFloat = !embedded() && floats && placeFloating;
  if (!on && canFloat && floating()) {
    placeFloating(false);  // the window closes; floatingClosed() follows
    return;
  }
  const bool fl = on && canFloat && floats();
  if (fl || wholeSong()) animate = false;  // (IS.5: there are no lanes that the arrangement's could become)
  const bool fresh = !fitted_;
  if (on) {
    if (!fl && hideOthers) hideOthers();
    if (fl) placeFloating(true);
    else slot->setVisible(true);
    ensureTimeWindow();  // TL.1: the lanes show the arrangement's time window (set by it once it was laid out)
    if (arr != nullptr && !wholeSong()) leaveRoots();  // MX.18: shown beside the arrangement at its rows (viewForArrangement)
    (void)laneEditReady();  // TX.lane-edit: the windows get the arrangement's selection damage from now on
    const std::vector<doc::TrackId> chosen = embedded() ? std::vector<doc::TrackId>{} : selectedTracks();
    if (!embedded()) (void)setShownTracks(chosen);  // CV.2
    stale_ = stale_ || built_ != ctx_.doc() || (!patch_.scoped && patch_.islands.empty() && patch_.mixerColumn != floating());  // (CI.2)
    if (!stale_) {  // TL.2: lanes shown / hidden in the arrangement meanwhile
      std::vector<SubLaneSpec> now;
      collectSubLanes(now);
      stale_ = now != subSpecs_;
    }
    sync();
    refreshAutomation();  // TL.6: what changed while hidden (overrides, lanes)
    if (wholeSong() && tree() != nullptr) {
      // IS.5: at once on what is selected; opened again, the camera goes there from where it was.
      if (pathBar_ != nullptr) pathBar_->showSwitch(!floating());
      tree()->layoutNow();
      const bool there = chosen == followed_;
      followed_ = chosen;
      if (fresh && (chosen.empty() || !goToTracks(chosen, false))) (void)goToLevel({}, false);
      else if (!fresh && !there) (void)goToTracks(chosen);
    } else if (fl && tree() != nullptr) {
      // CW.1: in its window, the selected track's band framed (none: the whole project).
      tree()->layoutNow();
      // CI.1: the window opens on the selected track(s), every other one (in a selected group; with allTracks) minimised.
      if (!chosen.empty()) foldAllBut(chosen);
      frameTracks(chosen);
      fitted_ = true;
    } else if (arr != nullptr && tree() != nullptr) {
      if (openBands(chosen)) relayout();  // CV.2 (the floating window may have folded them)
      tree()->layoutNow();  // the arrangement's rows, the canvas's rect
      canvas_->setView(viewForArrangement());
      fitted_ = true;
    }
    if (animate && arr != nullptr && tree() != nullptr) {
      captureArrangement();
      beginMorph(true);
    } else {
      canvas_->setVisible(true);
    }
    if (arr && !fl) arr->setVisible(false);
    if (tree()) tree()->setFocus(canvas_);
    if (costSource_ != nullptr && showCosts_) {  // the labels measure only while shown
      costSource_->setCostMetering(true);
      pollCosts();
    }
    refreshTransport();
  } else {
    if (animate && arr != nullptr && tree() != nullptr) {
      captureArrangement();
      beginMorph(false);
      return;  // hidden when the morph ends
    }
    slot->setVisible(false);
    if (space_ != nullptr) space_->hidden();  // SS.3
    canvas_->hideFaces();  // SM.10: off the screen (a face's voice reader may stop sampling)
    if (costSource_ != nullptr && showCosts_) costSource_->setCostMetering(false);
    refreshTransport();  // hidden: the playhead timer stops
    if (arr) {
      arr->setVisible(true);
      if (tree()) tree()->setFocus(arr);
    }
  }
  markDirty();
}

void ProjectPatchView::floatingClosed() {
  if (space_ != nullptr) space_->hidden();  // SS.3
  canvas_->hideFaces();  // SM.10
  if (costSource_ != nullptr && showCosts_) costSource_->setCostMetering(false);
  refreshTransport();  // hidden: the playhead timer stops
  if (ArrangementView* arr = arrangementNear(*this); arr != nullptr && tree() != nullptr && tree()->focus() == nullptr)
    tree()->setFocus(arr);
  markDirty();
}

ui::Rect ProjectPatchView::morphBandRect(uint32_t band) const noexcept {
  if (!morph_.active || band >= morph_.bands.size()) return {};
  return lerpRect(morph_.bands[band].lane, morph_.bands[band].band, smooth(morph_.t));
}

void ProjectPatchView::beginMorph(bool in) {
  const float t = morph_.active ? morph_.t : (in ? 0.0f : 1.0f);
  morph_.active = true;
  morph_.in = in;
  morph_.start = -1.0;
  morph_.t = t;
  // Resume from where a reversed morph was: the start time is set at the next frame, shifted by the progress made.
  morph_.resumeFrom = in ? t : 1.0f - t;
  canvas_->setVisible(false);
  if (ArrangementView* arr = arrangementNear(*this)) arr->setVisible(false);
  requestFrame();
  markDirty();
}

void ProjectPatchView::finishMorph() {
  morph_.active = false;
  // SW.B2: the focus moves to the view now shown only while it is where the toggle left it (nowhere, this view or the
  // arrangement): a menu opened during the morph (a right-click in the clip view) kept its focus (the morph's end took
  // it, and no Esc reached the menu again).
  ArrangementView* arrangement = arrangementNear(*this);
  const ui::Widget* f = tree() ? tree()->focus() : nullptr;
  const bool mayFocus = f == nullptr || f == this || isAncestorOf(*f) ||
                        (arrangement != nullptr && (f == arrangement || arrangement->isAncestorOf(*f)));
  if (morph_.in) {
    morph_.t = 1.0f;
    canvas_->setVisible(true);
    if (tree() && mayFocus) tree()->setFocus(canvas_);
  } else {
    morph_.t = 0.0f;
    canvas_->setVisible(true);
    if (Widget* slot = home()) slot->setVisible(false);
    canvas_->hideFaces();  // SM.10
    if (costSource_ != nullptr && showCosts_) costSource_->setCostMetering(false);
    refreshTransport();
    if (arrangement != nullptr) {
      arrangement->setVisible(true);
      if (tree() && mayFocus) tree()->setFocus(arrangement);
    }
  }
  markDirty();
}

// Where the canvas starts (BR.patch-io, user 2026-11-13: entering circuit mode "should spawn proportional to the project;
// it should at least horizontally take up the screen and vertically be showing the same modules that were open and
// visible"): the project's whole width across the canvas (a margin each side; centred), and the band of the first lane
// the arrangement shows at the canvas's top, under the time ruler.
circuit::CircuitCanvas::View ProjectPatchView::viewForArrangement() const {
  circuit::CircuitCanvas::View v;
  const ArrangementView* arr = arrangementNear(*this);
  const float us = tree() ? tree()->scale() : 1.0f;
  if (arr == nullptr || patch_.bands.empty()) return canvas_->view();
  const ui::IRect r = canvas_->rect().w > 0 ? canvas_->rect() : (parent() ? parent()->rect() : rect());
  constexpr double kMargin = 16.0, kMaxZoom = 1.5;
  const double lw = std::max(1, r.w) / static_cast<double>(us);
  const double contentW = std::max(1.0, static_cast<double>(patch_.x1 - patch_.x0));
  v.zoom = std::clamp(lw / (contentW + 2.0 * kMargin), circuit::CircuitCanvas::kMinZoom, kMaxZoom);
  v.x = static_cast<double>(patch_.x0 + patch_.x1) * 0.5 - lw / v.zoom * 0.5;
  const double top = static_cast<double>(rulerInset()) / static_cast<double>(us) + 6.0;  // logical px over the first band
  v.y = static_cast<double>(patch_.y0) - top / v.zoom;
  const ui::IRect vp = arr->lanesViewport();
  for (size_t i = 0; i < arr->rows().size(); ++i) {
    const ui::IRect lr = arr->rowLaneRect(static_cast<int32_t>(i));
    if (lr.bottom() <= vp.y) continue;
    const uint32_t b = patch_.bandOf(arr->rows()[i].id);
    if (b == kNone && patch_.partial) continue;  // CV.2: the first row in view that is shown
    if (b == kNone) break;
    // A group's band: its container's top (the frame around it and its members starts there).
    const Band& band = patch_.bands[b];
    const float y = band.kind == doc::TrackKind::Group ? band.cy0 : band.y;
    v.y = static_cast<double>(y) - top / v.zoom;
    break;
  }
  return v;
}

void ProjectPatchView::captureArrangement() {
  morph_.bands.assign(patch_.bands.size(), {});
  morph_.clips.clear();
  morph_.nodes.clear();
  ArrangementView* arr = arrangementNear(*this);
  const ui::IRect area = parent() ? parent()->rect() : rect();
  const float us = tree() ? tree()->scale() : 1.0f;
  // The bands on the canvas (its view now: set for a morph in, the user's for a morph out).
  const circuit::CircuitCanvas::View cv = canvas_->view();
  const float k = static_cast<float>(cv.zoom) * us;
  auto dev = [&](float wx, float wy) {
    return Vec2{static_cast<float>(area.x) + static_cast<float>((wx - cv.x) * k), static_cast<float>(area.y) + static_cast<float>((wy - cv.y) * k)};
  };
  auto devRect = [&](float x, float y, float w, float h) {
    const Vec2 a = dev(x, y), b = dev(x + w, y + h);
    return Rect{a.x, a.y, b.x, b.y};
  };
  std::vector<int32_t> laneOf(patch_.bands.size(), -1);  // −2: pinned row
  std::vector<Rect> lane(patch_.bands.size());
  bool any = false;
  if (arr != nullptr) {
    const auto rows = arr->rows();
    for (size_t i = 0; i < rows.size(); ++i) {
      const uint32_t b = patch_.bandOf(rows[i].id);
      if (b == kNone) continue;
      const ui::IRect r = arr->rowLaneRect(static_cast<int32_t>(i));
      lane[b] = {static_cast<float>(area.x), static_cast<float>(r.y), static_cast<float>(area.right()), static_cast<float>(r.bottom())};
      laneOf[b] = static_cast<int32_t>(i);
      any = true;
    }
    const auto bottom = arr->bottomRows();
    for (size_t i = 0; i < bottom.size(); ++i) {
      const uint32_t b = patch_.bandOf(bottom[i].id);
      if (b == kNone) continue;
      const ui::IRect r = arr->pinnedRowRect(i);
      lane[b] = {static_cast<float>(area.x), static_cast<float>(r.y), static_cast<float>(area.right()), static_cast<float>(r.bottom())};
      laneOf[b] = -2;
      any = true;
    }
  }
  for (uint32_t b = 0; b < patch_.bands.size(); ++b) {
    const Band& band = patch_.bands[b];
    Rect lr;
    if (laneOf[b] != -1) {
      lr = lane[b];
    } else {  // a member of a folded group: from the bottom of the nearest shown ancestor's lane
      int32_t p = band.parent;
      while (p >= 0 && laneOf[static_cast<size_t>(p)] == -1) p = patch_.bands[static_cast<size_t>(p)].parent;
      const Rect pr = p >= 0 ? lane[static_cast<size_t>(p)] : Rect{static_cast<float>(area.x), static_cast<float>(area.bottom()),
                                                                     static_cast<float>(area.right()), static_cast<float>(area.bottom())};
      lr = {pr.x0, pr.y1, pr.x1, pr.y1};
    }
    morph_.bands[b].lane = lr;
    morph_.bands[b].band = devRect(band.x0, band.y, band.x1 - band.x0, band.h);
  }
  (void)any;
  // Clips: those the arrangement shows collapse into their source's strip.
  if (arr != nullptr) {
    const ui::IRect vp = arr->lanesViewport();
    const doc::Project& p = *ctx_.doc();
    const double t0 = ctx_.timeWindow().start, span = std::max(1.0, ctx_.timeWindow().span);
    for (uint32_t b = 0; b < patch_.bands.size() && morph_.clips.size() < 1024; ++b) {
      const Band& band = patch_.bands[b];
      if ((band.kind != doc::TrackKind::Midi && band.kind != doc::TrackKind::Audio) || laneOf[b] < 0) continue;
      const doc::Track* t = doc::findTrackPtr(p, band.track);
      if (t == nullptr) continue;
      for (const doc::ClipSlot& c : t->clips) {
        const ui::IRect r = arr->clipRect({band.track, c.id});
        const ui::IRect v = ui::intersect(r, vp);
        if (v.empty()) continue;
        Morph::ClipGeom g;
        g.lane = v.toRect();
        g.band = b;
        // TL.1: into the band's lane over the shared time window (clips outside it shrink onto its edges).
        g.u0 = static_cast<float>(std::clamp((static_cast<double>(c.start()) - t0) / span, 0.0, 1.0));
        g.u1 = static_cast<float>(std::clamp((static_cast<double>(c.end()) - t0) / span, 0.0, 1.0));
        g.colour = c.colour().rgb;
        morph_.clips.push_back(g);
        if (morph_.clips.size() >= 1024) break;
      }
    }
  }
  for (uint32_t n = 0; n < patch_.nodes.size(); ++n) {
    const Node& nd = patch_.nodes[n];
    morph_.nodes.push_back({devRect(nd.x, nd.y, nd.w, nd.h), nd.band, n});
  }
}

namespace {
// IS.5: from one track to another. As the zoom goes from the one's to the other's it goes out in between until both are about in
// view, the further the more, and the middle travels evenly over the SCREEN: one sees the way, and nothing races by.
// hw, hh: half the canvas in logical px; e: 0 … 1.
circuit::CircuitCanvas::View flight(const circuit::CircuitCanvas::View& a, const circuit::CircuitCanvas::View& b, double hw, double hh,
                                    double e) noexcept {
  const double ax = a.x + hw / a.zoom, ay = a.y + hh / a.zoom, bx = b.x + hw / b.zoom, by = b.y + hh / b.zoom;
  const double la = std::log(a.zoom), lb = std::log(b.zoom);
  const double need = std::log(0.8 * std::min(2.0 * hw / std::max(std::fabs(bx - ax), 1e-9), 2.0 * hh / std::max(std::fabs(by - ay), 1e-9)));
  const double out = std::max(0.0, std::min(la, lb) - need);
  const auto zoomAt = [&](double t) { return la + (lb - la) * t - out * 4.0 * t * (1.0 - t); };
  // The way done: ∫ 1 / zoom, by Simpson's rule.
  const auto way = [&](double t0, double t1) {
    constexpr int kSteps = 16;
    double s = 0.0;
    for (int i = 0; i <= kSteps; ++i)
      s += (i == 0 || i == kSteps ? 1.0 : i % 2 != 0 ? 4.0 : 2.0) * std::exp(la - zoomAt(t0 + (t1 - t0) * i / kSteps));
    return s * (t1 - t0);
  };
  const double done = way(0.0, e), left = way(e, 1.0), k = done / std::max(done + left, 1e-300);
  circuit::CircuitCanvas::View v;
  v.zoom = std::exp(zoomAt(e));
  v.x = ax + (bx - ax) * k - hw / v.zoom;
  v.y = ay + (by - ay) * k - hh / v.zoom;
  return v;
}
}  // namespace

void ProjectPatchView::onFrame(double now) {
  if (rebuildDeferred_ && shown()) sync();  // BR.B: a rebuild asked for during the canvas's paint
  if (std::exchange(reframe_, false) && wholeSong() && goTo(framed_, false)) framedView_ = canvas_->view();  // IS.5: another size: all of it again
  if (rootCheck_) {
    rootCheck();  // MX.18: the view moved: the interior it is rooted in
    readLevels();
  }
  // GU.5: windows whose group went (hidden at once by syncWindows) are removed here, outside any event of theirs.
  if (windowsStale_) {
    windowsStale_ = false;
    const doc::Snapshot& snap = ctx_.doc();
    for (size_t i = windows_.size(); i-- > 0;) {
      panel::PanelWindow* w = windows_[i];
      if (snap && doc::findDevice(*snap, w->group()).device != nullptr) continue;
      windows_.erase(windows_.begin() + static_cast<std::ptrdiff_t>(i));
      (void)removeChild(*w);
    }
  }
  // TX.node-menu: the push-apart after a spawn steps with the frame clock until the blocks are apart and at rest.
  if (pushing()) {
    if (push_.last < 0.0) push_.last = now - 1.0 / 60.0;
    const double dt = std::clamp(now - push_.last, 0.0, 0.05);
    push_.last = now;
    const bool moving = stepPush(dt);
    applyPush();
    ++push_.frames;
    if (moving && push_.frames < 240) {
      requestFrame();
    } else {
      push_.bodies.clear();
      (void)startPush(true);  // TX.block-drag: what the push grew into, next
    }
  }
  if (morph_.active) {
    if (morph_.start < 0.0) morph_.start = now - static_cast<double>(morph_.resumeFrom) * kMorphSeconds;
    const float p = static_cast<float>(std::clamp((now - morph_.start) / kMorphSeconds, 0.0, 1.0));
    morph_.t = morph_.in ? p : 1.0f - p;
    ++stats_.morphFrames;
    markDirty();
    if (p >= 1.0f) finishMorph();
    else requestFrame();
  }
  if (viewAnim_.active) {
    if (viewAnim_.start < 0.0) viewAnim_.start = now;
    // MX.18: towards a container: where that is in the frame the view is rooted in now (the roots change on the way).
    if (animTarget_.on) {
      circuit::CircuitCanvas::View to;
      if (animTargetView(to)) viewAnim_.to = to;
    }
    const bool far = animTarget_.on && animTarget_.inProject();  // IS.5
    const double p = std::clamp((now - viewAnim_.start) / (far ? (space_ != nullptr ? space_->flightSeconds() : kFlightSeconds) : kViewAnimSeconds), 0.0, 1.0);
    const double e = static_cast<double>(smooth(static_cast<float>(p)));
    // Zoom interpolated geometrically, the centre linearly in world units.
    const double z = viewAnim_.from.zoom * std::pow(viewAnim_.to.zoom / viewAnim_.from.zoom, e);
    const ui::IRect r = canvas_->rect();
    const double us = tree() ? tree()->scale() : 1.0;
    const double hw = r.w / us * 0.5, hh = r.h / us * 0.5;
    const double cx0 = viewAnim_.from.x + hw / viewAnim_.from.zoom, cy0 = viewAnim_.from.y + hh / viewAnim_.from.zoom;
    const double cx1 = viewAnim_.to.x + hw / viewAnim_.to.zoom, cy1 = viewAnim_.to.y + hh / viewAnim_.to.zoom;
    double cx = cx0 + (cx1 - cx0) * e, cy = cy0 + (cy1 - cy0) * e;
    // MX.18: into or out of an interior the zoom changes by orders of magnitude: the centre moves so that the far
    // end's centre travels in a straight line ON SCREEN (linear in world units it would leave the canvas on the way).
    if (animTarget_.on) {
      const bool in = viewAnim_.to.zoom >= viewAnim_.from.zoom;
      const double k = in ? viewAnim_.from.zoom * (1.0 - e) / z : viewAnim_.to.zoom * e / z;
      cx = in ? cx1 - (cx1 - cx0) * k : cx0 + (cx1 - cx0) * k;
      cy = in ? cy1 - (cy1 - cy0) * k : cy0 + (cy1 - cy0) * k;
    }
    circuit::CircuitCanvas::View v;
    v.zoom = z;
    v.x = cx - hw / z;
    v.y = cy - hh / z;
    if (animTarget_.on && animTarget_.inProject()) v = flight(viewAnim_.from, viewAnim_.to, hw, hh, e);  // IS.5
    canvas_->setView(p >= 1.0 ? viewAnim_.to : v);
    if (p >= 1.0) {
      viewAnim_.active = false;
      if (std::exchange(animTarget_.on, false)) framedView_ = canvas_->view();  // IS.5
    } else {
      requestFrame();
    }
  }
  if (space_ != nullptr) space_->onFrame(now);  // SS.1: the islands around the song on their way; a song reached
}

void ProjectPatchView::arrange(ui::LayoutPass& pass) {
  // IS.5: the path bar over the canvas.
  const int32_t bar = pathBar_ != nullptr && pathBar_->visible() ? std::min(rect().h, pass.px(PathBar::kHeight)) : 0;
  if (pathBar_ != nullptr) pass.place(*pathBar_, {rect().x, rect().y, rect().w, bar});
  const ui::IRect before = canvas_->rect(), under{rect().x, rect().y + bar, rect().w, rect().h - bar};
  if (bar > 0 && (before.w != under.w || before.h != under.h) && (framedNow() || reframe_)) {
    reframe_ = true;
    requestFrame();
  }
  pass.place(*canvas_, under);
  // GU.5: the panel windows over the canvas, where their view state puts them (logical px from the view's top-left),
  // kept so their title bars stay reachable; none while the view morphs.
  for (panel::PanelWindow* w : windows_) {
    if (!w->visible()) continue;
    const doc::PanelWindowView& st = w->state();
    if (morph_.active || rect().w <= 0 || rect().h <= 0) {
      pass.place(*w, {});
      continue;
    }
    const int32_t ww = std::min(rect().w, pass.px(std::max(st.w, panel::PanelWindow::kMinW)));
    const int32_t hh = st.minimised ? pass.px(panel::PanelWindow::kTitleH) : std::min(rect().h, pass.px(std::max(st.h, panel::PanelWindow::kMinH)));
    const int32_t keep = pass.px(48.0f);
    const int32_t x = std::clamp(rect().x + pass.px(st.x), rect().x - ww + keep, rect().right() - keep);
    const int32_t y = std::clamp(rect().y + pass.px(st.y), rect().y + bar, std::max(rect().y + bar, rect().bottom() - pass.px(panel::PanelWindow::kTitleH)));
    pass.place(*w, {x, y, ww, hh});
  }
  // TX.groups: an embedded view (a group's panel) builds itself once it has a size (it fits the capsule then).
  if (embedded() && rect().w > 0 && rect().h > 0 && (stale_ || built_ != ctx_.doc())) sync();
  // TX.free-rack: the rack's height was dragged: its contents fit again, unless the user moved the view since.
  if (freeRack_ && fitted_ && rect().w > 0 && rect().h > 0 && !(rect() == fitRect_)) {
    const circuit::CircuitCanvas::View v = canvas_->view();
    if (v.x == fitView_.x && v.y == fitView_.y && v.zoom == fitView_.zoom) fitEmbedded();
  }
}

void ProjectPatchView::paint(ui::PaintContext& ctx) {
  if (!morph_.active) return;  // the canvas paints the patch
  const auto t0 = std::chrono::steady_clock::now();
  const ui::Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  ui::DrawList& dl = ctx.dl;
  const float e = smooth(morph_.t);
  dl.pushClip(rect().toRect());
  dl.addRectFilled(ui::intersect(rect(), ctx.clip).toRect(), ui::lerp(th->arrangement.background, th->circuit.background, e));
  const doc::Project& p = *ctx_.doc();
  // Bands: from the lane rect to the band rect.
  std::vector<Rect> now(morph_.bands.size());
  for (size_t b = 0; b < morph_.bands.size() && b < patch_.bands.size(); ++b) {
    const Band& band = patch_.bands[b];
    const Rect r = lerpRect(morph_.bands[b].lane, morph_.bands[b].band, e);
    now[b] = r;
    const ui::Rgba col = ui::hex(band.colour);
    const ui::Rgba laneCol = th->arrangement.lane;
    const ui::Rgba bandCol = ui::lerp(th->circuit.background, col, band.active ? 0.14f : 0.06f);
    if (r.y1 - r.y0 >= 0.5f) {
      dl.addRectFilled(r, ui::lerp(laneCol, bandCol, e));
      dl.addRectFilled({r.x0, r.y0, r.x0 + std::max(2.0f, std::round(3.0f * ctx.scale.factor)), r.y1}, ui::mulAlpha(col, e));
      dl.addHLine(r.x0, r.x1, r.y1 - 0.5f, ui::mulAlpha(th->arrangement.separator, 1.0f - e), 1.0f);
    }
    if (e > 0.5f && ctx.res.uiFonts && r.y1 - r.y0 > 12.0f) {
      const ui::IRect tr{static_cast<int32_t>(r.x0) + 8, static_cast<int32_t>(r.y0) + 2, static_cast<int32_t>(r.x1 - r.x0) - 16,
                         static_cast<int32_t>(std::min(16.0f * ctx.scale.factor, r.y1 - r.y0 - 2.0f))};
      paint::text(ctx, ctx.res.uiFonts->small, tr, band.name, ui::mulAlpha(th->circuit.symbolText, (e - 0.5f) * 2.0f), ui::TextAlign::Left);
    }
  }
  // Nodes fade in, moving with their band.
  const float na = std::clamp((e - 0.3f) / 0.7f, 0.0f, 1.0f);
  if (na > 0.0f)
    for (const Morph::NodeGeom& g : morph_.nodes) {
      if (g.band >= now.size()) continue;
      const Rect& br = morph_.bands[g.band].band;
      const float dx = now[g.band].x0 - br.x0, dy = now[g.band].y0 - br.y0;
      const Rect r{g.end.x0 + dx, g.end.y0 + dy, g.end.x1 + dx, g.end.y1 + dy};
      if (r.x1 < static_cast<float>(ctx.clip.x) || r.x0 > static_cast<float>(ctx.clip.right()) || r.y1 < static_cast<float>(ctx.clip.y) ||
          r.y0 > static_cast<float>(ctx.clip.bottom()))
        continue;
      if (g.node >= patch_.nodes.size() || patch_.nodes[g.node].folded) continue;  // TL.1: hidden on a folded band
      const bool source = playsTrack(patch_.nodes[g.node].kind);
      if (source) {  // TL.1: the band's lane (the arrangement's lane colour all along: it is the same lane)
        dl.addRectFilled(r, th->arrangement.lane);
        continue;
      }
      const float a = na;
      dl.addRectFilled(r, ui::mulAlpha(th->circuit.symbolFill, a));
      dl.addRectStroke(r, ui::mulAlpha(th->circuit.symbolStroke, a), 1.0f);
    }
  // Clips: from their place in the arrangement's lane into the band's lane (TL.1: the same time window).
  for (const Morph::ClipGeom& c : morph_.clips) {
    if (c.band >= now.size() || c.band >= patch_.bands.size()) continue;  // (SW-A-10: the model's own indices only)
    const Band& band = patch_.bands[c.band];
    if (band.source == kNone || band.source >= morph_.nodes.size()) continue;
    const Rect& br = morph_.bands[c.band].band;
    const float dx = now[c.band].x0 - br.x0, dy = now[c.band].y0 - br.y0;
    const Rect strip = morph_.nodes[band.source].end;
    const Rect sr{strip.x0 + dx, strip.y0 + dy, strip.x1 + dx, strip.y1 + dy};
    const float sw = sr.x1 - sr.x0;
    const Rect end{sr.x0 + c.u0 * sw, sr.y0, std::max(sr.x0 + c.u1 * sw, sr.x0 + c.u0 * sw + 1.0f), sr.y1};
    const Rect r = lerpRect(c.lane, end, e);
    dl.addRectFilled(r, ui::hex(c.colour));
  }
  dl.popClip();
  (void)p;
  stats_.lastMorphPaintMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// ---- the model ------------------------------------------------------------------------------------------------------

void ProjectPatchView::sync() {
  if (!stale_ && built_ == ctx_.doc()) return;
  rebuild();
}

void ProjectPatchView::rebuild() {
  // BR.B: never under the canvas's paint (a face's paint that edits the document reaches onDocument there: a group
  // panel rebuilt under an open drag cancels the drag's gesture). Rebuilding then replaced the canvas's faces under its
  // paintFaces loop (the 2026-11-19 crash); the next frame rebuilds instead.
  if (canvas_->painting()) {
    stale_ = true;
    rebuildDeferred_ = true;
    requestFrame();
    return;
  }
  const auto t0 = std::chrono::steady_clock::now();
  stale_ = false;
  rebuildDeferred_ = false;
  const doc::Snapshot snap = ctx_.doc();
  const doc::DeviceLibrary* devlib = ctx_.deviceLibrary();
  // A nudge, an opened device or (TL.1) a cable's tap moved: the same graph.
  // PF.2 (survey #9): the playback link's lowering of this very snapshot when it has handed one over (shown after edits
  // made while hidden, the link already compiled them): no second lowering here. After an edit while shown the link's
  // comes a debounce later, so the view lowers itself then (a model of the new document over the old graph would
  // mismatch for that while). VS.27: one for all circuits that are shown (ViewContext::viewLowering).
  // VS.53: the link's of an older snapshot too, when only values changed since: currentLowering has none after a structure. Where a
  // frozen track plays its render the link's has no blocks of it and one made here has them, which draws the same (frozen_); only one
  // with a render that plays no more is of no use.
  const std::function<uint32_t(doc::TrackId)> slots = ctx_.frozenSlotOf();
  frozen_ = doc::frozenParts(*snap, slots);
  doc::Snapshot sharedFrom;
  std::shared_ptr<const doc::LoweredProject> shared =
      ctx_.loweringProvided() ? ctx_.currentLowering(&sharedFrom) : nullptr;
  const bool bare = freeRack_ && nothingFree(*snap, rackTrack_);
  const bool needLower = !bare && (!lowered_ || loweredFor_ != snap || loweredWith_ != devlib || !doc::playsTheseRenders(*lowered_, slots));
  stats_.lastLowerMs = 0.0;
  if (bare) {  // (it stays behind: made anew when there is something to show)
    lowered_ = nullptr, loweredFor_ = nullptr;
  }
  if (needLower && shared && (sharedFrom == snap || sameGraph(*sharedFrom, *snap)) && doc::playsTheseRenders(*shared, slots)) {
    lowered_ = std::move(shared);
    ctx_.setViewLowering(lowered_);
    loweredWith_ = devlib;
    loweredFor_ = snap;
    ++stats_.sharedLowerings;
  } else if (needLower) {
    const Result<std::shared_ptr<const doc::LoweredProject>> low = ctx_.viewLowering(lowered_.get());
    if (!low) {
      ctx_.setStatus("Project patch: " + low.error().message);
      lowered_ = std::make_shared<doc::LoweredProject>();
    } else {
      lowered_ = *low;
    }
    loweredWith_ = devlib;
    loweredFor_ = snap;
    stats_.lastLowerMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  }
  // PF.2: a re-layout of the same document (a resize, a nudge, a fold) skips what only a document change can change
  // (the song's end, ids gone, groups seen for the first time).
  const bool sameDoc = built_ == snap;
  const bool ours = wholeSong() && viewIsOurs();  // IS.7b
  // SW-A-10: a document change during the morph (an undo, a recording landing) ends it: its geometry is the old model's
  // (node and band indices), which the new one replaces now.
  if (!sameDoc && morph_.active) finishMorph();
  const doc::Snapshot last = std::exchange(built_, snap);
  if (!sameDoc) {
    songEnd_ = 8 * kTicksPerWhole;
    doc::forEachTrack(*snap, [&](const doc::Track& t, const doc::Track*) {
      for (const doc::ClipSlot& c : t.clips) songEnd_ = std::max(songEnd_, c.end());
    });
  }
  // GU.11: only a group has an inside (it opens as its capsule: closedGroups_); no block expands to a scene of its own.
  std::vector<ExpandedSize> sizes;
  std::vector<InnerScene> inner;
  // A group gone from the document keeps its open / closed state here (closedGroups_): ids are never
  // reused, and an undo brings it back with the same id, as the user left it (not opened: it is not new to seenGroups_).
  if (!sameDoc) {
    if (focus_.valid() && ctx_.findDevice(focus_).device == nullptr) focus_ = {};
  }
  // MX.18: a level of the root path whose group or area is gone (a delete, an undo): the nearest that is still there.
  dropLostRoots(*snap);
  // CV.2: a shown track gone (a delete, an undo): the others; none left: the whole project.
  if (!sameDoc) std::erase_if(shownTracks_, [&](doc::TrackId t) { return doc::findTrackPtr(*snap, t) == nullptr; });
  LayoutOptions opt;
  opt.onlyTracks = shownTracks_;
  opt.root = root();
  opt.mixerColumn = !embedded() && floating();  // CI.2
  if (!embedded()) opt.layout = layout_;        // IS.4
  opt.islandOrder = ctx_.viewPrefs().islandOrder;  // IS.16
  // Another order, a shuffle, or its undo: all of it lies elsewhere.
  const auto shuffles = [&](const doc::Snapshot& s) { return s && s->circuitPlaces && layout_ ? s->circuitPlaces->of(*layout_).shuffles : 0; };
  const bool anew = wholeSong() && fitted_ && (opt.arrangement() != arrangement_ || shuffles(last) != shuffles(snap));
  std::optional<CablesStill> still;
  if (anew) still.emplace(*canvas_);
  if (const ui::IRect r = canvas_->rect(); (!fitted_ || anew) && r.w > 0 && r.h > 0) aspect_ = static_cast<float>(r.w) / static_cast<float>(r.h);
  if (const float as = !fitted_ && space_ != nullptr ? space_->laidOutFor() : 0.0f; as > 0.0f) aspect_ = as;  // SS.2: it was seen like that
  opt.aspect = aspect_;
  opt.layoutCache = &layoutCache_;
  opt.snapshot = snap;
  opt.lowering = lowered_;
  opt.frozen = &frozen_;
  opt.metaOnly = !sameDoc && !needLower;  // SW-A-04: a view-only change (the lowering kept: loweredFor_)
  opt.expanded = sizes;
  opt.expandedMixers = expandedMixers_;
  opt.nudges = &ctx_.store().view().patchNudges;
  opt.view = &ctx_.store().view();  // IS.7b
  opt.panelViews = &ctx_.store().view().panelWindows;  // SM.9
  // AP.9: a device whose type supplies its panel is drawn as it (as a closed group is: typePanelOf).
  if (!sameDoc) std::erase_if(typePanels_, [&](const auto& e) { return ctx_.findDevice(doc::DeviceId{e.first}).device == nullptr; });
  opt.typePanel = [this](const doc::Device& d) { return typePanelOf(d); };
  // VP.6: plugin devices in Node mode are their editors (the editor host knows the size once the editor is open, and
  // says when it changes: lay out again).
  if (PluginEditors* pe = ctx_.pluginEditors(); pe != nullptr) {
    if (editorsListening_ != pe) {
      editorsListening_ = pe;
      pe->setLayoutListener(this, [this] {  // at the next frame (it may come from inside a face's own event)
        stale_ = true;
        rebuildDeferred_ = true;
        requestFrame();
      });
    }
    opt.editorFace = [this, pe](const doc::Device& d) -> std::optional<ui::Vec2> {
      if (ctx_.store().view().editorMode(d.id.value) != doc::PluginEditorMode::Node) return std::nullopt;
      const std::optional<ui::Vec2> own = pe->nodeSize(d.id);  // (none: not open yet, refused)
      if (own && d.editorW > 0.0f && d.editorH > 0.0f) return ui::Vec2{d.editorW, d.editorH};  // PB.5: the user's size
      return own;
    };
  }
  // GU.5b: groups seen for the first time start closed when they have a panel (seenGroups_).
  if (!sameDoc) doc::forEachTrack(*snap, [&](const doc::Track& t, const doc::Track*) {
    for (const doc::DevicePtr& d : t.devices) {
      if (!doc::isGroupDevice(*d)) continue;
      const auto at = std::lower_bound(seenGroups_.begin(), seenGroups_.end(), d->id.value);
      if (at != seenGroups_.end() && *at == d->id.value) continue;
      seenGroups_.insert(at, d->id.value);
      if (d->hasPanel() && groupOpen(d->id)) closedGroups_.push_back(d->id);
    }
  });
  opt.closedGroups = closedGroups_;  // TX.groups
  opt.scope = scope_;
  if (freeRack_) opt.freeTrack = rackTrack_.valid() ? rackTrack_ : doc::TrackId{0xFFFFFFFFu};  // TX.free-rack (none: empty)
  if (selectedGroup_.valid() && ctx_.findDevice(selectedGroup_).device == nullptr) selectedGroup_ = {};
  // TX.mod-all: wires into a face's or panel's params end on their controls (no made-up pins).
  if (canvas_->facesShown())
    opt.controlAnchor = [this](const doc::Device& d, std::string_view param) { return controlAnchorOf(d, param); };
  opt.voices = ctx_.plannedVoiceContexts();
  opt.mixes = ctx_.sharedGroupMixes();
  opt.trackWires = ctx_.trackWires();
  // TL.2: the automation sub-lanes the arrangement shows under each track (their heights grow the bands).
  collectSubLanes(subSpecs_);
  subHeights_.clear();
  for (const SubLaneSpec& sl : subSpecs_) subHeights_[sl.track.value] += sl.h;
  opt.subLanes = &subHeights_;
  opt.bandHeights = &heldBandH_;  // BR.Z
  // Keep the selection (devices, wires) across the rebuild.
  std::vector<doc::DeviceId> selDevices = selectedDevices();
  std::vector<doc::WireId> selWires;
  if (canvas_->scene())
    for (const uint32_t w : canvas_->selection().wires)
      if (w < scene_.modelEdge.size() && scene_.modelEdge[w] != kNone && scene_.modelEdge[w] < patch_.edges.size()) {
        const Edge& e = patch_.edges[scene_.modelEdge[w]];
        if (e.kind == EdgeKind::Modulation || (e.ortho && e.routable)) selWires.push_back(e.wire);  // (CB.1: a routed cable stays selected)
      }
  canvas_->beforeRebuild();  // TX.node-menu-fix1: a gesture's model indices, by identity
  // BR.H: the places the build gives (ModelCache::placed). A block whose stored place is in a group it left loses it
  // (the build ignored it). A member of a group without a place there follows its group's layouter while the layouter
  // moves it for the view's sake (a face settling its size, a nested group opened or closed) — but a DOCUMENT change
  // (a cable, a block added or removed, an undo; in any view) never moves it: where its new layout would, it gets the
  // place it was shown at (stored: from then on no layouter run moves it, in any view; a second build shows it there).
  // As BR.B: not when the group's blocks changed size (laid out afresh). A move, a push or a spawn's keepPlaces stores
  // every place shown first (commitPlaces).
  std::vector<ModelCache::Placed> shown = std::move(pendingPlaces_);
  // BR.M (bug 2026-11-28_18-14-29): a top-level block's place is an offset from its slot (its place in its path's
  // series, on the row under it), and a slot moves when a block before it goes. A DOCUMENT change that only takes
  // blocks away from a band or brings back ones it showed before (a dissolve, a delete, their undo / redo; in any view)
  // moves none of the band's other blocks: where the new layout would, a block's nudge takes the shift back (held). A
  // band that gains a block new to it, or one of whose blocks went onto or off its path, or whose blocks are the same
  // (a reorder along its path) lays out as before (the new block makes its room in the series; a spawn here keeps the
  // others' places itself: keepPlaces). A group's members
  // are BR.H's above. Not across a reset (another project: ids mean other blocks).
  // BR.Z (bug 2026-12-07_16-53-42 "deleting cables … modules fly around"): a CABLE change is such a change too — a
  // cable deleted or drawn, a block taken off or put onto its path by it, their undo / redo: the band's blocks are the
  // same and none of them moves (on or off the path now: a block that leaves the path stays where it is shown, its
  // nudge now from its slot in the row under the path). Only a band that gains a block new to it still lays out.
  std::vector<Held> held;
  BandCables heldCables;
  std::unordered_map<uint32_t, float> heldHeights;  // track → its band's circuit height as shown
  // (MX.18: not in a rooted model — it has no bands; the project's blocks keep their nudges untouched.)
  const bool rootedBuild = patch_.rooted || opt.root.valid();
  if (!sameDoc && fitted_ && !rootedBuild && patch_.nudged && opt.layout == patch_.layout) {  // (IS.4: where places are kept so)
    held = heldPlaces(), heldCables = bandCables();
    std::erase_if(held, [&](const Held& h) { return std::find(restored_.begin(), restored_.end(), h.device) != restored_.end(); });  // BR22.B
    for (const Band& b : patch_.bands)
      if (!b.folded) heldHeights[b.track.value] = b.h - laneBlock(b);
  }
  restored_.clear();
  // IS.5: the song laid out anew stands still where one looks, and what was all in view stays so.
  const bool whole = wholeSong() && fitted_ && !rootedBuild && opt.layout == patch_.layout && !(space_ != nullptr && space_->out());  // (SS.1: rebuilt())
  const std::vector<Anchor> anchored = whole ? anchors() : std::vector<Anchor>{};
  const bool wasFramed = whole && framedNow();
  if (wasFramed && !sameDoc && last != nullptr) {  // IS.7b: (frameAgain)
    if (framedAt_.size() == kFramedAts) framedAt_.erase(framedAt_.begin());
    framedAt_.push_back({last, framed_, levels_});
  }
  for (int pass = 0; pass < 2; ++pass) {
    layoutCache_.placed.clear();
    patch_ = bare ? emptyRack(*snap, rackTrack_) : buildProjectPatch(*snap, *lowered_, devlib, opt);
    pendingPlaces_.clear();
    SavedPlaces nudges = saved();
    for (const ModelCache::Placed& pl : layoutCache_.placed) {
      if (pl.group != 0 || pl.pin || pl.wall) {
        pendingPlaces_.push_back(pl);
        continue;
      }
      (void)nudges.home(pl.device);
    }
    layoutCache_.placed.clear();
    // MX.18: the root has no block with an area in this document after all (inside a group drawn as a miniature): the
    // project's frame.
    if (opt.root.valid() && !patch_.rooted) {
      rootPath_.clear();
      rootLost_ = true;
      opt.root = {};
      --pass;
      continue;
    }
    if (pass > 0 || sameDoc || rootedBuild) break;
    bool kept = holdPlaces(held, heldCables, heldHeights);  // BR.M (reads seenBlocks_ from before this change)
    if (shown.empty()) {
      if (!kept) break;
      continue;
    }
    auto was = [&](const ModelCache::Placed& now) -> const ModelCache::Placed* {
      for (const ModelCache::Placed& w : shown)
        if (w.device == now.device && w.group == now.group && w.pin == now.pin) return &w;
      return nullptr;
    };
    std::vector<uint32_t> resized;  // groups a block of which changed size
    for (const ModelCache::Placed& now : pendingPlaces_)
      if (!now.pin && !now.wall)
        if (const ModelCache::Placed* w = was(now); w != nullptr && (w->w != now.w || w->h != now.h)) resized.push_back(now.group);
    for (const ModelCache::Placed& now : pendingPlaces_) {
      if (now.wall) continue;  // BR22.B: where the band's blocks are now (held: above)
      const ModelCache::Placed* w = was(now);
      if (w == nullptr || std::find(resized.begin(), resized.end(), now.group) != resized.end()) continue;
      doc::PatchNudge& nu = nudges.at(now.device);
      if (now.pin) {
        if (w->x == now.x && w->w == now.w && w->h == now.h) continue;
        nu.pinTop = w->x, nu.slotW = w->w, nu.slotH = w->h;
      } else {
        if (w->x == now.x && w->y == now.y) continue;
        nudges.putIn(now.device, w->group, w->x, w->y);
      }
      kept = true;
    }
    if (!kept) break;
  }
  arrangement_ = opt.arrangement();
  if (!patch_.homes.empty() && opt.layout) doc::keepCircuitHomes(ctx_.store().view(), *snap, *opt.layout, patch_.homes, arrangement_);  // IS.7b (no edit)
  if (!sameDoc && !patch_.rooted) noteSeenBlocks();  // BR.M
  notePlaceSteps();  // BR22.C
  if (rootLost_) fitted_ = false;  // MX.18: the view was in a level that is gone: what is left, fitted
  if (ctx_.anyWireErrors())  // WI.2: the wires the playback link cut from its compile
    for (Edge& e : patch_.edges)
      if (e.wire.valid() && ctx_.wireError(e.wire) != nullptr) {
        e.status = doc::WireStatus::Refused;
        e.typeError = true;
        // FD.9: the input it ends on says so too (Port::refused): seen on the closed module, not only along the cable.
        if (e.to < patch_.nodes.size() && e.toPort < patch_.nodes[e.to].inputs.size()) patch_.nodes[e.to].inputs[e.toPort].refused = true;
      }
  // FD.2: the lane cables (the document's estimate: nothing without a pack block).
  if (const doc::LaneWidths& lanes = ctx_.laneWidths(); !lanes.empty()) {  // (of snap: the current document)
    for (Edge& e : patch_.edges)
      if (e.wire.valid()) {  // (SL.1: lanes, not channels; SL.2: and their kind)
        const doc::LaneShape shape = lanes.shapeOf(e.wire);
        e.lanes = static_cast<uint8_t>(std::min<uint16_t>(shape.lanes, 255));
        e.lanesStereo = shape.stereo;
      }
    // FD.5: the modules on a lane cable and their masks (the lane dots).
    if (!lanes.on.empty())
      for (Node& n : patch_.nodes) {
        if (n.kind != NodeKind::Device || !n.device.valid()) continue;
        const uint16_t count = lanes.onOf(n.device);
        if (count == 0) continue;
        const doc::Device* d = ctx_.findDevice(n.device).device;
        n.maskLanes = static_cast<uint8_t>(std::min<uint16_t>(count, 255));
        n.lanesOff = d != nullptr ? doc::laneMaskOn(doc::laneMaskOff(*d), count) : 0u;
        n.laneOffsets = doc::laneMaskOn(doc::moduleLaneOffsets(*snap, n.device), count);  // FD.10
      }
  }
  tracksOf_ = nullptr;  // bandTrack's table follows the new bands
  // TL.2: the sub-lanes under their bands' lanes, top to bottom in the order shown (a band without a lane has none).
  subLanes_.clear();
  {
    uint32_t band = kNone, index = 0;
    doc::TrackId track;
    float y = 0.0f;
    for (uint32_t k = 0; k < subSpecs_.size(); ++k) {
      const SubLaneSpec& sl = subSpecs_[k];
      if (sl.track != track) {
        track = sl.track;
        band = patch_.bandOf(track);
        index = 0;
        if (band != kNone) y = patch_.bands[band].laneY + patch_.bands[band].laneH;
      }
      if (band == kNone || patch_.bands[band].laneH <= 0.0f) continue;
      subLanes_.push_back({band, sl.param, index++, y, sl.h, k});
      y += sl.h;
    }
  }
  scene_ = buildProjectScene(patch_, inner);
  const circuit::CircuitCanvas::View keep = canvas_->view();
  // Before the canvas tells anyone (the clip popup asks for its lane from in there): what is kept per build is of the old patch.
  ++stats_.rebuilds;
  canvas_->setScene(scene_.scene, !fitted_ && !embedded(), true);
  if (!fitted_ && embedded()) fitEmbedded();  // TX.groups / TX.free-rack: a panel shows all of its contents
  if (!anchored.empty()) {
    const circuit::CircuitCanvas::View now = heldBy(anchored, keep);
    for (circuit::CircuitCanvas::View* v : {&viewAnim_.from, &viewAnim_.to}) v->x += now.x - keep.x, v->y += now.y - keep.y;
    canvas_->setView(now);
  } else if (fitted_) {
    canvas_->setView(keep);
  } else if (patch_.rooted) {
    canvas_->fitAll();  // (MX.18: a level lost: the interior that is left)
  }
  fitted_ = true;
  rootBuilt();  // MX.18
  if (space_ != nullptr) space_->rebuilt();  // SS.1: seen from outside it is the folder that stands
  levelsChanged(wasFramed, anew);  // IS.5
  if (ours && !sameDoc) frameAgain(snap);  // IS.7b
  if (ours) ownView_ = viewAnim_.active ? viewAnim_.to : canvas_->view();
  std::vector<uint32_t> nodes, wires;
  for (const doc::DeviceId d : selDevices) {
    const uint32_t n = patch_.nodeOf(d);
    if (n != kNone && scene_.sceneNode[n] != kNone) nodes.push_back(scene_.sceneNode[n]);
  }
  for (uint32_t w = 0; w < scene_.modelEdge.size(); ++w)
    if (scene_.modelEdge[w] != kNone) {
      const Edge& e = patch_.edges[scene_.modelEdge[w]];
      if ((e.kind == EdgeKind::Modulation || (e.ortho && e.routable)) && std::find(selWires.begin(), selWires.end(), e.wire) != selWires.end())
        wires.push_back(w);
    }
  if (!nodes.empty() || !wires.empty()) canvas_->select(nodes, wires);
  canvas_->afterRebuild();
  readout_ = {};
  if (showCosts_) {
    costs_.clear();
    if (!costTimer_) pollCosts();
  }
  syncWindows();  // GU.5: the panel windows of the view state (a group gone: its window goes)
  refreshAutomation();  // TL.6: the new faces' automated controls
  anchorPanel_ = {};
  stats_.lastRebuildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  // TX.block-drag: blocks never overlap — every re-layout settles (not inside a push's own re-layout, nor while a block
  // is dragged or resized: their release does). Last: a push's immediate re-layout may rebuild again from here.
  // BR.H: a group panel or the free rack settles only what its own gestures moved — a change made in the circuit (a
  // spawn there, before it has placed the block) is the circuit's to settle; both pushing the same blocks moved the
  // blocks already there.
  const bool settles = !embedded() || !moved_.empty() || !resized_.empty();  // (IS.4: collectBodies: only what has a place of its own)
  if (settles && !settleHeld_ && !pushing() && !blockGestureRunning()) {
    if (!moved_.empty() || !resized_.empty()) rounds_.clear();
    (void)startPush();
    moved_.clear();
    resized_.clear();
  }
}

void ProjectPatchView::onDocument(const doc::StoreEvent& e) {
  restorePlaces(e);  // BR22.B
  if (e.kind == doc::StoreEventKind::Reset) {
    shownTracks_.clear();  // CV.2: ids of the other project
    openedBands_.clear();
    expandedMixers_.clear();
    seenBlocks_.clear();  // BR.M (another project)
    heldBandH_.clear();   // BR.Z
    // AQ.21 (audit views-circuit-10): a file's ids start again: what this view keeps by id is the other project's. A group
    // of the new one could appear opened, and blocks be put, and saved, where the old one's had been.
    seenGroups_.clear();
    closedGroups_.clear();
    pendingPlaces_.clear();
    layoutCache_.placed.clear();
    placeSteps_.clear();
    framedAt_.clear();
    restored_.clear();
    rootPath_.clear();
    selectedGroup_ = {};
    focus_ = {};
    focusKey_.clear();
    focusSet_.clear();
    autoWire_.reset();
    if (space_ != nullptr) space_->replaced();  // SS.1
    fitted_ = false;
    stale_ = true;
    if (shown()) sync();  // the loaded project's view state is already installed (doc::openProject, AU.2)
    if (space_ != nullptr) space_->replacedAndBuilt();  // SS.1
    return;
  }
  const doc::ChangeSet& c = e.changes;
  // SW-A-04: a view-only change (Meta alone: nothing the lowering reads; TL.1: a cable's tap) keeps the lowering of the
  // snapshot it was made from.
  if (lowered_ && (tapOnly_ || (e.before == loweredFor_ && c.metaOnly()))) loweredFor_ = e.after;
  bool rebuildNeeded = c.structural() || c.has(doc::kChangeMeta);
  if (!rebuildNeeded && c.has(doc::kChangeParam)) {
    // A send turned on or off changes its wire's look (dim at −∞): a rebuild; any other value only repaints.
    for (const Edge& ed : patch_.edges) {
      if (ed.kind != EdgeKind::Send) continue;
      const Band& to = patch_.bands[patch_.nodes[ed.to].band];
      float level = doc::kMinVolumeDb;
      if (const doc::Track* t = bandTrack(patch_.nodes[ed.from].band))
        for (const doc::Send& s : t->mixer.sends)
          if (s.target == to.track) level = s.levelDb;
      if ((!(level > doc::kMinVolumeDb)) != ed.silent) {
        rebuildNeeded = true;
        break;
      }
    }
    // (An audio track's input cable looks the same whether the track monitors it or not since BR.input-port: it carries
    // the clips too. AQ.3: the check left from before that never came out equal, so one unarmed audio track made every
    // step of any knob lower the project and rebuild this view.)
  }
  // SW.P2: a rename or a colour of tracks (Meta) while the model shown is of the snapshot before it: its bands' labels,
  // in place (a rebuild re-made the whole model and scene for them: ~10 ms at 64 tracks).
  bool relabelled = false;
  if (rebuildNeeded && !stale_ && c.metaOnly() && shown() && e.before && e.after && built_ == e.before && !canvas_->painting() &&
      relabel(*e.before, *e.after)) {
    rebuildNeeded = false;
    relabelled = true;
  }
  if (rebuildNeeded) stale_ = true;
  // MD.3: a cable came or went out of the selected block: the focus is what the selection gives now. MD.5: also while
  // this view is hidden (the Device view draws from the focus; the ids are the last shown scene's, the document's wires
  // decide).
  if (c.structural() && !shown()) {
    focusKey_.clear();
    syncModulationFocus();
  }
  if (!shown()) return;
  if (stale_) {
    rebuild();
  } else {
    ++stats_.repaints;
    if (relabelled) ++stats_.relabels;
    // A knob's step repaints the knob, not the window (sixty a second while it is dragged).
    const bool some = !relabelled && e.before == built_ && damageValues(e);
    built_ = ctx_.doc();  // same graph; the overlay reads the values
    if (some) ++stats_.valueRepaints;
    else canvas_->markDirty();
    refreshAutomation();  // TL.6: a lane edited, an automated control set by hand
  }
  if (c.structural()) {  // (MD.3, above: after the rebuild, with the new scene's selection)
    focusKey_.clear();
    syncModulationFocus();
  }
  for (panel::PanelWindow* w : windows_)  // GU.5: the panels follow the document (values, elements)
    if (w->visible()) w->documentChanged();
}

bool ProjectPatchView::damageValues(const doc::StoreEvent& e) {
  const doc::ChangeSet& c = e.changes;
  if (c.flags != doc::kChangeParam || c.params.empty() || !c.wires.empty() || !e.after || !canvas_->scene()) return false;
  // What is drawn from values beside the faces: the lanes under a track (Strips) and an opened group's preset name there, the MIDI marks,
  // the lines to the panel windows' controls.
  if (!subLanes_.empty() || !canvas_->presetSlots_.empty() || ctx_.midiMapMode() || !panelLinks().empty()) return false;
  std::vector<doc::DeviceId> devices = c.devices;
  std::vector<uint32_t> tracks;
  for (const doc::ParamRef& p : c.params) {
    switch (p.kind) {
      case doc::ParamKind::DeviceParam:
      case doc::ParamKind::MetaParam: devices.push_back(doc::DeviceId{p.owner}); break;
      case doc::ParamKind::TrackVolume:
      case doc::ParamKind::TrackPan:
      case doc::ParamKind::TrackSend: tracks.push_back(p.owner); break;
      default: return false;  // (a mute, a solo: the ground, the veils; a cable's amount; a tuning; an arm)
    }
  }
  const auto has = [](const auto& v, const auto& x) { return std::find(v.begin(), v.end(), x) != v.end(); };
  const auto outermost = [&](doc::DeviceId id) {
    for (uint32_t depth = 0; depth <= doc::kMaxGroupDepth; ++depth) {
      const doc::Device* d = ctx_.findDevice(id).device;
      if (d == nullptr || !d->group.valid()) break;
      id = d->group;
    }
    return id;
  };
  std::vector<doc::DeviceId> tops;  // the outermost groups of what changed: a panel shows what is in its group (BR.V)
  bool macro = false;               // a rack's: it moves the controls mapped to it, wherever they are
  for (const doc::DeviceId id : devices) {
    const doc::Device* d = ctx_.findDevice(id).device;
    if (d == nullptr) return false;
    macro = macro || doc::rackRole(*d) != doc::RackRole::None;
    if (const doc::DeviceId top = outermost(id); !has(tops, top)) tops.push_back(top);
    for (const uint32_t i : patch_.chains)  // (a silent chain's veil, its M and S)
      if (patch_.nodes[i].chainGate == id) return false;
    // (the spread columns and the lanes' dots beside a module on a lane cable)
    for (uint32_t depth = 0; d != nullptr && !canvas_->laneNodes_.empty() && depth <= doc::kMaxGroupDepth; ++depth) {
      for (const uint32_t i : canvas_->laneNodes_)
        if (patch_.nodes[i].device == d->id) return false;
      d = d->group.valid() ? ctx_.findDevice(d->group).device : nullptr;
    }
  }
  for (const doc::ControlMapping& m : doc::controlMappingsOf(*e.after))  // (the mark on a mapped control goes with its handle)
    if (doc::isDeviceParamKind(m.target.kind) ? has(tops, outermost(doc::DeviceId{m.target.owner})) : has(tracks, m.target.owner)) return false;
  for (size_t i = 0; i < canvas_->panelCount(); ++i)
    if (const Face* f = canvas_->madePanelAt(i); f != nullptr && f->popupRect()) return false;
  for (size_t i = 0; i < canvas_->faceCount(); ++i)
    if (const Face* f = canvas_->madeFaceAt(i); f != nullptr && f->popupRect()) return false;

  const auto nodeOf = [&](uint32_t sceneNode) -> const Node* {
    const uint32_t mn = sceneNode < scene_.modelNode.size() ? scene_.modelNode[sceneNode] : kNone;
    return mn < patch_.nodes.size() ? &patch_.nodes[mn] : nullptr;
  };
  for (size_t i = 0; i < canvas_->panelCount(); ++i) {
    Face* const f = canvas_->madePanelAt(i);
    if (f == nullptr) continue;
    const uint32_t node = canvas_->panelNode(i);
    if (auto* g = dynamic_cast<panel::GroupPanelFace*>(f)) {
      if (g->sync()) return false;  // laid out anew
      // (One out of view is asked too, damageFace leaves it out: what it says next time is measured from now.)
      const bool any = macro || !g->owner().valid() || has(tops, outermost(g->owner()));
      autoRects_.clear();
      if (g->changedRects(autoRects_, any ? panel::GroupPanelFace::Change::Any : panel::GroupPanelFace::Change::Elsewhere))
        for (const ui::Rect& r : autoRects_) canvas_->damageFace(node, &r);
      else
        canvas_->damageFace(node);
      continue;
    }
    const Node* n = nodeOf(node);
    const doc::TrackId mixer = mixerFaceTrack(*f);
    const doc::Track* t = n != nullptr && n->band < patch_.bands.size() ? bandTrack(n->band) : nullptr;
    if (n == nullptr || (mixer.valid() && has(tracks, mixer.value)) || (t != nullptr && has(tracks, t->id.value)) ||
        (n->device.valid() && has(tops, outermost(n->device))))
      canvas_->damageFace(node);
  }
  for (size_t i = 0; i < canvas_->faceCount(); ++i) {
    if (canvas_->madeFaceAt(i) == nullptr) continue;
    const Node* n = nodeOf(canvas_->faceNode(i));
    if (macro || n == nullptr || !n->device.valid() || has(tops, outermost(n->device))) canvas_->damageFace(canvas_->faceNode(i));
  }
  canvas_->followControls();
  return true;
}

bool ProjectPatchView::relabel(const doc::Project& before, const doc::Project& after) {
  // All but the track trees the same (pointer-equal parts compare at once).
  {
    doc::Project rest = before;
    rest.tracks = after.tracks;
    rest.returns = after.returns;
    rest.master = after.master;
    if (!(rest == after)) return false;
  }
  struct Label {
    doc::TrackId track;
    const std::string* name;
    uint32_t colour;
  };
  std::vector<Label> labels;
  // Each pair of tracks the same but for its name and colour (a group's children compared pair by pair: a changed
  // child makes its parent a new object too).
  auto same = [&](auto& self, const doc::TrackPtr& a, const doc::TrackPtr& b) -> bool {
    if (a == b) return true;
    if (!a || !b || a->id != b->id || a->children.size() != b->children.size()) return false;
    for (size_t i = 0; i < a->children.size(); ++i)
      if (!self(self, a->children[i], b->children[i])) return false;
    doc::Track t = *b;
    t.name = a->name;
    t.colour = a->colour;
    t.children = a->children;
    if (!(t == *a)) return false;
    if (a->name != b->name || a->colour != b->colour) labels.push_back({b->id, &b->name, b->colour.rgb});
    return true;
  };
  auto sameList = [&](const std::vector<doc::TrackPtr>& a, const std::vector<doc::TrackPtr>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
      if (!same(same, a[i], b[i])) return false;
    return true;
  };
  if (!sameList(before.tracks, after.tracks) || !sameList(before.returns, after.returns) || !same(same, before.master, after.master))
    return false;
  if (!patch_.islands.empty())  // IS.4: a name has a place on its island and takes room there: laid out anew
    for (const Label& l : labels)
      if (const uint32_t b = patch_.bandOf(l.track); b != kNone && patch_.bands[b].name != *l.name) return false;
  for (const Label& l : labels)
    if (const uint32_t b = patch_.bandOf(l.track); b != kNone) {
      patch_.bands[b].name = *l.name;
      patch_.bands[b].colour = l.colour;
    }
  return true;
}

const doc::Track* ProjectPatchView::bandTrack(uint32_t b) const noexcept {
  const doc::Snapshot& snap = ctx_.doc();
  if (tracksOf_ != snap || bandTracks_.size() != patch_.bands.size()) {
    tracksOf_ = snap;
    std::unordered_map<uint32_t, const doc::Track*> byId;
    doc::forEachTrack(*snap, [&](const doc::Track& t, const doc::Track*) { byId.emplace(t.id.value, &t); });
    bandTracks_.assign(patch_.bands.size(), nullptr);
    bandTunings_.assign(patch_.bands.size(), nullptr);
    for (size_t i = 0; i < patch_.bands.size(); ++i) {
      if (const auto it = byId.find(patch_.bands[i].track.value); it != byId.end()) bandTracks_[i] = it->second;
      if (hasClipRow(patch_.bands[i]) && bandTracks_[i] != nullptr)
        if (const std::optional<doc::TrackPath> path = doc::findTrack(*snap, patch_.bands[i].track)) bandTunings_[i] = doc::effectiveTuning(*snap, *path);
    }
  }
  return b < bandTracks_.size() ? bandTracks_[b] : nullptr;
}

const doc::TuningDef* ProjectPatchView::bandTuning(uint32_t b) const noexcept {
  (void)bandTrack(b);  // the table of this snapshot
  return b < bandTunings_.size() ? bandTunings_[b] : nullptr;
}

ArrangementView* ProjectPatchView::arrangement() const noexcept { return arrangementNear(*this); }

// ---- semantic zoom --------------------------------------------------------------------------------------------------

void ProjectPatchView::animateViewTo(const circuit::CircuitCanvas::View& v) {
  animTarget_ = {};
  viewAnim_.active = true;
  viewAnim_.start = -1.0;
  viewAnim_.from = canvas_->view();
  viewAnim_.to = v;
  requestFrame();
}

namespace {
// `top`: device px at the canvas's top that the fit leaves free (TL.1: the time ruler over it).
circuit::CircuitCanvas::View fitRect(const ui::IRect& r, float us, float x0, float y0, float x1, float y1, double maxZoom, int32_t top = 0) {
  circuit::CircuitCanvas::View v;
  const double margin = 24.0;
  const double lw = r.w / static_cast<double>(us), lh = std::max(1, r.h - top) / static_cast<double>(us);
  double z = std::min(lw / std::max(1.0, static_cast<double>(x1 - x0) + 2 * margin), lh / std::max(1.0, static_cast<double>(y1 - y0) + 2 * margin));
  z = std::clamp(z, circuit::CircuitCanvas::kMinZoom, maxZoom);
  v.zoom = z;
  v.x = static_cast<double>(x0 + x1) * 0.5 - lw / z * 0.5;
  v.y = static_cast<double>(y0 + y1) * 0.5 - lh / z * 0.5 - static_cast<double>(top) / static_cast<double>(us) / z;
  return v;
}
}  // namespace

int32_t ProjectPatchView::rulerInset() const noexcept {
  return ruler_ != nullptr && ruler_->visible() && !embedded() ? ruler_->rect().h : 0;
}

void ProjectPatchView::fitAll(bool animate) {
  if (embedded()) {  // TX.groups / TX.free-rack: an embedded view fits its own contents (and refits with its size)
    sync();
    if (canvas_->scene()) fitEmbedded();
    return;
  }
  focus_ = {};  // (FD.9: the groups stay as the user left them)
  if (wholeSong()) return (void)goToLevel({}, animate);  // IS.5
  leaveRoots();  // MX.18: the whole project
  sync();
  if (!canvas_->scene()) return;
  const circuit::CircuitScene& s = *canvas_->scene();
  const auto v = fitRect(canvas_->rect(), tree() ? tree()->scale() : 1.0f, s.x0, s.y0, s.x1, s.y1, 2.0, rulerInset());
  if (animate) animateViewTo(v);
  else canvas_->setView(v);
}

void ProjectPatchView::focusBand(doc::TrackId track, bool animate) {
  if (wholeSong()) return (void)goToTracks({&track, 1}, animate);  // IS.5
  leaveRoots();
  sync();
  uint32_t b = patch_.bandOf(track);
  if (b == kNone && patch_.partial && doc::findTrackPtr(*ctx_.doc(), track) != nullptr) {  // CV.2: what is asked for is shown
    (void)setShownTracks({track});
    sync();
    b = patch_.bandOf(track);
  }
  if (b == kNone) return;
  const Band& band = patch_.bands[b];
  const float x0 = band.kind == doc::TrackKind::Group ? band.cx0 : band.x0;
  float x1 = band.kind == doc::TrackKind::Group ? band.cx1 : band.x1;
  for (const Band& o : patch_.bands)
    if (o.headX1 > o.headX0) x1 = std::max(x1, o.headX1);  // CI.1: the folded tracks' headers beside it stay in view
  const auto v = fitRect(canvas_->rect(), tree() ? tree()->scale() : 1.0f, x0, band.y, x1, band.y + band.h, 1.5, rulerInset());
  if (animate) animateViewTo(v);
  else canvas_->setView(v);
}

void ProjectPatchView::setDeviceExpanded(doc::DeviceId device, bool on) {
  // GU.11 (docs/plans/GU.md "One hierarchy"): opening a block that has an inside is opening a group; a leaf (a native
  // engine, an atom or value block) has none.
  const doc::Device* d = ctx_.findDevice(device).device;
  if (d == nullptr) return;
  if (!doc::isGroupDevice(*d)) {
    if (on) ctx_.setStatus("A block of its own: it has no inside (only a group opens).");
    return;
  }
  if (on == groupOpen(device)) return;
  setGroupOpen(device, on);
  if (wholeSong()) {  // IS.5
    if (on) (void)goToLevel({Level::Kind::Group, device.value});
    else if (const doc::DeviceLoc at = ctx_.findDevice(device); at.track != nullptr) focusBand(at.track->id);
    return;
  }
  leaveRoots();
  stale_ = true;
  sync();
  // Zoomed onto the opened device (semantic zoom: band → atoms); closing goes back to its band.
  const uint32_t n = patch_.nodeOf(device);
  if (n == kNone) return;
  if (on) {
    const Node& nd = patch_.nodes[n];
    animateViewTo(fitRect(canvas_->rect(), tree() ? tree()->scale() : 1.0f, nd.x, nd.y, nd.x + nd.w, nd.y + nd.h, 2.0, rulerInset()));
  } else {
    focusBand(patch_.bands[patch_.nodes[n].band].track);
  }
}

bool ProjectPatchView::deviceExpanded(doc::DeviceId device) const noexcept {
  const doc::Device* d = ctx_.findDevice(device).device;
  return d != nullptr && doc::isGroupDevice(*d) && groupOpen(device);
}

void ProjectPatchView::setMixerExpanded(doc::TrackId track, bool on) {
  const auto it = std::find(expandedMixers_.begin(), expandedMixers_.end(), track);
  if (on == (it != expandedMixers_.end())) return;
  if (on) expandedMixers_.push_back(track);
  else expandedMixers_.erase(it);
  stale_ = true;
  sync();
}

bool ProjectPatchView::mixerExpanded(doc::TrackId track) const noexcept {
  return std::find(expandedMixers_.begin(), expandedMixers_.end(), track) != expandedMixers_.end();
}

// ---- the whole project as one circuit (T5.x-one-circuit) ----------------------------------------------------------

bool ProjectPatchView::deviceWorldRect(doc::DeviceId device, LaneRect& out) const {
  const uint32_t n = patch_.nodeOf(device);
  if (n == kNone) return false;
  const Node& nd = patch_.nodes[n];
  out = {nd.x, nd.y, nd.x + nd.w, nd.y + nd.h};
  return true;
}

void ProjectPatchView::frameDevice(doc::DeviceId device, bool animate) {
  if (wholeSong()) {  // IS.5: an opened group as a level; a block, or the closed one it is in, in the middle of its surroundings
    if (goToLevel({Level::Kind::Group, device.value}, animate)) return;
    if (!rootPath_.empty()) leaveRootsHere();
    const doc::DeviceLoc at = ctx_.findDevice(device);
    if (at.track == nullptr) return;
    AnimTarget t;
    std::vector<Level> in = pathTo(levelOf(at.track->id));  // … which are the group it is in, or its track
    if (const uint32_t n = patch_.nodeOf(device); n != kNone) {
      t.frame = patch_.nodes[n].device;
      if (const uint32_t c = patch_.nodes[n].capsule; c != kNone)
        if (std::vector<Level> p = pathTo({patch_.nodes[c].circuit ? Level::Kind::Area : Level::Kind::Group, patch_.nodes[c].device.value}); !p.empty()) in = std::move(p);
    }
    if (!go(t, std::move(in), animate)) focusBand(at.track->id, animate);
    return;
  }
  if (!rootPath_.empty()) {  // MX.18: in the project's frame
    leaveRoots();
    sync();
  }
  LaneRect r;
  if (!deviceWorldRect(device, r)) return;
  const auto v = fitRect(canvas_->rect(), tree() ? tree()->scale() : 1.0f, r.x0, r.y0, r.x1, r.y1, 1.5, rulerInset());
  if (animate) animateViewTo(v);
  else canvas_->setView(v);
}

bool ProjectPatchView::openCircuit(doc::TrackId track, doc::DeviceId device, bool animate) {
  const doc::Project& p = *ctx_.doc();
  if (device.valid()) {
    const doc::DeviceLoc loc = doc::findDevice(p, device);
    if (loc.device == nullptr || loc.track == nullptr) {
      ctx_.setStatus("No such device");
      return false;
    }
    if (!track.valid()) track = loc.track->id;
    if (loc.track->id != track) {
      ctx_.setStatus("The device is not on that track");
      return false;
    }
  }
  if (doc::findTrackPtr(p, track) == nullptr) {
    ctx_.setStatus("No track to show in the circuit view (select one first)");
    return false;
  }
  if (!shown() || morph_.active) {  // from another view: here at once (the morph would race the framing)
    setShown(true, false);
    animate = false;
    if (tree()) tree()->layoutNow();
  }
  if (!wholeSong()) leaveRoots();
  sync();
  if (!embedded() && !showsTrack(track)) {  // CV.2: … and so is its track
    (void)setShownTracks({track});
    sync();
  }
  viewAnim_.active = false;
  focus_ = device.valid() ? device : doc::DeviceId{};
  if (!wholeSong() && bandFolded(track)) setBandFolded(track, false);  // CI.1: what is asked for is shown (no island is folded: nothing to change, nor to save)
  if (focus_.valid()) frameDevice(focus_, animate);
  else focusBand(track, animate);
  canvas_->markDirty();
  if (tree()) tree()->setFocus(canvas_);
  if (wholeSong()) {
    followed_ = selectedTracks();
    ctx_.setStatus("Right-click a module and choose Open Group to see inside it; Esc, with nothing selected, goes one layer out, F to the whole song");
    return true;
  }
  ctx_.setStatus("Right-click a module and choose Open Group to see inside it; Ctrl+wheel out (or F) for the whole project");
  return true;
}

// ---- the lanes (TL.1) ----------------------------------------------------------------------------------------------

double ProjectPatchView::laneStart() const noexcept { return ctx_.timeWindow().start; }
double ProjectPatchView::laneSpan() const noexcept { return ctx_.timeWindow().span; }

// Before any view has set the shared window (no arrangement laid out yet): kDefaultBars bars from the start.
void ProjectPatchView::ensureTimeWindow() {
  if (ctx_.timeWindow().span > 0.0 || !ctx_.doc()) return;
  const TimeSigMap& sig = ctx_.doc()->timeline->sigMap;
  ctx_.setTimeWindow(0.0, static_cast<double>(sig.barToTicks(kDefaultBars)));
}

void ProjectPatchView::setLaneTime(double start, double span) { ctx_.setTimeWindow(start, span); }

void ProjectPatchView::scrollLanes(double notches) {
  const ViewContext::TimeWindow w = ctx_.timeWindow();
  ctx_.setTimeWindow(w.start + notches * kLaneScrollStep * w.span, w.span);
}

Rect ProjectPatchView::laneRange(uint32_t band) const {
  const bool own = band < patch_.bands.size();
  const float x0 = own ? patch_.bands[band].laneX0 : patch_.laneX0, x1 = own ? patch_.bands[band].laneX1 : patch_.laneX1;
  return canvas_->deviceRect(x0, 0.0f, x1 - x0, 0.0f);
}

void ProjectPatchView::scrollLanesPx(double devicePx, uint32_t band) {
  const ViewContext::TimeWindow w = ctx_.timeWindow();
  const Rect r = laneRange(band);
  ctx_.setTimeWindow(w.start + devicePx / static_cast<double>(std::max(1.0f, r.x1 - r.x0)) * w.span, w.span);
}

void ProjectPatchView::zoomLanes(double notches, float anchor) {
  const ViewContext::TimeWindow w = ctx_.timeWindow();
  const double u = std::clamp(static_cast<double>(anchor), 0.0, 1.0);
  const double at = w.start + u * w.span;
  const double span = w.span / std::pow(kLaneZoomStep, notches);
  ctx_.setTimeWindow(at - u * span, span);
}

float ProjectPatchView::laneAnchor(Vec2 device, uint32_t band) const {
  const Rect r = laneRange(band);
  return (device.x - r.x0) / std::max(1.0f, r.x1 - r.x0);
}

// The shared window moved or zoomed (here or in the arrangement): the lanes and the ruler repaint (no re-layout: the
// lanes keep their width, they show more or less time).
void ProjectPatchView::timeWindowChanged() {
  if (!shown()) return;
  damageLanes();
  if (ruler_ != nullptr) ruler_->markDirty();
  if (playheadTimer_) {  // the playhead's wake-up follows the zoom
    cancelTimer(playheadTimer_);
    playheadTimer_ = 0;
    schedulePlayhead(ctx_.transport().shownPlayhead().jumpsIn);
  }
}

void ProjectPatchView::relayout() {
  stale_ = true;
  if (!shown()) return;
  const auto t0 = std::chrono::steady_clock::now();
  rebuild();
  ++stats_.relayouts;
  stats_.lastRelayoutMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::vector<ProjectPatchView::LaneClip> ProjectPatchView::laneClips(uint32_t band) const {
  std::vector<LaneClip> out;
  const ViewContext::TimeWindow tw = ctx_.timeWindow();
  if (band >= patch_.bands.size() || !hasClipRow(patch_.bands[band]) || patch_.bands[band].laneH <= 0.0f || !(tw.span > 0.0)) return out;
  const doc::Track* t = bandTrack(band);
  if (t == nullptr) return out;
  const LaneRect r = laneBody(patch_, patch_.bands[band]);
  const double k = static_cast<double>(r.x1 - r.x0) / tw.span;
  const double end = tw.start + tw.span;
  for (const doc::ClipSlot& c : t->clips) {
    if (static_cast<double>(c.end()) <= tw.start || static_cast<double>(c.start()) >= end) continue;
    LaneClip lc;
    lc.clip = c.id;
    lc.audio = c.isAudio();
    lc.x0 = r.x0 + static_cast<float>((std::max(static_cast<double>(c.start()), tw.start) - tw.start) * k);
    lc.x1 = r.x0 + static_cast<float>((std::min(static_cast<double>(c.end()), end) - tw.start) * k);
    out.push_back(lc);
  }
  return out;
}

Rect ProjectPatchView::clipLaneRect(const doc::ClipRef& clip) const {
  const ViewContext::TimeWindow tw = ctx_.timeWindow();
  if (embedded() || !shown() || !(tw.span > 0.0)) return {};
  for (uint32_t b = 0; b < patch_.bands.size(); ++b) {
    const Band& band = patch_.bands[b];
    if (!hasClipRow(band) || band.laneH <= 0.0f) continue;
    const doc::Track* t = bandTrack(b);
    if (t == nullptr || t->id != clip.track) continue;
    const int32_t i = doc::findClipIndex(*t, clip.clip);
    if (i < 0) return {};
    const doc::ClipSlot& c = t->clips[static_cast<size_t>(i)];
    const LaneRect r = laneBody(patch_, band);
    const double k = static_cast<double>(r.x1 - r.x0) / tw.span;
    const auto x0 = r.x0 + static_cast<float>((static_cast<double>(c.start()) - tw.start) * k);
    const auto x1 = r.x0 + static_cast<float>((static_cast<double>(c.end()) - tw.start) * k);
    return canvas_->deviceRect(x0, r.y0, x1 - x0, r.y1 - r.y0);
  }
  return {};
}

Rect ProjectPatchView::visibleRect() const { return shown() ? canvas_->rect().toRect() : Rect{}; }

uint32_t ProjectPatchView::laneAt(Vec2 device) const {
  if (embedded()) return kNone;
  for (uint32_t i = 0; i < patch_.bands.size(); ++i) {
    const Band& b = patch_.bands[i];
    if (b.laneH <= 0.0f) continue;
    const Rect r = laneAreaDevice(*canvas_, patch_, b);  // TL.2: its sub-lanes too (the time wheel)
    if (device.x >= r.x0 && device.x < r.x1 && device.y >= r.y0 && device.y < r.y1) return i;
  }
  return kNone;
}

double ProjectPatchView::laneTickAt(float deviceX, uint32_t band) const {
  const ViewContext::TimeWindow tw = ctx_.timeWindow();
  const Rect r = laneRange(band);
  return tw.start + static_cast<double>(deviceX - r.x0) / static_cast<double>(std::max(1e-6f, r.x1 - r.x0)) * tw.span;
}

doc::ClipRef ProjectPatchView::laneClipAt(Vec2 device) const {
  const uint32_t b = laneBodyAt(device);  // (TL.2: not its sub-lanes)
  if (b == kNone || !hasClipRow(patch_.bands[b]) || !(ctx_.timeWindow().span > 0.0)) return {};
  const doc::Track* t = bandTrack(b);
  if (t == nullptr) return {};
  const auto tick = static_cast<Ticks>(std::floor(laneTickAt(device.x, b)));
  doc::ClipRef hit;
  for (const doc::ClipSlot& c : t->clips)  // the last one starting at or before the tick wins (drawn on top)
    if (c.start() <= tick && tick < c.end()) hit = {t->id, c.id};
  return hit;
}

void ProjectPatchView::openClip(const doc::ClipRef& clip) {
  if (!clip.clip.valid()) return;
  selectHere([&] {  // CV.2
    ctx_.setSelectedTrack(clip.track);
    if (ArrangementView* arr = arrangementNear(*this)) arr->selectClips(std::span<const doc::ClipRef>(&clip, 1), true);
  });
  ctx_.setDetailClip(clip);
  if (!ctx_.clipFloats(clip)) {  // PR.1: a floating note clip is in its window (setDetailClip opened it)
    ctx_.setDetailVisible(true);
    ctx_.setDetailMode(DetailMode::Clip);
  }
  if (onOpenClip) onOpenClip(clip);
}

void ProjectPatchView::damageLanes() {
  ui::UiTree* tr = tree();
  if (tr == nullptr || !shown()) return;
  const ui::IRect cr = canvas_->rect();
  for (const Band& b : patch_.bands) {
    if (b.laneH <= 0.0f) continue;
    const Rect r = laneAreaDevice(*canvas_, patch_, b);  // TL.2: and its sub-lanes
    const ui::IRect d = ui::intersect(toIRect({r.x0 - 1.0f, r.y0 - 1.0f, r.x1 + 1.0f, r.y1 + 1.0f}), cr);
    if (!d.empty()) tr->damage().add(d.toRect());
  }
}

void ProjectPatchView::damageLaneColumn(Ticks t) {
  ui::UiTree* tr = tree();
  const ViewContext::TimeWindow tw = ctx_.timeWindow();
  const double tt = static_cast<double>(t);
  if (tr == nullptr || !shown() || !(tw.span > 0.0) || tt < tw.start || tt >= tw.start + tw.span) return;
  const ui::IRect cr = canvas_->rect();
  const float w = static_cast<float>(std::max(1, tr->uiScale().px(1.0f)));
  for (const Band& b : patch_.bands) {
    if (b.laneH <= 0.0f) continue;
    const Rect body = laneAreaDevice(*canvas_, patch_, b);  // TL.2: the playhead runs down its sub-lanes too
    if (body.y1 < static_cast<float>(cr.y) || body.y0 > static_cast<float>(cr.bottom()) || body.x1 < static_cast<float>(cr.x) ||
        body.x0 > static_cast<float>(cr.right()))
      continue;
    const float x = lanePlayheadX(body, tt, tw.start, tw.span);
    const ui::IRect col = ui::intersect(toIRect({x - 1.0f, body.y0, x + w + 1.0f, body.y1}), cr);
    if (!col.empty()) tr->damage().add(col.toRect());
  }
  // The ruler's playhead line: its column (BR.U: it was the whole ruler — every tick and label of it painted again at
  // every px the playhead moved, 60 times a second while playing).
  if (ruler_ != nullptr && ruler_->visible()) {
    const Rect lr = laneRange();
    const float x = std::floor(lr.x0 + static_cast<float>((tt - tw.start) / tw.span * static_cast<double>(lr.x1 - lr.x0)));
    const ui::IRect rr = ruler_->rect();
    const ui::IRect col = ui::intersect(toIRect({x - 2.0f, static_cast<float>(rr.y), x + w + 2.0f, static_cast<float>(rr.bottom()) + 1.0f}), rr);
    if (!col.empty()) tr->damage().add(col.toRect());
  }
}

void ProjectPatchView::damageLaneRulers() {
  ui::UiTree* tr = tree();
  if (tr == nullptr || !shown()) return;
  const ui::IRect cr = canvas_->rect();
  for (const Band& b : patch_.bands) {  // thin strips: the whole strip costs less than finding the marker's old column
    if (b.laneH <= 0.0f) continue;
    const Rect r = laneRulerDevice(*canvas_, patch_, b);
    const ui::IRect d = ui::intersect(toIRect({r.x0 - 1.0f, r.y0 - 1.0f, r.x1 + 1.0f, r.y1 + 1.0f}), cr);
    if (!d.empty()) tr->damage().add(d.toRect());
  }
  if (ruler_ != nullptr) ruler_->markDirty();
}

// ---- lane height, folding (TL.1: view state, saved, not undoable) ----------------------------------------------------

float ProjectPatchView::laneHeight(doc::TrackId track) const noexcept {
  const doc::PatchNudge* n = saved().find(track.value);
  return n != nullptr && n->laneH > 0.0f ? n->laneH : metrics::kLaneH;
}

void ProjectPatchView::setLaneHeight(doc::TrackId track, float h) {
  h = std::round(std::clamp(h, std::max(doc::kMinPatchLaneH, metrics::kLaneMinH), doc::kMaxPatchLaneH) / 4.0f) * 4.0f;
  SavedPlaces nudges = saved();
  doc::PatchNudge& n = nudges.at(track.value);
  const float v = h == metrics::kLaneH ? 0.0f : h;
  if (n.laneH == v) {
    nudges.tidy(track.value);
    return;
  }
  n.laneH = v;
  nudges.tidy(track.value);
  ctx_.viewStateChanged();
  relayout();  // model + scene again (the lowering kept: view state is not the document)
}

bool ProjectPatchView::bandFolded(doc::TrackId track) const noexcept {
  const doc::PatchNudge* n = saved().find(track.value);
  return n != nullptr && n->folded;
}

void ProjectPatchView::setBandFolded(doc::TrackId track, bool folded) {
  SavedPlaces nudges = saved();
  if (bandFolded(track) == folded) return;
  std::erase(openedBands_, track);  // BR22.A: the user's now
  doc::PatchNudge& n = nudges.at(track.value);
  n.folded = folded;
  nudges.tidy(track.value);
  ctx_.viewStateChanged();
  relayout();
}

bool ProjectPatchView::tuningOpen(doc::TrackId track) const noexcept {
  const doc::PatchNudge* n = saved().find(track.value);
  return n != nullptr && n->tuningOpen;
}

void ProjectPatchView::setTuningOpen(doc::TrackId track, bool open) {
  if (tuningOpen(track) == open) return;
  SavedPlaces nudges = saved();
  doc::PatchNudge& n = nudges.at(track.value);
  n.tuningOpen = open;
  n.tuningWheel = n.tuningWheel && open;  // BR.tuning-outside: closing folds the wheel too
  nudges.tidy(track.value);
  ctx_.viewStateChanged();
  relayout();
}

bool ProjectPatchView::grooveOpen(doc::TrackId track) const noexcept {
  const doc::PatchNudge* n = saved().find(track.value);
  return n != nullptr && n->grooveOpen;
}

void ProjectPatchView::setGrooveOpen(doc::TrackId track, bool open) {
  if (grooveOpen(track) == open) return;
  SavedPlaces nudges = saved();
  doc::PatchNudge& n = nudges.at(track.value);
  n.grooveOpen = open;
  nudges.tidy(track.value);
  ctx_.viewStateChanged();
  relayout();
}

bool ProjectPatchView::tuningWheel(doc::TrackId track) const noexcept {
  const doc::PatchNudge* n = saved().find(track.value);
  return n != nullptr && n->tuningOpen && n->tuningWheel;
}

void ProjectPatchView::setTuningWheel(doc::TrackId track, bool wheel) {
  if (tuningWheel(track) == wheel) return;
  SavedPlaces nudges = saved();
  doc::PatchNudge& n = nudges.at(track.value);
  n.tuningWheel = wheel;
  n.tuningOpen = n.tuningOpen || wheel;
  nudges.tidy(track.value);
  ctx_.viewStateChanged();
  relayout();
}

// ---- the tracks shown (CV.2) ----------------------------------------------------------------------------------------

std::vector<doc::TrackId> ProjectPatchView::selectedTracks() const {
  const doc::Project& p = *ctx_.doc();
  const doc::TrackId one = ctx_.selectedTrack();
  std::vector<doc::TrackId> out;
  if (const ArrangementView* arr = arrangementNear(*this)) out = arr->selection().tracks;
  std::erase_if(out, [&](doc::TrackId t) { return doc::findTrackPtr(p, t) == nullptr; });
  if (one.valid() && doc::findTrackPtr(p, one) != nullptr && !coveredBy(p, out, one)) out = {one};
  return out;
}

bool ProjectPatchView::showsTrack(doc::TrackId track) const {
  return shownTracks_.empty() || coveredBy(*ctx_.doc(), shownTracks_, track);
}

bool ProjectPatchView::setShownTracks(std::vector<doc::TrackId> tracks) {
  if (allTracks_ || wholeSong()) tracks.clear();
  if (tracks == shownTracks_) return false;
  shownTracks_ = std::move(tracks);
  stale_ = true;
  return true;
}

bool ProjectPatchView::selectsTrack(doc::TrackId track) const { return coveredBy(*ctx_.doc(), selectedTracks(), track); }

bool ProjectPatchView::selectingHere() const {
  // (A gesture in a band's lane has that surface bound.)
  return ownSelection_ || (laneEdit_ && laneEdit_->set() != nullptr && &laneEdit_->set()->current() == laneEdit_.get());
}

void ProjectPatchView::followClick() {
  if (wholeSong() && shown() && !selectingHere()) (void)goToTracks(selectedTracks());
}

void ProjectPatchView::followSelection() {
  if (embedded() || !shown()) return;
  std::vector<doc::TrackId> want = selectedTracks();
  const bool here = selectingHere();
  if (wholeSong()) {  // IS.5: the camera goes to them (not again to a track one is in already, looking at something there)
    const bool same = std::exchange(followed_, want) == want;
    const bool in = want.size() == 1 && std::find(levels_.begin(), levels_.end(), levelOf(want.front())) != levels_.end();
    if (!here && !(same && in)) (void)goToTracks(want);
    return;
  }
  if (here && std::all_of(want.begin(), want.end(), [&](doc::TrackId t) { return showsTrack(t); })) return;
  if (!floating() && (allTracks_ || want == shownTracks_)) return;  // in place the view moves only when what it shows changes
  showTracks(std::move(want));
}

bool ProjectPatchView::openBands(std::span<const doc::TrackId> tracks) {
  SavedPlaces nudges = saved();
  bool changed = false;
  const auto fold = [&](doc::TrackId t, bool folded) {
    doc::PatchNudge& n = nudges.at(t.value);
    n.folded = folded;
    nudges.tidy(t.value);
    changed = true;
  };
  std::erase_if(openedBands_, [&](doc::TrackId t) {
    if (std::find(tracks.begin(), tracks.end(), t) != tracks.end()) return false;
    if (!bandFolded(t) && doc::findTrackPtr(*ctx_.doc(), t) != nullptr) fold(t, true);
    return true;
  });
  for (const doc::TrackId t : tracks)
    if (bandFolded(t)) {
      fold(t, false);
      if (std::find(openedBands_.begin(), openedBands_.end(), t) == openedBands_.end()) openedBands_.push_back(t);
    }
  return changed;
}

void ProjectPatchView::frameTracks(std::span<const doc::TrackId> tracks) {
  if (tracks.size() == 1) focusBand(tracks.front(), false);
  else if (allTracks_ && ctx_.selectedTrack().valid()) focusBand(ctx_.selectedTrack(), false);
  else fitAll(false);
}

void ProjectPatchView::showTracks(std::vector<doc::TrackId> tracks) {
  std::erase_if(tracks, [&](doc::TrackId t) { return doc::findTrackPtr(*ctx_.doc(), t) == nullptr; });
  if (wholeSong()) return (void)goToTracks(tracks);  // IS.5
  bool changed = setShownTracks(tracks);
  if (tracks.empty() && !changed) return;
  if (!tracks.empty() && openBands(tracks)) changed = true;
  if (changed) relayout();  // BR22.L: looking at a track is no change to save (the folds go with the next save)
  frameTracks(tracks);
}

void ProjectPatchView::setAllTracks(bool on) {
  if (allTracks_ == on) return;
  allTracks_ = on;
  if (!shown()) return;  // (showing it sets the tracks)
  const std::vector<doc::TrackId> chosen = selectedTracks();
  showTracks(chosen);
  if (on && floating() && !chosen.empty()) {  // CI.1: every other one minimised
    foldAllBut(chosen);
    frameTracks(chosen);
  }
}

ui::Menu* ProjectPatchView::openSpaceMenu(Vec2 at) {
  std::vector<ui::MenuItem> items;
  items.push_back(ui::MenuItem::item("Zoom to Project", [this] { fitAll(); }, "F"));
  if (wholeSong()) {  // IS.5
    items.push_back(zoomOutItem());
    return ui::openContextMenu(*canvas_, at, std::move(items));
  }
  items.push_back(ui::MenuItem::item("Show All Tracks", [this] { setAllTracks(!allTracks_); }));
  items.back().checked = allTracks_;
  return ui::openContextMenu(*canvas_, at, std::move(items));
}

void ProjectPatchView::foldAllBut(std::span<const doc::TrackId> tracks) {
  openedBands_.assign(tracks.begin(), tracks.end());
  SavedPlaces nudges = saved();
  bool changed = false;
  for (const Band& b : patch_.bands) {
    const bool folded = std::find(tracks.begin(), tracks.end(), b.track) == tracks.end();
    if (bandFolded(b.track) == folded) continue;
    doc::PatchNudge& n = nudges.at(b.track.value);
    n.folded = folded;
    nudges.tidy(b.track.value);
    changed = true;
  }
  if (!changed) return;
  // BR22.L: opening the window is no change to save (as showTracks).
  relayout();
}

void ProjectPatchView::setAllFolded(bool folded) {
  SavedPlaces nudges = saved();
  bool changed = false;
  for (const Band& b : patch_.bands) {
    if (bandFolded(b.track) == folded) continue;
    doc::PatchNudge& n = nudges.at(b.track.value);
    n.folded = folded;
    nudges.tidy(b.track.value);
    changed = true;
  }
  if (!changed) return;
  ctx_.viewStateChanged();
  relayout();
}

// ---- cables from the lanes (TL.1) ------------------------------------------------------------------------------------

bool ProjectPatchView::setCableTap(doc::WireId wire, std::optional<float> worldX) {
  const doc::Wire* w = doc::findWire(*ctx_.doc(), wire);
  if (w == nullptr || !w->fromNoteSource()) return false;
  const uint32_t b = patch_.bandOf(w->noteSource);
  if (b == kNone) return false;
  std::optional<float> tap;
  const Band& band = patch_.bands[b];
  if (worldX) tap = std::round(std::clamp(*worldX, band.laneX0 + 4.0f, std::max(band.laneX0 + 4.0f, band.laneX1 - 4.0f)) - band.x0);
  tapOnly_ = true;  // a view-only change: the lowering stays
  const bool done = dispatch(doc::SetWireTap{wire, tap}, "Move Cable");
  tapOnly_ = false;
  return done;
}

// ---- CB.1: orthogonal cables' routes ---------------------------------------------------------------------------------

namespace {
doc::WireRoute docRoute(const circuit::OrthoRoute& r) noexcept {
  return {r.off[circuit::kOrthoMid], r.off[circuit::kOrthoFirst], r.off[circuit::kOrthoRail], r.off[circuit::kOrthoLast]};
}
}  // namespace

// The document wires of the selected orthogonal cables (any kind: a chain link, a notes cable, a wire into an input).
std::vector<doc::WireId> ProjectPatchView::selectedCables() const {
  std::vector<doc::WireId> out;
  if (!canvas_->scene()) return out;
  for (const uint32_t w : canvas_->selection().wires)
    if (w < scene_.modelEdge.size() && scene_.modelEdge[w] < patch_.edges.size()) {
      const Edge& e = patch_.edges[scene_.modelEdge[w]];
      if (e.ortho && e.routable && std::find(out.begin(), out.end(), e.wire) == out.end()) out.push_back(e.wire);
    }
  return out;
}

bool ProjectPatchView::routeCables(std::span<const circuit::CircuitCanvas::CableRouted> routed) {
  const doc::Project& p = *ctx_.doc();
  doc::SetWireRoute cmd;
  for (const circuit::CircuitCanvas::CableRouted& r : routed) {
    if (r.wire >= scene_.modelEdge.size() || scene_.modelEdge[r.wire] >= patch_.edges.size()) continue;
    const Edge& e = patch_.edges[scene_.modelEdge[r.wire]];
    if (!e.ortho || !e.routable || e.hop >= doc::kMaxWireRouteHops) continue;
    const doc::Wire* w = doc::findWire(p, e.wire);
    if (w == nullptr) continue;
    doc::SetWireRoute::One* one = nullptr;
    for (doc::SetWireRoute::One& x : cmd.wires)
      if (x.wire == e.wire) one = &x;
    if (one == nullptr) one = &cmd.wires.emplace_back(doc::SetWireRoute::One{e.wire, w->route});
    if (one->route.size() <= e.hop) one->route.resize(static_cast<size_t>(e.hop) + 1);
    one->route[e.hop] = docRoute(r.route);
  }
  if (cmd.wires.empty()) return false;
  tapOnly_ = true;  // a view-only change: the lowering stays
  const bool done = dispatch(std::move(cmd), "Route Cable");
  tapOnly_ = false;
  return done;
}

bool ProjectPatchView::resetCableRoute(uint32_t edge, uint8_t slot) {
  if (edge >= patch_.edges.size() || slot >= circuit::kOrthoSlots) return false;
  const Edge& e = patch_.edges[edge];
  const doc::Wire* w = e.ortho && e.routable ? doc::findWire(*ctx_.doc(), e.wire) : nullptr;
  if (w == nullptr || e.hop >= w->route.size()) return false;
  circuit::OrthoRoute r = e.route;
  if (r.off[slot] == 0.0f) return false;
  r.off[slot] = 0.0f;
  doc::SetWireRoute cmd;
  cmd.wires.push_back({e.wire, w->route});
  cmd.wires.back().route[e.hop] = docRoute(r);
  tapOnly_ = true;
  const bool done = dispatch(std::move(cmd), "Reset Cable Route");
  tapOnly_ = false;
  return done;
}

size_t ProjectPatchView::routedCables() const {
  const std::vector<doc::WireId> sel = selectedCables();
  std::vector<uint32_t> seen;
  for (const Edge& e : patch_.edges) {
    if (!e.ortho || !e.routable || e.route.automatic()) continue;
    if (!sel.empty() && std::find(sel.begin(), sel.end(), e.wire) == sel.end()) continue;
    if (std::find(seen.begin(), seen.end(), e.wire.value) == seen.end()) seen.push_back(e.wire.value);
  }
  return seen.size();
}

bool ProjectPatchView::tidyCables() {
  const std::vector<doc::WireId> sel = selectedCables();
  doc::SetWireRoute cmd;
  for (const Edge& e : patch_.edges) {
    if (!e.ortho || !e.routable || e.route.automatic()) continue;
    if (!sel.empty() && std::find(sel.begin(), sel.end(), e.wire) == sel.end()) continue;
    bool have = false;
    for (const doc::SetWireRoute::One& x : cmd.wires) have = have || x.wire == e.wire;
    if (!have) cmd.wires.push_back({e.wire, {}});
  }
  if (cmd.wires.empty()) {
    ctx_.setStatus("Tidy Cables: every cable here is on its automatic path");
    return false;
  }
  tapOnly_ = true;
  const bool done = dispatch(doc::Batch{"Tidy Cables", {std::move(cmd)}}, "Tidy Cables");
  tapOnly_ = false;
  return done;
}

// FD.5: a module's lane mask (the lane dots).
bool ProjectPatchView::setLaneMask(doc::DeviceId module, uint32_t off) {
  return apply(doc::ops::setLaneMask(*ctx_.doc(), module, off), "Lane Mask");
}

// ---- FD.12: the spread column (project_patch_view.h "SPREAD COLUMN") ------------------------------------------------

namespace {
// The spread tool of `module` as it is (a fresh one, off, when the tool is another module's or none).
ViewContext::LaneSpreadTool toolOf(const ViewContext& ctx, doc::DeviceId module) {
  if (const std::optional<ViewContext::LaneSpreadTool> t = ctx.laneSpreadTool(); t && t->module == module) return *t;
  ViewContext::LaneSpreadTool t;
  t.module = module;
  return t;
}
// The tool's last control, while it is still one of the module's controls (and, `withSpread`, has a spread).
// SL.5: a native engine's data knob (t.lastField) as well as a value block.
const doc::Device* lastControl(const doc::Project& p, const ViewContext::LaneSpreadTool& t, bool withSpread) {
  if (!t.last.valid()) return nullptr;
  if (!t.lastField.empty()) {
    const doc::DeviceLoc l = doc::findDevice(p, t.last);
    if (l.device == nullptr || !doc::isMetaDevice(*l.device) || !doc::groupContains(l.list(), t.module, t.last)) return nullptr;
    return !withSpread || doc::controlSpread(*l.device, t.lastField).on ? l.device : nullptr;
  }
  for (const doc::Device* d : doc::laneTabBlocks(p, t.module))
    if (d->id == t.last) return !withSpread || doc::laneSpread(*d).on ? d : nullptr;
  return nullptr;
}
// The spread change of the last control (a value block's or, SL.5, a data knob's).
doc::ops::EditResult spreadEdit(const doc::Project& p, const ViewContext::LaneSpreadTool& t, const doc::Device& d,
                                const doc::ops::LaneSpreadChange& c) {
  return t.lastField.empty() ? doc::ops::setLaneSpread(p, d.id, c) : doc::ops::setMetaFieldSpread(p, d.id, t.lastField, c);
}
}  // namespace

void ProjectPatchView::toggleSpreadTool(doc::DeviceId module) {
  ViewContext::LaneSpreadTool t = toolOf(ctx_, module);
  t.on = !t.on;
  ctx_.setLaneSpreadTool(t);
  ctx_.setStatus(t.on ? "Spread: drag a knob of the module to set its range around All (Ctrl: one end; Esc: done)" : "");
}

bool ProjectPatchView::setSpreadShape(doc::DeviceId module, doc::SpreadShape shape) {
  const doc::Project* p = ctx_.doc().get();
  if (p == nullptr) return false;
  ViewContext::LaneSpreadTool t = toolOf(ctx_, module);
  bool ok = true;
  if (const doc::Device* d = lastControl(*p, t, true); d != nullptr && doc::controlSpread(*d, t.lastField).shape != shape) {
    doc::ops::LaneSpreadChange c;
    c.shape = shape;
    if (shape == doc::SpreadShape::Random) c.seed = t.seed;
    ok = apply(spreadEdit(*p, t, *d, c), "Spread Shape");
  }
  t.shape = shape;
  ctx_.setLaneSpreadTool(t);
  return ok;
}

bool ProjectPatchView::rerollSpread(doc::DeviceId module) {
  const doc::Project* p = ctx_.doc().get();
  if (p == nullptr) return false;
  ViewContext::LaneSpreadTool t = toolOf(ctx_, module);
  const doc::Device* d = lastControl(*p, t, true);
  const uint32_t next = doc::spreadNextSeed(d != nullptr ? doc::controlSpread(*d, t.lastField).seed : t.seed);
  bool ok = true;
  if (d != nullptr) {
    doc::ops::LaneSpreadChange c;
    c.shape = doc::SpreadShape::Random;
    c.seed = next;
    ok = apply(spreadEdit(*p, t, *d, c), "Re-roll Spread");
  }
  t.seed = next;
  ctx_.setLaneSpreadTool(t);
  return ok;
}

bool ProjectPatchView::clearSpread(doc::DeviceId module, bool every) {
  const doc::Project* p = ctx_.doc().get();
  if (p == nullptr) return false;
  const ViewContext::LaneSpreadTool t = toolOf(ctx_, module);
  const doc::Device* d = every ? nullptr : lastControl(*p, t, true);
  if (d != nullptr && !t.lastField.empty()) return apply(doc::ops::clearMetaFieldSpread(*p, d->id, t.lastField), "Clear Spread");  // SL.5
  return apply(doc::ops::clearLaneSpread(*p, module, d != nullptr ? d->id : doc::DeviceId{}), "Clear Spread");
}

ui::Menu* ProjectPatchView::openLaneTabMenu(doc::DeviceId module, uint32_t lane, Vec2 at) {
  const doc::Project* p = ctx_.doc().get();
  if (p == nullptr) return nullptr;
  const uint32_t own = doc::moduleLaneOffsets(*p, module);
  const bool all = lane == ProjectCanvas::kAllTab;
  std::vector<ui::MenuItem> items;
  ui::MenuItem head = ui::MenuItem::item(all ? std::string("All lanes") : "Lane " + std::to_string(lane + 1));
  head.enabled = false;
  items.push_back(std::move(head));
  if (!all) {
    ui::MenuItem reset = ui::MenuItem::item("Reset Lane", [this, module, lane] {
      (void)apply(doc::ops::resetLane(*ctx_.doc(), module, lane), "Reset Lane");
    });
    reset.enabled = (own >> lane & 1u) != 0;
    items.push_back(std::move(reset));
    ui::MenuItem copy = ui::MenuItem::item("Copy Lane to All", [this, module, lane] {
      (void)apply(doc::ops::copyLaneToAll(*ctx_.doc(), module, lane), "Copy Lane to All");
    });
    copy.enabled = own != 0;
    items.push_back(std::move(copy));
  }
  ui::MenuItem every = ui::MenuItem::item("Reset All Lanes", [this, module] {
    (void)apply(doc::ops::resetAllLanes(*ctx_.doc(), module), "Reset All Lanes");
  });
  every.enabled = own != 0;
  items.push_back(std::move(every));
  return ui::openContextMenu(*canvas_, at, std::move(items));
}

// A cable's lane end slid along the edge: one store gesture (each step shown at once, one undo step at the release).
void ProjectPatchView::beginTapDrag() {
  if (tapGesture_ || ctx_.store().inGesture()) return;
  tapGesture_ = ctx_.store().beginGesture("Move Cable").ok();
}

void ProjectPatchView::endTapDrag(bool commit) {
  if (!tapGesture_) return;
  tapGesture_ = false;
  tapOnly_ = true;
  if (commit) (void)ctx_.store().commitGesture();
  else (void)ctx_.store().cancelGesture();
  tapOnly_ = false;
}

void ProjectPatchView::stampTap(doc::Wire& w) {
  if (!pendingTap_ || !w.fromNoteSource() || w.noteSource != pendingTap_->track) return;
  const uint32_t b = patch_.bandOf(w.noteSource);
  if (b == kNone) return;
  w.tap = std::round(pendingTap_->x - patch_.bands[b].x0);
  pendingTap_.reset();
}

// Called on transport notifications (play / stop, the start marker) and when shown or hidden: the only reads while
// stopped; nothing at all while hidden.
void ProjectPatchView::refreshTransport() {
  const bool on = shown();
  if (on && ctx_.startMarker() != shownStartMarker_) {
    shownStartMarker_ = ctx_.startMarker();
    damageLaneRulers();
  }
  PlayheadSnapshot ph{};
  if (on) {
    ++stats_.playheadReads;
    ph = ctx_.transport().shownPlayhead();
  }
  if (on && ph.playing) {
    wakeFaces();  // TMM.5: voices start with the transport (cheap while a face timer already runs: nothing)
    canvas_->wakeCables();  // TX.cables: the glow polls while the sources are live (nothing while it already does)
    canvas_->wakeLights();  // PL.1: … and the islands' levels
    if (!playhead_ || *playhead_ != ph.tick) {
      if (playhead_) damageLaneColumn(*playhead_);
      playhead_ = ph.tick;
      damageLaneColumn(ph.tick);
    }
    if (!playheadTimer_) schedulePlayhead(ph.jumpsIn);
    return;
  }
  if (playhead_) {
    damageLaneColumn(*playhead_);
    playhead_.reset();
  }
  if (playheadTimer_) {
    cancelTimer(playheadTimer_);
    playheadTimer_ = 0;
  }
}

// The width (world units) of the widest lane, or of the ruler over them: the playhead moves on it soonest.
float ProjectPatchView::laneReach() const noexcept {
  float w = patch_.laneX1 - patch_.laneX0;
  for (const Band& b : patch_.bands)
    if (b.laneH > 0.0f) w = std::max(w, b.laneX1 - b.laneX0);
  return w;
}

// While playing, wake in the frame that shows the playhead on its next device px in the lanes (from the tempo there), at
// the latest after 100 ms (VS.26: common/playhead_pace.h).
void ProjectPatchView::schedulePlayhead(double jumpsIn) {
  const doc::Project& p = *ctx_.doc();
  const ViewContext::TimeWindow tw = ctx_.timeWindow();
  const Ticks t = playhead_.value_or(static_cast<Ticks>(tw.start));
  const double bpm = p.timeline->tempoMap.bpmAt(t);
  const double ticksPerSecond = bpm / 60.0 * static_cast<double>(kPpq);
  const double pxPerTick = static_cast<double>(laneReach() * canvas_->deviceScale()) / std::max(1.0, tw.span);
  playheadTimer_ = requestFrameTimer(playheadWait((static_cast<double>(t) - tw.start) * pxPerTick, pxPerTick * ticksPerSecond, jumpsIn));
}

void ProjectPatchView::readPlayhead() {
  if (!shown()) {
    refreshTransport();
    return;
  }
  ++stats_.playheadReads;
  const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
  if (!ph.playing) {
    refreshTransport();
    return;
  }
  const ViewContext::TimeWindow tw = ctx_.timeWindow();
  const double end = tw.start + tw.span, at = static_cast<double>(ph.tick);
  const bool wasIn = playhead_ && static_cast<double>(*playhead_) >= tw.start && static_cast<double>(*playhead_) < end;
  if (ctx_.follow() && wasIn && (at >= end || at < tw.start) && tw.span > 0.0) {
    // Follow (as the arrangement's, the same switch): the shared window pages on, the playhead at its left edge.
    playhead_ = ph.tick;
    ctx_.setTimeWindow(at, tw.span);  // the lanes repaint (timeWindowChanged), the arrangement follows
    if (!playheadTimer_) schedulePlayhead(ph.jumpsIn);
    return;
  }
  if (!playhead_ || *playhead_ != ph.tick) {
    const double k = static_cast<double>(laneReach() * canvas_->deviceScale()) / std::max(1.0, tw.span);
    const bool moved = !playhead_ || std::floor((static_cast<double>(*playhead_) - tw.start) * k) != std::floor((at - tw.start) * k);
    if (moved && playhead_) damageLaneColumn(*playhead_);
    playhead_ = ph.tick;
    if (moved) damageLaneColumn(ph.tick);
  }
  schedulePlayhead(ph.jumpsIn);
}

// ---- edits ----------------------------------------------------------------------------------------------------------

bool ProjectPatchView::apply(const doc::ops::EditResult& e, const char* what) {
  if (!e) {
    ctx_.setStatus(std::string(what) + ": " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  if (Status s = ctx_.store().dispatch(e->command); !s) {
    ctx_.setStatus(std::string(what) + ": " + s.error().message);
    return false;
  }
  reveal(e->devices);  // IS.5
  return true;
}

bool ProjectPatchView::dispatch(const doc::Command& c, const char* what) {
  // TMM.13-fix2 (H1): nothing of `this` is read after the store call (its listeners may have replaced this view's
  // host; DeviceChainView now retires frames until the next frame, and this keeps the function safe regardless).
  ViewContext& ctx = ctx_;
  const doc::Snapshot before = ctx.doc();
  if (Status s = ctx.store().dispatch(c); !s) {
    ctx.setStatus(std::string(what) + ": " + s.error().message);
    return false;
  }
  return ctx.doc() != before;
}

doc::Binding ProjectPatchView::makeOfferedMix(doc::DeviceId group) {
  const doc::ops::EditResult e = doc::ops::addGroupMix(*ctx_.doc(), ctx_.store().ids(), group, 1.0);
  if (!e || e->devices.empty()) return {};
  const doc::DeviceId mix = e->devices.front();
  return ctx_.store().dispatch(e->command).ok() ? doc::controlBinding(mix, std::string(doc::kValueParam)) : doc::Binding{};
}

bool ProjectPatchView::connectEnds(doc::Wire ends) {
  if (ends.to.valid() && ends.param == doc::kGroupMixSetting) {  // BR22.B: onto a group's offered Mix bar: its block, then the cable (one step)
    const bool gesture = !ctx_.store().inGesture() && ctx_.store().beginGesture("Wire").ok();
    const doc::Binding mix = makeOfferedMix(ends.to);
    ends.to = mix.device;
    ends.param = mix.name;
    const bool made = mix.bound() && connectEnds(std::move(ends));
    if (gesture) (void)(made ? ctx_.store().commitGesture() : ctx_.store().cancelGesture());
    return made;
  }
  // TX.all-free: a cable between two main ports is written with kMainPort ends (a link of the main path when it lies
  // on it: doc::canonicalWire).
  stampTap(ends);  // TL.1: a cable drawn up from a lane's edge leaves it there
  const doc::Wire w = doc::canonicalWire(*ctx_.doc(), std::move(ends), ctx_.deviceLibrary());
  // WI.3: ends whose declared types clash (the param menu's pick too) are refused here, as a drop on them is.
  if (const doc::WireClash c = doc::declaredWireClash(*ctx_.doc(), w, ctx_.deviceLibrary()); c != doc::WireClash::None) {
    ctx_.setStatus(std::string(doc::wireClashText(c)));
    return false;
  }
  // BR20.B: what the status says after the cable is made — a note's Hz into a Matrix (not a splitter: Lanes is), or a
  // note's Hz onto a knob, which starts at depth 0 (wire_depth.h defaultLaw).
  const doc::Snapshot before = ctx_.doc();
  const bool pitch = !w.toMixer() && doc::carriesNoteHz(*before, w);
  const doc::Device* target = pitch ? doc::findDevice(*before, w.to).device : nullptr;
  if (!apply(doc::ops::connect(*before, ctx_.store().ids(), w), "Wire")) return false;
  if (target != nullptr && target->module == "matrix" && (w.param == doc::kMainPort || w.param == "x"))
    ctx_.setStatus(std::string(doc::kMatrixPitchHint));
  else if (pitch && !doc::declaredRange(*before, w).pitch && doc::knobTarget(*before, w))
    ctx_.setStatus("The cable carries a note's Hz: its depth starts at 0 (drag its ring to set how far it moves the knob)");
  return true;
}

bool ProjectPatchView::connect(doc::DeviceId from, const std::string& port, doc::DeviceId to, const std::string& param) {
  doc::Wire w;
  w.from = from;
  w.port = port;
  w.to = to;
  w.param = param;
  return connectEnds(std::move(w));
}

bool ProjectPatchView::addMathInput(doc::DeviceId math, doc::DeviceId to, const std::string& param) {
  uint32_t letter = 0;
  if (!apply(doc::ops::addMathInput(*ctx_.doc(), ctx_.store().ids(), math, to, param, &letter), "Math Input")) return false;
  ctx_.setStatus(std::string("Math: new input ") + static_cast<char>('A' + letter));
  return true;
}

bool ProjectPatchView::connectNotes(doc::TrackId track, const std::string& port, doc::DeviceId to, const std::string& param) {
  doc::Wire w;
  w.noteSource = track;
  w.port = port;
  w.to = to;
  w.param = param;
  return connectEnds(std::move(w));
}

bool ProjectPatchView::sendOn(doc::TrackId track, doc::TrackId ret) {
  return dispatch(doc::Batch{"Send On", {doc::SetSendLevel{track, ret, 0.0f}}}, "Send");
}

bool ProjectPatchView::routeTo(doc::TrackId track, doc::TrackId target) {
  const doc::Project& p = *ctx_.doc();
  const doc::Track* t = doc::findTrackPtr(p, target);
  const doc::Track* src = doc::findTrackPtr(p, track);
  if (t == nullptr || src == nullptr || track == target) return false;
  if (t->kind == doc::TrackKind::Return) return sendOn(track, target);
  doc::Output o;
  if (t->kind == doc::TrackKind::Master) {
    o.kind = doc::OutputKind::Master;
  } else if (t->kind == doc::TrackKind::Group) {
    o.kind = doc::OutputKind::Track;
    o.track = target;
    // Into the group the track is in: that is its default.
    if (const auto path = doc::findTrack(p, track))
      if (const doc::Track* parentGroup = doc::parentOf(p, *path); parentGroup != nullptr && parentGroup->id == target) o = {};
  } else {
    ctx_.setStatus("Route: a track's output goes to a group, a return (its send) or the master");
    return false;
  }
  if (src->mixer.output == o) return false;
  return dispatch(doc::Batch{"Route Output", {doc::SetTrackOutput{track, o}}}, "Route");
}

bool ProjectPatchView::addDevice(doc::TrackId track, const std::string& patch, uint32_t index) {
  const auto added = [&](const doc::ops::EditResult& e) {
    if (!apply(e, "Add Device")) return false;
    if (std::string note = besideNote(ctx_, e->beside); !note.empty()) ctx_.setStatus(std::move(note));  // BR25.E
    return true;
  };
  if (patch.starts_with(doc::kMetaDevicePrefix))  // TMM.10: a chain meta device (its kind follows the slot)
    return added(doc::ops::addMetaDevice(*ctx_.doc(), ctx_.store().ids(), track, patch.substr(doc::kMetaDevicePrefix.size()), index));
  // GU.11: a module (its group preset on the path; an instrument module takes the notes), a rack, a block.
  doc::DeviceKind kind = doc::DeviceKind::AudioEffect;
  if (patch.starts_with(doc::kModuleItemPrefix))
    if (const doc::ModuleInfo* m = doc::findModule(std::string_view(patch).substr(doc::kModuleItemPrefix.size())); m && m->instrument)
      kind = doc::DeviceKind::Instrument;
  if (patch == doc::kInstrumentRack) kind = doc::DeviceKind::Instrument;
  return added(doc::ops::addDevice(*ctx_.doc(), ctx_.store().ids(), track, patch, kind, index));
}

bool ProjectPatchView::addFreeDevice(doc::TrackId track, const std::string& patch) {
  // TX.all-free: a block placed unwired (doc::ops::kOffPath): it plays once a cable reaches it.
  const doc::Project& p = *ctx_.doc();
  if (patch.starts_with(doc::kMetaDevicePrefix))
    return apply(doc::ops::addMetaDevice(p, ctx_.store().ids(), track, patch.substr(doc::kMetaDevicePrefix.size()), doc::ops::kOffPath),
                 "Add Device");
  if (patch.starts_with(doc::kModuleItemPrefix)) {  // GU.4: a built-in module: its group preset, pasted
    const doc::ModuleInfo* m = doc::findModule(std::string_view(patch).substr(doc::kModuleItemPrefix.size()));
    if (m == nullptr) return false;
    if (m->instrument && !m->noteDevice.empty())  // DR.4: a preset with a note device goes on the path whole
      return addDevice(track, patch, doc::kAppend);
    if (m->instrument)  // GU.8: an instrument module takes the notes of a MIDI track with an empty path
      return apply(doc::ops::pasteBlocksAtNotes(p, ctx_.store().ids(), track, newModuleBlocks(ctx_, *m)), "Add Module");
    return apply(doc::ops::pasteBlocks(p, ctx_.store().ids(), track, newModuleBlocks(ctx_, *m)), "Add Module");
  }
  const doc::DeviceKind kind = patch == doc::kInstrumentRack ? doc::DeviceKind::Instrument : doc::DeviceKind::AudioEffect;
  return apply(doc::ops::addDevice(p, ctx_.store().ids(), track, patch, kind, doc::ops::kOffPath), "Add Device");
}

bool ProjectPatchView::takeOffPath(std::span<const doc::DeviceId> devices) {
  return apply(doc::ops::takeOffPath(*ctx_.doc(), ctx_.store().ids(), ctx_.deviceLibrary(), devices), "Take Off Path");
}

// ---- TX.free-rack ---------------------------------------------------------------------------------------------------

void ProjectPatchView::fitEmbedded() {
  canvas_->fitAll();
  fitRect_ = canvas_->rect();
  fitView_ = canvas_->view();
}

namespace {
std::optional<Vec2> clampedPoint(Vec2 p, const ui::IRect& r, bool* docked) {
  const float x = std::clamp(p.x, static_cast<float>(r.x), static_cast<float>(r.right()));
  const float y = std::clamp(p.y, static_cast<float>(r.y), static_cast<float>(r.bottom()));
  if (docked != nullptr) *docked = x == p.x && y == p.y;
  return Vec2{x, y};
}
}  // namespace

std::optional<Vec2> ProjectPatchView::outputPoint(doc::DeviceId device, std::string_view port, bool* docked) const {
  if (!canvas_->scene() || !shown()) return std::nullopt;
  const uint32_t n = patch_.nodeOf(device);
  if (n == kNone) return std::nullopt;
  const Node& nd = patch_.nodes[n];
  int32_t k = nd.output(port);
  if (k < 0) k = nd.output(std::string(port) + "@" + std::to_string(device.value));  // a closed group's member
  if (k < 0) k = 0;
  if (nd.outputs.empty()) return std::nullopt;
  return clampedPoint(canvas_->toDevice(canvas_->portWorld(n, static_cast<uint32_t>(k), false)), canvas_->rect(), docked);
}

std::optional<Vec2> ProjectPatchView::inputPoint(doc::DeviceId device, std::string_view port, bool* docked) const {
  if (!canvas_->scene() || !shown()) return std::nullopt;
  const uint32_t n = patch_.nodeOf(device);
  if (n == kNone) return std::nullopt;
  const Node& nd = patch_.nodes[n];
  int32_t k = nd.input(port);
  if (k < 0) k = nd.input(std::string(port) + "@" + std::to_string(device.value));
  graph::Point2 w{nd.x, nd.y + pinOffset(nd, 0)};
  if (k >= 0) w = canvas_->portWorld(n, static_cast<uint32_t>(k), true);  // TX.orbit-ports: an orbiting port where it is
  return clampedPoint(canvas_->toDevice(w), canvas_->rect(), docked);
}

ProjectPatchView::WireTarget ProjectPatchView::wireTargetAt(Vec2 pos) const {
  if (!canvas_->scene() || !shown() || !canvas_->rect().contains(pos)) return {};
  const ProjectCanvas::PinHit pin = canvas_->pinAt(pos);
  if (pin.valid() && pin.input && pin.node < patch_.nodes.size()) {
    const Node& t = patch_.nodes[pin.node];
    if ((t.kind == NodeKind::Device || (t.kind == NodeKind::Terminal && !t.inputs.empty())) && pin.port < t.inputs.size()) {
      const Port& q = t.inputs[pin.port];
      if (q.name != "notes") {
        std::string param = q.name;
        doc::DeviceId to = t.device;
        if (const size_t at = param.rfind('@'); at != std::string::npos && t.group) {
          to = doc::DeviceId{static_cast<uint32_t>(std::stoul(param.substr(at + 1)))};
          param.resize(at);
        }
        return {to, param};
      }
    }
  }
  const circuit::CircuitCanvas::FaceParamHit fh = canvas_->faceParamAt(pos);
  if (!fh.param.empty() && fh.node < scene_.modelNode.size()) {
    const uint32_t mn = scene_.modelNode[fh.node];
    if (mn < patch_.nodes.size() && (patch_.nodes[mn].kind == NodeKind::Device || patch_.nodes[mn].kind == NodeKind::Strip)) {
      if (patch_.nodes[mn].groupPanel) {  // GU.5: a closed group's panel element: the control inside the group
        const doc::Binding b = panel::GroupPanelFace::controlOfKey(patch_.nodes[mn].device, fh.param);
        if (b.bound()) return {b.device, b.name};
      }
      return {patch_.nodes[mn].device, fh.param};
    }
  }
  return {};
}

std::vector<ui::MenuItem> ProjectPatchView::addFreeDeviceItems(doc::TrackId track, std::function<void(const std::string&)> pick) {
  if (!pick) pick = [this, track](const std::string& patch) { (void)addFreeDevice(track, patch); };
  std::vector<ui::MenuItem> addFree;
  const doc::Track* host = doc::findTrackPtr(*ctx_.doc(), track);
  const bool midi = host != nullptr && host->kind == doc::TrackKind::Midi;
  if (ctx_.deviceLibrary() != nullptr) {
    (void)midi;  // GU.11: no stock device: the modules and the native engines (below) are what a track places
    addFree.push_back(ui::MenuItem::sep());
    ui::MenuItem head = ui::MenuItem::item("Modules");
    head.enabled = false;
    addFree.push_back(std::move(head));
    for (const meta::Type* t : metaModuleTypes(true)) {
      const std::string patch = std::string(doc::kMetaDevicePrefix) + std::string(t->id);
      addFree.push_back(ui::MenuItem::item("   " + std::string(t->name), [pick, patch] { pick(patch); }));
    }
    for (const doc::ModuleInfo& m : doc::moduleInfos()) {  // GU.4: the modules (group presets)
      if (m.instrument && !midi) continue;
      const std::string patch = std::string(doc::kModuleItemPrefix) + std::string(m.key);
      addFree.push_back(ui::MenuItem::item("   " + std::string(m.name), [pick, patch] { pick(patch); }));
    }
  }
  return addFree;
}

ui::Menu* ProjectPatchView::openRackMenu(Vec2 at) {
  std::vector<ui::MenuItem> items;
  ui::MenuItem add = ui::MenuItem::sub("Add Free Device", addFreeDeviceItems(rackTrack_));
  add.enabled = rackTrack_.valid() && !add.submenu.empty();
  items.push_back(std::move(add));
  items.push_back(ui::MenuItem::sep());
  items.push_back(ui::MenuItem::item("Zoom to Fit", [this] { fitEmbedded(); }, "F"));
  ui::MenuItem tidy = ui::MenuItem::item("Tidy Cables", [this] { (void)tidyCables(); });  // CB.1
  tidy.enabled = routedCables() != 0;
  items.push_back(std::move(tidy));
  return ui::openContextMenu(*canvas_, at, std::move(items));
}

void ProjectPatchView::rebindFaces() {
  canvas_->rebindFaces();
  refreshAutomation();  // TL.6: new faces
}

void ProjectPatchView::wakeFaces() {
  if (shown() && !canvas_->animatingFaces()) canvas_->wakeFaces();
  if (shown()) canvas_->wakeCables(), canvas_->wakeLights();  // TX.cables, PL.1: a source may have become live
}

// ---- TX.cables: the glow ------------------------------------------------------------------------------------------

bool ProjectPatchView::cableSignalLive() const {
  const ModulationSource* mod = ctx_.modulationSource();
  return (meters_ != nullptr && meters_->live()) || (mod != nullptr && mod->modulationLive());
}

// A cable's level: a wire into a param, how far its modulation swept the param since the last poll; an audio or note
// path (chain, notes, a wire into an input, a group's terminals), its track's peak level (−48 dB … 0 dB → 0 … 1). One
// meter read and one modulation read per poll.
void ProjectPatchView::cableLevels(std::span<const uint32_t> wires, std::span<float> levels) {
  std::vector<doc::TrackId> tracks;
  std::vector<ModTarget> targets;
  std::vector<int32_t> slot(wires.size(), -1);  // ≥ 0: track index; ≤ −2: −2 − target index
  const doc::Project* p = ctx_.doc().get();
  ModulationSource* mod = ctx_.modulationSource();
  for (size_t i = 0; i < wires.size(); ++i) {
    const uint32_t w = wires[i];
    if (w >= scene_.modelEdge.size() || scene_.modelEdge[w] >= patch_.edges.size()) continue;
    const Edge& e = patch_.edges[scene_.modelEdge[w]];
    if (e.kind == EdgeKind::Modulation && mod != nullptr && p != nullptr && e.toPort < patch_.nodes[e.to].inputs.size() &&
        patch_.nodes[e.to].inputs[e.toPort].param) {
      if (const doc::Wire* dw = doc::findWire(*p, e.wire)) {
        slot[i] = -2 - static_cast<int32_t>(targets.size());
        targets.push_back({dw->to, dw->param});
        continue;
      }
    }
    if (meters_ == nullptr || e.from >= patch_.nodes.size() || patch_.nodes[e.from].band >= patch_.bands.size()) continue;
    const doc::TrackId t = patch_.bands[patch_.nodes[e.from].band].track;
    const auto it = std::find(tracks.begin(), tracks.end(), t);
    slot[i] = static_cast<int32_t>(it - tracks.begin());
    if (it == tracks.end()) tracks.push_back(t);
  }
  std::vector<ui::MeterLevels> meters(tracks.size());
  if (!tracks.empty()) meters_->read(tracks, meters);
  std::vector<ModSweep> sweeps(targets.size());
  if (!targets.empty()) mod->readModulation(targets, sweeps);
  for (size_t i = 0; i < wires.size(); ++i) {
    float level = 0.0f;
    if (slot[i] >= 0) {
      const ui::MeterLevels& m = meters[static_cast<size_t>(slot[i])];
      const float peak = std::max(m.peakDb[0], m.channels > 1 ? m.peakDb[1] : -200.0f);
      level = std::clamp((peak + 48.0f) / 48.0f, 0.0f, 1.0f);
    } else if (slot[i] <= -2) {
      const ModSweep& sw = sweeps[static_cast<size_t>(-2 - slot[i])];
      const float swept = std::max(sw.up, sw.down);
      level = sw.known && swept > 1e-4f ? std::clamp(0.35f + swept, 0.0f, 1.0f) : 0.0f;
    }
    levels[i] = level;
  }
}

bool ProjectPatchView::moveDevice(doc::DeviceId device, doc::TrackId toTrack, uint32_t index) {
  return apply(doc::ops::moveDevice(*ctx_.doc(), device, toTrack, index), "Move Device");
}

bool ProjectPatchView::moveToTrack(doc::DeviceId device, doc::TrackId toTrack, graph::Point2 at) {
  return moveToTrack(std::span<const doc::DeviceId>(&device, 1), toTrack, std::span<const graph::Point2>(&at, 1));
}

bool ProjectPatchView::moveToTrack(std::span<const doc::DeviceId> devices, doc::TrackId toTrack, std::span<const graph::Point2> at) {
  // TX.all-free / TX.block-drag: blocks dropped on another band go to its track, off their paths, where they were dropped.
  const doc::ops::EditResult e = doc::ops::moveDevicesToTrack(*ctx_.doc(), ctx_.store().ids(), ctx_.deviceLibrary(), devices, toTrack);
  const char* what = devices.size() > 1 ? "Move Devices" : "Move Device";
  if (!e || e->empty()) return apply(e, what);
  sync();
  const std::vector<Place> before = places();
  settleHeld_ = true;  // all placed, then the overlap rule once (AQ.7: the edit's own re-layout held too)
  const bool moved = apply(e, what);
  if (moved) (void)keepPlaces(before);  // the blocks that were there stay where they are (as beside a spawned one)
  for (size_t i = 0; moved && i < devices.size() && i < at.size(); ++i)
    if (std::find(e->devices.begin(), e->devices.end(), devices[i]) != e->devices.end()) placeAt(devices[i], at[i]);
  settleHeld_ = false;
  if (moved) (void)settleOverlaps();
  return moved;
}

bool ProjectPatchView::toggleDevicesActive(std::span<const doc::DeviceId> devices) {
  return apply(doc::ops::toggleDevicesActive(*ctx_.doc(), devices), "Device Activator");
}

bool ProjectPatchView::bypassButton(const Node& n, LaneRect& out) const noexcept {
  if (n.kind != NodeKind::Device || !n.bypassable || n.folded || !n.device.valid()) return false;
  if (n.device == scope_) return false;  // a group's own circuit in the Device view: its title bar has the activator
  constexpr float kHit = 16.0f, kGap = 2.0f;  // the hit box (world units at the face's scale), as the strips' buttons
  if (n.group && n.groupOpen) {  // the capsule's title strip, left of its panel-window button (where it has one)
    if (n.labelK > 0.0f) return out = labelButton(n, 1), true;  // IS.8
    const LaneRect p = panelButtonRect(n);
    const float dx = embedded() ? 0.0f : kHit + 4.0f;
    out = {p.x0 - dx, p.y0, p.x1 - dx, p.y1};
    return true;
  }
  const float k = n.scale > 0.0f ? n.scale : 1.0f;
  const float x1 = n.x + n.w, y0 = n.y;
  if (n.editor || n.pluginFace) {  // left of the title strip's buttons (editor: configure, keys, pop-out, close)
    const float skip = n.editor ? 4.0f * (kHit + kGap) : kHit + kGap;
    const float r = x1 - (kGap + skip) * k;
    out = {r - kHit * k, y0 + kGap * k, r, y0 + (kGap + kHit) * k};
    return true;
  }
  constexpr float kCorner = 14.0f, kInset = 2.0f;  // a face's top-right corner (no header: over its plate)
  if (n.mathOp && n.panelRound) {  // MX.24: the round Math face's circle's corner (its label strip is above it)
    const float cx1 = n.x + (n.roundX + n.roundR) * k, cy0 = n.y + (n.roundY - n.roundR) * k;
    out = {cx1 - (kInset + kCorner) * k, cy0 + kInset * k, cx1 - kInset * k, cy0 + (kInset + kCorner) * k};
    return true;
  }
  out = {x1 - (kInset + kCorner) * k, y0 + kInset * k, x1 - kInset * k, y0 + (kInset + kCorner) * k};
  return true;
}

bool ProjectPatchView::bypassPress(uint32_t node) {
  if (node >= patch_.nodes.size()) return false;
  const doc::DeviceId d = patch_.nodes[node].device;
  if (!d.valid()) return false;
  std::vector<doc::DeviceId> sel = selectedDevices();
  if (std::find(sel.begin(), sel.end(), d) == sel.end()) sel.assign(1, d);
  return toggleDevicesActive(sel);
}

std::vector<doc::DeviceId> ProjectPatchView::selectedDevices() const {
  std::vector<doc::DeviceId> out;
  if (selectedGroup_.valid()) out.push_back(selectedGroup_);  // TX.groups: an opened capsule (no scene node)
  if (!canvas_->scene()) return out;
  for (const uint32_t v : canvas_->selection().nodes) {
    if (v >= scene_.modelNode.size()) continue;
    const uint32_t n = scene_.modelNode[v];
    if (n >= patch_.nodes.size() || patch_.nodes[n].kind != NodeKind::Device) continue;
    if (std::find(out.begin(), out.end(), patch_.nodes[n].device) == out.end()) out.push_back(patch_.nodes[n].device);
  }
  return out;
}

std::vector<doc::WireId> ProjectPatchView::selectedWires() const {
  std::vector<doc::WireId> out;
  if (!canvas_->scene()) return out;
  for (const uint32_t w : canvas_->selection().wires)
    if (w < scene_.modelEdge.size() && scene_.modelEdge[w] != kNone && scene_.modelEdge[w] < patch_.edges.size()) {
      const Edge& e = patch_.edges[scene_.modelEdge[w]];
      if (e.kind == EdgeKind::Modulation) out.push_back(e.wire);
    }
  return out;
}

void ProjectPatchView::syncModulationFocus() {
  const std::vector<doc::WireId> wires = selectedWires();
  const std::vector<doc::DeviceId> devices = selectedDevices();
  std::vector<uint32_t> key;
  for (const doc::WireId w : wires) key.push_back(w.value);
  key.push_back(0);
  for (const doc::DeviceId d : devices) key.push_back(d.value);
  if (key == focusKey_) return;
  focusKey_ = std::move(key);
  const doc::Snapshot& s = ctx_.doc();
  focusSet_ = s ? modulationFocusOf(*s, wires, devices) : std::vector<doc::WireId>{};  // (sorted, unique: as the context keeps it)
  ctx_.setModulationFocus(focusSet_);
}

bool ProjectPatchView::deleteSelection(bool heal) {
  if (!canvas_->scene()) return false;
  const doc::Snapshot start = ctx_.doc();
  doc::Snapshot cur = start;
  doc::Batch batch{"Delete", {}};
  auto chain = [&](const doc::Command& c) {
    doc::ChangeSet cs;
    auto r = doc::apply(cur, c, cs);
    if (!r) {
      ctx_.setStatus("Delete: " + r.error().message);
      return false;
    }
    cur = *r;
    batch.commands.push_back(c);
    return true;
  };
  const std::vector<doc::DeviceId> devices = selectedDevices();
  if (!devices.empty()) {
    // BR21.D: Delete heals (each block's main sources joined to its main targets, as Dissolve did); Ctrl+Delete does not.
    auto e = heal ? doc::ops::dissolveDevices(*cur, ctx_.store().ids(), ctx_.deviceLibrary(), devices)
                  : doc::ops::deleteDevices(*cur, devices);
    if (!e) {
      ctx_.setStatus("Delete: " + e.error().message);
      return false;
    }
    if (!e->empty() && !chain(e->command)) return false;
  }
  for (const uint32_t w : canvas_->selection().wires) {
    if (w >= scene_.modelEdge.size() || scene_.modelEdge[w] == kNone) continue;
    const Edge& e = patch_.edges[scene_.modelEdge[w]];
    const Band& from = patch_.bands[patch_.nodes[e.from].band];
    const Band& to = patch_.bands[patch_.nodes[e.to].band];
    switch (e.kind) {
      case EdgeKind::Modulation:
        if (doc::findWire(*cur, e.wire) != nullptr && !chain(doc::RemoveWire{e.wire})) return false;
        break;
      case EdgeKind::Send:
        if (!chain(doc::SetSendLevel{from.track, to.track, doc::kMinVolumeDb})) return false;
        break;
      case EdgeKind::Route:
        if (!chain(doc::SetTrackOutput{from.track, doc::Output{doc::OutputKind::None, {}}})) return false;
        break;
      case EdgeKind::Notes:
      case EdgeKind::Chain: break;  // implied by the chain: delete a device instead
    }
  }
  if (batch.commands.empty() || cur == start) return false;
  canvas_->clearSelection();
  return dispatch(batch, "Delete");
}

// ---- TX.groups ------------------------------------------------------------------------------------------------------

bool ProjectPatchView::ungroup(doc::DeviceId group) {
  const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
  if (lib == nullptr) return false;
  doc::ops::EditResult e = doc::ops::ungroupInCircuit(ctx_.doc(), ctx_.store().ids(), *lib, group);
  if (!e) {
    ctx_.setStatus(e.error().message);
    return false;
  }
  // BR22.C: its blocks stay where they are shown (they went to the layout's row under the others); undo and redo bring
  // back the places too (PlaceStep, as Ctrl+G's).
  sync();
  commitPlaces();
  struct Shown {
    uint32_t device;
    float x, y;  // from its band's corner
  };
  std::vector<Shown> shown;
  const uint32_t gn = patch_.nodeOf(group);
  const doc::DeviceId outer = ctx_.findDevice(group).device->group;
  if (!outer.valid() && gn != kNone && patch_.nodes[gn].device == group && patch_.nodes[gn].groupOpen)
    for (const Node& n : patch_.nodes)
      if (n.kind == NodeKind::Device && n.capsule == gn && n.device.valid() && n.band < patch_.bands.size()) {
        const bool open = n.group && n.groupOpen;
        shown.push_back({n.device.value, (open ? n.frameX0 : n.x) - patch_.bands[n.band].x0, (open ? n.frameY0 : n.y) - patch_.bands[n.band].y});
      }
  SavedPlaces nudges = saved();
  PlaceStep step;
  step.before = ctx_.doc();
  if (const doc::Track* t = ctx_.findDevice(group).track)
    for (const doc::DevicePtr& d : t->devices) {
      step.places.emplace_back(d->id.value, nudges.copy(d->id.value));
    }
  std::vector<Place> before = places();  // (its members' are in its frame: `shown` has where they are)
  std::erase_if(before, [&](const Place& pl) { return std::any_of(shown.begin(), shown.end(), [&](const Shown& s) { return s.device == pl.device; }); });
  settleHeld_ = true;
  if (selectedGroup_ == group) selectedGroup_ = {};
  if (!apply(e, "Ungroup")) {
    settleHeld_ = false;
    return false;
  }
  step.after = ctx_.doc();
  (void)keepPlaces(before);
  bool moved = false;
  for (const Shown& s : shown) {
    const uint32_t n = patch_.nodeOf(doc::DeviceId{s.device});
    if (n == kNone || patch_.nodes[n].device.value != s.device || patch_.nodes[n].band >= patch_.bands.size()) continue;
    const Node& nd = patch_.nodes[n];
    const bool open = nd.group && nd.groupOpen;
    const float dx = s.x + patch_.bands[nd.band].x0 - (open ? nd.frameX0 : nd.x);
    const float dy = s.y + patch_.bands[nd.band].y - (open ? nd.frameY0 : nd.y);
    if (std::fabs(dx) < 0.5f && std::fabs(dy) < 0.5f) continue;
    nudges.moveTop(s.device, dx, dy);
    moved = true;
  }
  if (moved) {
    ctx_.viewStateChanged();
    relayout();
  }
  settleHeld_ = false;
  (void)settleOverlaps();
  std::erase_if(placeSteps_, [](const PlaceStep& s) { return s.before.expired() || s.after.expired(); });
  placeSteps_.push_back(std::move(step));
  notePlaceSteps();
  return true;
}

bool ProjectPatchView::groupSelection() {
  std::vector<doc::DeviceId> d = selectedDevices();
  // TMM.13-fix2 (M5): a group's own panel never offers the group itself (its capsule frame selects it there).
  if (scope_.valid()) std::erase(d, scope_);
  if (d.empty()) {
    if (scope_.valid()) return false;  // unhandled: the Device view's Ctrl+G acts on its own selection
    ctx_.setStatus("Group: select the devices first (click, Ctrl+click or drag a box around them)");
    return false;
  }
  return groupDevices(d);
}

bool ProjectPatchView::ungroupSelection() {
  std::vector<doc::DeviceId> groups;
  const doc::Project& p = *ctx_.doc();
  for (const doc::DeviceId id : selectedDevices()) {
    const doc::DeviceLoc l = doc::findDevice(p, id);
    if (l.device == nullptr) continue;
    const doc::DeviceId g = doc::isGroupDevice(*l.device) ? id : l.device->group;
    if (g.valid() && std::find(groups.begin(), groups.end(), g) == groups.end()) groups.push_back(g);
  }
  if (groups.empty()) {
    ctx_.setStatus("Ungroup: select a group (or a device inside one)");
    return false;
  }
  bool any = false;
  for (const doc::DeviceId g : groups) any = ungroup(g) || any;
  return any;
}

bool ProjectPatchView::setDeviceGroup(doc::DeviceId device, doc::DeviceId group) {
  const doc::DeviceLoc l = ctx_.findDevice(device);
  if (l.device == nullptr) return false;
  if (l.device->group == group) return false;
  return apply(doc::ops::setDeviceGroup(*ctx_.doc(), ctx_.store().ids(), ctx_.deviceLibrary(), device, group),
               group.valid() ? "Into Group" : "Out of Group");
}

bool ProjectPatchView::regroupAt(doc::DeviceId device, doc::DeviceId group, graph::Point2 at) {
  settleHeld_ = true;
  const bool done = setDeviceGroup(device, group);
  if (done) placeAt(device, at);
  settleHeld_ = false;
  if (done) (void)settleOverlaps();
  return done;
}

bool ProjectPatchView::moveIntoGroup(std::span<const doc::DeviceId> devices, doc::DeviceId group, float dx, float dy) {
  sync();
  const uint32_t gi = patch_.nodeOf(group);
  if (gi == kNone || patch_.nodes[gi].device != group || !patch_.nodes[gi].group || !patch_.nodes[gi].groupOpen || devices.empty()) return false;
  // Where the drag left them (world), their box, and each one's size on screen (its scale composed with its groups').
  struct Moved {
    doc::DeviceId d;
    float x = 0, y = 0, scale = 1;
  };
  std::vector<Moved> moved;
  float sx0 = 1e30f, sy0 = 1e30f, sx1 = -1e30f, sy1 = -1e30f;
  for (const doc::DeviceId d : devices) {
    const uint32_t n = patch_.nodeOf(d);
    if (n == kNone || patch_.nodes[n].device != d || d == group) continue;
    const Node& nd = patch_.nodes[n];
    if (nd.capsule == gi) continue;  // (already in it)
    moved.push_back({d, nd.x + dx, nd.y + dy, blockScale(d) * nd.frameScale});
    sx0 = std::min(sx0, nd.x + dx), sy0 = std::min(sy0, nd.y + dy);
    sx1 = std::max(sx1, nd.x + dx + nd.w), sy1 = std::max(sy1, nd.y + dy + nd.h);
  }
  if (moved.empty()) return false;
  // The group's inner area: where its members are (the frame less its margins); an empty group: inside its pad.
  const Node& g = patch_.nodes[gi];
  const bool empty = g.members.empty();
  const float ix0 = g.x + (empty ? metrics::kCapsulePad : g.fitL), iy0 = g.y + (empty ? metrics::kCapsuleTitle + metrics::kCapsulePad : g.fitT);
  const float ix1 = std::max(ix0 + 1.0f, g.x + g.w - (empty ? metrics::kCapsulePad : g.fitR));
  const float iy1 = std::max(iy0 + 1.0f, g.y + g.h - (empty ? metrics::kCapsulePad : g.fitB));
  const float sw = std::max(1.0f, sx1 - sx0), sh = std::max(1.0f, sy1 - sy0);
  const float f = std::clamp(std::min({1.0f, (ix1 - ix0) / sw, (iy1 - iy0) / sh}), kFitMinScale, 1.0f);
  // The scaled box centred where they were dropped, inside the area as far as it fits (its top-left inside).
  const float bw = sw * f, bh = sh * f;
  float bx = std::clamp((sx0 + sx1 - bw) * 0.5f, ix0, std::max(ix0, ix1 - bw));
  float by = std::clamp((sy0 + sy1 - bh) * 0.5f, iy0, std::max(iy0, iy1 - bh));
  // … and clear of the blocks there (the nearest free spot: the group grows where there is none inside), so no push
  // pulls the arrangement apart.
  {
    float minY = leastY(patch_, patch_.bands[g.band]);
    for (uint32_t c = gi; !patch_.scoped && c < patch_.nodes.size(); c = patch_.nodes[c].capsule) minY += patch_.nodes[c].fitT;
    std::vector<doc::DeviceId> skip;
    for (const Moved& m : moved) skip.push_back(m.d);
    const graph::Point2 at = freeSpotRect(g.band * 65536u + std::min<uint32_t>(gi, 65534u), minY, {bx, by}, bw, bh, skip);
    bx = at.x, by = at.y;
  }
  // One step (doc::ops::setDevicesGroup, BR.L): beside the group they join it as one unit at its head or tail when their
  // wires allow it; otherwise each goes in on its own and the wires among them that went are put back.
  std::vector<doc::DeviceId> ds;
  for (const Moved& m : moved) ds.push_back(m.d);
  settleHeld_ = true;
  if (!apply(doc::ops::setDevicesGroup(*ctx_.doc(), ctx_.store().ids(), ctx_.deviceLibrary(), ds, group), "Into Group")) {
    settleHeld_ = false;
    return false;
  }
  sync();
  // Each at its place in the group (its own units: Node::frameScale) and its size there, the box's arrangement kept.
  SavedPlaces nudges = saved();
  const float ox = metrics::kCapsulePad, oy = metrics::kCapsuleTitle + metrics::kCapsulePad;
  for (const Moved& m : moved) {
    const uint32_t n = patch_.nodeOf(m.d);
    if (n == kNone || patch_.nodes[n].device != m.d || patch_.nodes[n].capsule == kNone) continue;
    const Node& nd = patch_.nodes[n];
    const Node& cap = patch_.nodes[nd.capsule];
    const float k = nd.frameScale > 0.0f ? nd.frameScale : 1.0f;
    const float tx = bx + (m.x - sx0) * f, ty = by + (m.y - sy0) * f;  // world
    nudges.putIn(m.d.value, cap.device.value, std::round((ox + (tx - cap.frameX0 - ox) / k) * 100.0f) / 100.0f,
                 std::round((oy + (ty - cap.frameY0 - oy) / k) * 100.0f) / 100.0f);
    doc::PatchNudge& nu = nudges.at(m.d.value);
    nu.scale = std::clamp(m.scale * f / k, doc::kMinPatchScale, doc::kMaxPatchScale);
    if (std::fabs(nu.scale - 1.0f) < 1e-4f) nu.scale = 1.0f;
    moved_.push_back(m.d.value);  // (they give way most to the members there)
  }
  ctx_.viewStateChanged();
  relayout();
  settleHeld_ = false;
  (void)settleOverlaps();
  ctx_.setStatus(moved.size() == 1 ? std::string("Into the group") : "Into the group: " + std::to_string(moved.size()) + " blocks");
  return true;
}

// ---- GU.2: copy / paste of blocks, group presets ------------------------------------------------------------------

bool ProjectPatchView::copyBlocks(std::span<const doc::DeviceId> devices) {
  if (devices.empty()) {
    ctx_.setStatus("Copy: select blocks first");
    return false;
  }
  Result<doc::DeviceSet> set = doc::ops::copyDevices(*ctx_.doc(), devices);
  if (!set) {
    ctx_.setStatus(set.error().message);
    return false;
  }
  const size_t n = set->blocks.devices.size();
  ctx_.setBlockClipboard(std::move(*set));
  ctx_.setStatus("Copied " + std::to_string(n) + (n == 1 ? " block" : " blocks") + " (Ctrl+V pastes at the pointer)");
  return true;
}

bool ProjectPatchView::copyGroove(doc::TrackId track) {
  const doc::Snapshot& p = ctx_.doc();
  const doc::GrooveSlot* g = p ? doc::trackGroove(*p, track) : nullptr;
  if (g == nullptr) {
    ctx_.setStatus("Copy Groove: this track's groove is Off");
    return false;
  }
  ctx_.setGrooveClipboard(g->id);
  ctx_.setStatus("Groove copied: " + g->name + " (Ctrl+V on another groove block links it, Ctrl+Shift+V pastes a copy)");
  return true;
}

bool ProjectPatchView::pasteGroove(doc::TrackId track, bool independent) {
  const doc::Snapshot& p = ctx_.doc();
  bool here = false;
  const doc::GrooveSlot* g = p ? ctx_.grooveClipboard(&here) : nullptr;
  if (g == nullptr) {
    ctx_.setStatus("Paste Groove: nothing copied (Ctrl+C on a groove block copies its groove)");
    return false;
  }
  const doc::TrackId self[1] = {track};
  const doc::ops::EditResult e = !here ? doc::ops::adoptGroove(*p, ctx_.store().ids(), *g, ctx_.clipboards().groove.curves, self, !independent,
                                                               independent ? "Paste Groove Copy" : "Paste Groove")
                                 : independent ? doc::ops::newGroove(*p, ctx_.store().ids(), g, self, "Paste Groove Copy")
                                             : doc::ops::assignGroove(*p, self, doc::GrooveAssignment::mainGroove(g->id), "Paste Groove");
  if (!e) {
    ctx_.setStatus("Paste Groove: " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  if (Status s = ctx_.store().dispatch(e->command); !s) {
    ctx_.setStatus("Paste Groove: " + s.error().message);
    return false;
  }
  return true;
}

bool ProjectPatchView::cutSelection() {
  std::vector<doc::DeviceId> d = selectedDevices();
  if (scope_.valid()) std::erase(d, scope_);
  const bool copied = !d.empty() && copyBlocks(d);
  if (!d.empty() && !copied) return false;  // (the status line says why: nothing goes that Ctrl+V could not bring back)
  if (!deleteSelection(true)) return false;
  if (copied) ctx_.setStatus("Cut " + std::to_string(d.size()) + (d.size() == 1 ? " block" : " blocks") + " (Ctrl+V pastes at the pointer)");
  return true;
}

bool ProjectPatchView::copySelection() {
  std::vector<doc::DeviceId> d = selectedDevices();
  if (selectedGroup_.valid() && std::find(d.begin(), d.end(), selectedGroup_) == d.end()) d.push_back(selectedGroup_);
  if (scope_.valid()) std::erase(d, scope_);  // a group panel never copies its own group (its frame is not a block there)
  if (d.empty()) {
    if (scope_.valid()) return false;
    ctx_.setStatus("Copy: select blocks first (click, Ctrl+click or drag a box around them)");
    return false;
  }
  return copyBlocks(d);
}

bool ProjectPatchView::pasteAt(graph::Point2 at, bool loose) {
  sync();
  const doc::BlockSet& clip = ctx_.blockClipboard();
  if (clip.empty()) {
    ctx_.setStatus("Paste: nothing copied (Ctrl+C copies the selected blocks)");
    return false;
  }
  doc::TrackId track;
  doc::DeviceId group;
  uint32_t band = kNone;
  if (!placeTarget(at, track, group, band)) {
    ctx_.setStatus("Paste: there is no track to place it on");
    return false;
  }
  std::string note;  // TB.9
  doc::ops::EditResult e = ctx_.pasteBlockClipboard(
      [&](const doc::Project& p, const doc::DeviceSet& set) {
        // CX.1: an instrument on a track whose notes go nowhere takes them, as one from the node menu does.
        const auto tops = std::count_if(set.blocks.devices.begin(), set.blocks.devices.end(), [](const doc::DevicePtr& d) { return !d->group.valid(); });
        const auto top = std::find_if(set.blocks.devices.begin(), set.blocks.devices.end(), [](const doc::DevicePtr& d) { return !d->group.valid(); });
        if (!loose && !group.valid() && tops == 1 && doc::isGroupDevice(**top) && doc::playsWholeNotes(set.blocks.devices, (*top)->id))
          return doc::ops::pasteBlocksAtNotes(p, ctx_.store().ids(), track, set.blocks);
        return doc::ops::pasteBlocks(p, ctx_.store().ids(), track, set.blocks, group);
      }, &note);
  if (!e) {
    ctx_.setStatus(e.error().message);
    return false;
  }
  const SeriesDrop pointed = canvas_->pointedPlace(canvas_->toDevice(at), {});  // CD.1
  PlaceStep step = placeStep(std::span<const doc::TrackId>(&track, 1));
  // The top-level blocks of the copy come first in Edit::devices (the rest are inside them), in the copy's order.
  size_t count = 0;
  std::vector<uint32_t> copied;  // the top-level blocks' ids where they were copied from
  for (const doc::DevicePtr& d : clip.devices)
    if (!d->group.valid()) ++count, copied.push_back(d->id.value);
  const std::vector<doc::DeviceId> top(e->devices.begin(), e->devices.begin() + static_cast<std::ptrdiff_t>(std::min(count, e->devices.size())));
  // bug-spawn-resize: a paste keeps the copied blocks' sizes (not the zoom's), and the blocks already there their places.
  SavedPlaces nudges = saved();
  for (size_t i = 0; i < top.size() && i < copied.size(); ++i)
    for (const auto& [id, k] : ctx_.clipboards().blocks.scales)
      if (id == copied[i]) nudges.at(top[i].value).scale = k;
  const std::vector<Place> before = places();
  StoreGesture gesture(ctx_.store(), "Paste");
  settleHeld_ = true;
  if (!apply(e, "Paste")) {
    settleHeld_ = false;
    for (const doc::DeviceId d : top) nudges.drop(d.value);
    return false;
  }
  (void)keepPlaces(before);
  // Each at the pointer, a step apart (the overlap rule then gives them room).
  for (size_t i = 0; i < top.size(); ++i)
    placeAt(top[i], {at.x + 24.0f * static_cast<float>(i), at.y + 24.0f * static_cast<float>(i)}, {}, {});
  settleHeld_ = false;
  const bool wired = !loose && wirePlaced(top, pointed, at, step);
  gesture.commit();
  if (wired) keepPlaceStep(std::move(step));
  else (void)settleOverlaps();
  canvas_->clearSelection();
  if (top.size() == 1 && doc::isGroupDevice(*ctx_.findDevice(top.front()).device)) selectGroup(top.front());
  ctx_.setStatus("Pasted " + std::to_string(e->devices.size()) + (e->devices.size() == 1 ? " block" : " blocks") + (note.empty() ? "" : ": " + note));
  return true;
}

bool ProjectPatchView::duplicateSelection() {
  sync();
  std::vector<doc::DeviceId> d = selectedDevices();
  if (scope_.valid()) std::erase(d, scope_);  // (a group panel's own group is not a block there)
  if (d.empty()) {
    if (scope_.valid()) return false;
    ctx_.setStatus("Duplicate: select blocks first (click, Ctrl+click or drag a box around them)");
    return false;
  }
  const doc::Snapshot start = ctx_.doc();
  const doc::Project& p = *start;
  Result<doc::BlockSet> set = doc::ops::copyBlocks(p, d);
  if (!set) {
    ctx_.setStatus("Duplicate: " + set.error().message);
    return false;
  }
  const doc::DeviceLoc first = doc::findDevice(p, d.front());
  if (first.track == nullptr) return false;
  // The originals' world rects (an opened capsule: its frame) and the selection's width: the copies go that far right.
  struct Orig {
    doc::DeviceId id;
    graph::Point2 centre;
  };
  std::vector<Orig> origs;
  float x0 = 1e30f, x1 = -1e30f;
  for (const doc::DevicePtr& dev : set->devices) {
    if (dev->group.valid()) continue;  // (inside a copied group)
    const uint32_t n = patch_.nodeOf(dev->id);
    if (n == kNone) continue;
    const Node& nd = patch_.nodes[n];
    const bool capsule = nd.group && nd.groupOpen;
    const float a = capsule ? nd.frameX0 : nd.x, b = capsule ? nd.frameX1 : nd.x + nd.w;
    const float ya = capsule ? nd.frameY0 : nd.y, yb = capsule ? nd.frameY1 : nd.y + nd.h;
    x0 = std::min(x0, a);
    x1 = std::max(x1, b);
    origs.push_back({dev->id, {0.5f * (a + b), 0.5f * (ya + yb)}});
  }
  doc::ops::EditResult e = doc::ops::pasteBlocks(p, ctx_.store().ids(), first.track->id, *set, first.device->group);
  if (!e) {
    ctx_.setStatus("Duplicate: " + e.error().message);
    return false;
  }
  size_t count = 0;
  for (const doc::DevicePtr& dev : set->devices)
    if (!dev->group.valid()) ++count;
  const std::vector<doc::DeviceId> top(e->devices.begin(), e->devices.begin() + static_cast<std::ptrdiff_t>(std::min(count, e->devices.size())));
  // The copies keep their originals' sizes.
  SavedPlaces nudges = saved();
  size_t oi = 0;
  for (const doc::DevicePtr& dev : set->devices) {
    if (dev->group.valid()) continue;
    if (oi < top.size())
      if (const doc::PatchNudge* its = nudges.find(dev->id.value); its != nullptr && its->scale != 1.0f) {
        const float k = its->scale;
        nudges.at(top[oi].value).scale = k;
      }
    ++oi;
  }
  const std::vector<Place> before = places();
  PlaceStep step = placeStep(std::span<const doc::TrackId>(&first.track->id, 1));
  ctx_.seedPluginCopies(*e);
  StoreGesture gesture(ctx_.store(), "Duplicate");
  settleHeld_ = true;
  if (!apply(e, "Duplicate")) {
    settleHeld_ = false;
    for (const doc::DeviceId id : top) nudges.drop(id.value);
    return false;
  }
  (void)keepPlaces(before);
  const float dx = (x1 > x0 ? x1 - x0 : 0.0f) + 24.0f;
  for (size_t i = 0; i < top.size(); ++i) {
    // The copy of the i-th top-level block (set order) beside its original.
    const doc::DevicePtr* src = nullptr;
    size_t k = 0;
    for (const doc::DevicePtr& dev : set->devices)
      if (!dev->group.valid() && k++ == i) src = &dev;
    for (const Orig& o : origs)
      if (src && o.id == (*src)->id) placeAt(top[i], {o.centre.x + dx, o.centre.y});
  }
  settleHeld_ = false;
  // CD.1: into the path right after the originals, where that is one cable on.
  bool wired = false;
  if (const auto ends = doc::ops::seriesEnds(p, ctx_.deviceLibrary(), d); ends && !freeRack_ && !inSeries(top)) {
    const std::string out = doc::mainPortsOf(*doc::findDevice(p, ends->out).device, ctx_.deviceLibrary()).out;
    const doc::WireList& ws = doc::wiresOf(p);
    const auto cables = std::count_if(ws.begin(), ws.end(), [&](const doc::Wire& w) {
      return w.from == ends->out && !w.normal && !w.toRecordInput() && (w.port.empty() || w.port == out);
    });
    doc::ops::SeriesPlace after;
    after.kind = doc::ops::SeriesPlace::Kind::After;
    after.block = ends->out;
    wired = cables == 1 && fitsInSeries(top, after) && placeInSeries(top, after, 0.0f, 0.0f, &step);
  }
  gesture.commit();
  if (wired) {
    for (const doc::DeviceId id : top) step.places.emplace_back(id.value, std::nullopt);
    keepPlaceStep(std::move(step));
  } else {
    (void)settleOverlaps();
  }
  sync();
  // The copies selected.
  canvas_->clearSelection();
  selectedGroup_ = {};
  std::vector<uint32_t> nodes;
  for (const doc::DeviceId id : top) {
    const uint32_t n = patch_.nodeOf(id);
    if (n != kNone && n < scene_.sceneNode.size() && scene_.sceneNode[n] != kNone) nodes.push_back(scene_.sceneNode[n]);
  }
  if (!nodes.empty()) canvas_->select(nodes, {});
  else if (top.size() == 1 && doc::isGroupDevice(*ctx_.findDevice(top.front()).device)) selectGroup(top.front());
  ctx_.setStatus("Duplicated " + std::to_string(top.size()) + (top.size() == 1 ? " block" : " blocks"));
  return true;
}

bool ProjectPatchView::renameBlock(doc::DeviceId device) {
  return canvas_->beginRename(device, [this, device](const std::string& name) {
    (void)apply(doc::ops::renameDevice(*ctx_.doc(), device, name), "Rename");
  });
}

bool ProjectPatchView::renameSelection() {
  const std::vector<doc::DeviceId> d = selectedDevices();
  return d.size() == 1 && renameBlock(d.front());
}

bool ProjectPatchView::saveGroupPreset(doc::DeviceId group) {
  const doc::DeviceLoc l = ctx_.findDevice(group);
  if (l.device == nullptr || !doc::isGroupDevice(*l.device)) {
    ctx_.setStatus("Save as Group Preset: not a group");
    return false;
  }
  const doc::DeviceId one[1] = {group};
  const Result<doc::ops::PresetBlocks> set = doc::ops::presetBlocks(*ctx_.doc(), one);
  if (!set) {
    ctx_.setStatus(set.error().message);
    return false;
  }
  Result<std::string> path = ctx_.library().saveGroupPreset(set->blocks, l.device->name.empty() ? std::string("Group") : l.device->name);
  if (!path) {
    ctx_.setStatus("Save as Group Preset: " + path.error().message);
    return false;
  }
  ctx_.setStatus("Saved group preset " + *path + (set->strokes ? ". " + std::string(doc::ops::kNoStrokesInPreset) : std::string()));
  return true;
}

void ProjectPatchView::setGroupOpen(doc::DeviceId group, bool open) {
  const bool now = groupOpen(group);
  if (now == open) return;
  landPush();  // IS.8c: (its blocks' places are none any more)
  layAnewAround(group);
  turnFrom_.clear(), turnHolds_.clear();
  if (const uint32_t at = patch_.nodeOf(group); at < patch_.nodes.size()) {
    for (const Node& n : patch_.nodes)
      if (n.kind == NodeKind::Device && n.band == patch_.nodes[at].band) turnFrom_.emplace(n.device.value, ui::Rect{n.x, n.y, n.x + n.w, n.y + n.h});
    for (uint32_t n = at; n < patch_.nodes.size(); n = patch_.nodes[n].capsule) turnHolds_.push_back(patch_.nodes[n].device.value);
  }
  if (open) std::erase(closedGroups_, group);
  else closedGroups_.push_back(group);
  if (!open && selectedGroup_ == group) selectedGroup_ = {};
  turning_ = group;  // IS.5: it stays where it is, not what is beside it
  relayout();
  turning_ = {};
  reveal({&group, 1});
}

bool ProjectPatchView::groupOpen(doc::DeviceId group) const noexcept {
  return std::find(closedGroups_.begin(), closedGroups_.end(), group) == closedGroups_.end();
}

void ProjectPatchView::selectGroup(doc::DeviceId group) {
  if (group.valid() && canvas_->scene()) canvas_->clearSelection();  // one selection: the group alone
  if (selectedGroup_ == group) return;
  selectedGroup_ = group;
  canvas_->markDirty();
  syncModulationFocus();  // MD.3: an opened module selected: its cables' ranges lit (was left as the last selection gave)
}

bool ProjectPatchView::toggleMute(doc::TrackId track) {
  const doc::TrackId one[1] = {track};
  return apply(doc::ops::toggleTracksMute(*ctx_.doc(), one), "Track Activator");
}

bool ProjectPatchView::solo(doc::TrackId track, bool additive) {
  return apply(ctx_.pressSolo({&track, 1}, additive), "Solo");
}

void ProjectPatchView::beginValueGesture(const char* label) {
  if (valueGesture_) return;
  valueGesture_ = ctx_.store().beginGesture(label).ok();
}

void ProjectPatchView::setVolume(doc::TrackId track, float db) { (void)ctx_.store().dispatch(doc::SetTrackVolume{track, db}); }
void ProjectPatchView::setPan(doc::TrackId track, float pan) { (void)ctx_.store().dispatch(doc::SetTrackPan{track, pan}); }

std::vector<ui::MenuItem> ProjectPatchView::panLawItems(doc::TrackId track) {
  std::vector<ui::MenuItem> items;
  const doc::Track* t = ctx_.doc() ? doc::findTrackPtr(*ctx_.doc(), track) : nullptr;
  if (t == nullptr) return items;
  for (const doc::PanMode m : doc::kPanModes) {
    ViewContext* cx = &ctx_;
    ui::MenuItem it = ui::MenuItem::item(std::string(doc::panModeName(m)), [cx, track, m] {
      if (Status st = cx->store().dispatch(doc::SetTrackPanMode{track, m}); !st) cx->setStatus("Pan Law: " + st.error().message);
    });
    it.checked = t->mixer.panMode == m;
    items.push_back(std::move(it));
  }
  return items;
}

ui::Menu* ProjectPatchView::openPanLawMenu(doc::TrackId track, Vec2 at) {
  std::vector<ui::MenuItem> items = panLawItems(track);
  if (items.empty()) return nullptr;
  return ui::openContextMenu(*canvas_, at, std::move(items));
}
void ProjectPatchView::setSend(doc::TrackId track, doc::TrackId ret, float db) {
  (void)ctx_.store().dispatch(doc::SetSendLevel{track, ret, db});
}

void ProjectPatchView::endValueGesture() {
  if (!valueGesture_) return;
  valueGesture_ = false;
  (void)ctx_.store().commitGesture();
}

void ProjectPatchView::cancelValueGesture() {
  if (!valueGesture_) return;
  valueGesture_ = false;
  (void)ctx_.store().cancelGesture();
}

void ProjectPatchView::nudge(uint32_t entity, float dx, float dy) { nudge(std::span<const uint32_t>(&entity, 1), dx, dy); }

void ProjectPatchView::commitPlaces() {
  std::vector<uint32_t> all{0};
  for (const ModelCache::Placed& pl : pendingPlaces_)
    if (std::find(all.begin(), all.end(), pl.group) == all.end()) all.push_back(pl.group);
  commitPlaces(all);
}

void ProjectPatchView::commitPlaces(std::span<const uint32_t> only) {
  if (pendingPlaces_.empty()) return;
  const auto wanted = [&](const ModelCache::Placed& pl) { return std::find(only.begin(), only.end(), pl.group) != only.end(); };
  SavedPlaces nudges = saved();
  for (const ModelCache::Placed& pl : pendingPlaces_) {
    if (!wanted(pl)) continue;
    doc::PatchNudge& nu = nudges.at(pl.device);
    if (pl.pin) {  // a group's slot: its chain pins' row and its size
      if (nu.pinTop == 0.0f) nu.pinTop = pl.x, nu.slotW = pl.w, nu.slotH = pl.h;
      continue;
    }
    if (pl.wall) {  // BR22.B: the band's blocks held right of its left edge
      nudges.moveTop(pl.device, pl.x, 0.0f);
      continue;
    }
    if (nu.placeIn == pl.group) continue;  // (another view stored it first)
    nudges.putIn(pl.device, pl.group, pl.x, pl.y);
  }
  std::erase_if(pendingPlaces_, wanted);
}

void ProjectPatchView::layAnewAround(doc::DeviceId turned) {
  const doc::DeviceLoc at = ctx_.findDevice(turned);
  if (at.track == nullptr || at.device == nullptr) return;
  SavedPlaces nudges = saved();
  if (nudges.empty()) return;
  uint32_t guard = 0;
  for (doc::DeviceId g = at.device->group; g.valid() && guard < 64; ++guard) {
    bool hand = false;
    const auto in = [&](const doc::DevicePtr& d) {
      const doc::PatchNudge* n = d->group == g ? nudges.find(d->id.value) : nullptr;
      return n != nullptr && n->placeIn == g.value ? n : nullptr;
    };
    for (const doc::DevicePtr& d : at.track->devices)
      if (const doc::PatchNudge* n = in(d)) hand |= n->byHand;
    if (!hand) {
      for (const doc::DevicePtr& d : at.track->devices)
        if (in(d) != nullptr) (void)nudges.home(d->id.value);
      nudges.dropSlot(g.value);
    }
    const doc::Device* up = ctx_.findDevice(g).device;
    g = up != nullptr ? up->group : doc::DeviceId{};
  }
}

bool ProjectPatchView::holdFrame(doc::DeviceId group, graph::Point2 topLeft) {
  const uint32_t n = patch_.nodeOf(group);
  if (n == kNone || patch_.nodes[n].device != group || canvas_->fixedNode(n)) return false;
  const float dx = topLeft.x - patch_.nodes[n].x, dy = topLeft.y - patch_.nodes[n].y;
  if (std::fabs(dx) < 0.5f && std::fabs(dy) < 0.5f) return false;
  const uint32_t in[] = {patch_.nodes[n].capsule != kNone ? patch_.nodes[patch_.nodes[n].capsule].device.value : 0u};
  commitPlaces(in);
  const float unit = placeUnit(group.value);
  saved().move(group.value, dx, dy, unit);
  ctx_.viewStateChanged();
  relayout();
  return true;
}

float ProjectPatchView::placeUnit(uint32_t entity) const noexcept {
  for (const Node& n : patch_.nodes)
    if (n.kind == NodeKind::Device && n.device.value == entity) return n.frameScale > 0.0f ? n.frameScale : 1.0f;
  return 1.0f;
}

SavedPlaces ProjectPatchView::saved() const { return SavedPlaces(ctx_.store().view().patchNudges, patch_.nudged); }

float ProjectPatchView::heldAtWall(std::span<const uint32_t> entities, float dx) const noexcept {
  if (dx >= 0.0f || !walled(patch_)) return dx;
  for (const Node& n : patch_.nodes) {
    if (n.kind != NodeKind::Device || n.capsule != kNone || n.band >= patch_.bands.size()) continue;
    if (std::find(entities.begin(), entities.end(), n.device.value) == entities.end()) continue;
    dx = std::max(dx, std::min(0.0f, bandWall(patch_.bands[n.band]) - n.x));
  }
  return dx;
}

void ProjectPatchView::nudge(std::span<const uint32_t> entities, float dx, float dy) {
  if (!patch_.nudged) {  // IS.7a: only what is in a group has a place of its own there (IS.7b: the others' are the document's: moveByHand)
    std::vector<uint32_t> inside;
    for (const uint32_t e : entities)
      if (const uint32_t n = patch_.nodeOf(doc::DeviceId{e}); n != kNone && patch_.nodes[n].device.value == e && patch_.nodes[n].capsule != kNone) inside.push_back(e);
    if (inside.size() != entities.size()) return inside.empty() ? void() : nudge(inside, dx, dy);
  }
  dx = heldAtWall(entities, dx);  // BR22.B
  if ((dx == 0.0f && dy == 0.0f) || entities.empty()) return;
  std::vector<uint32_t> levels;  // BR.H: a move is from where the blocks are shown (IS.8c: those of its group)
  for (const uint32_t entity : entities) {
    const uint32_t n = patch_.nodeOf(doc::DeviceId{entity}), c = n < patch_.nodes.size() ? patch_.nodes[n].capsule : kNone;
    levels.push_back(c != kNone ? patch_.nodes[c].device.value : 0u);
  }
  commitPlaces(levels);
  SavedPlaces nudges = saved();
  for (const uint32_t entity : entities) {
    const float unit = placeUnit(entity);
    nudges.move(entity, dx, dy, unit);
    nudges.byHand(entity);
    nudges.tidy(entity);  // TX.resize: a scaled block keeps its entry
    movedByHand(entity);  // BR22.B
    moved_.push_back(entity);  // TX.block-drag: it gives way most if it now overlaps a block
  }
  ctx_.viewStateChanged();
  stale_ = true;
  sync();
}

// bug-spawn-resize: a nudge is an offset from the block's slot in the layout (its place in the main path's series, on the
// row under it, in its capsule's circuit), and a slot moves when a block before it changes (one added to the path or the
// circuit, a face stretched). keepPlaces writes that shift back into the nudges of the blocks that were there.
std::vector<ProjectPatchView::Place> ProjectPatchView::places() const {
  std::vector<Place> out;
  out.reserve(patch_.nodes.size());
  for (const Node& n : patch_.nodes) {
    if (n.kind != NodeKind::Device || !n.device.valid() || n.band >= patch_.bands.size()) continue;
    // MX.11: a block in a circuit area is where the area's fit puts its place (its place is kept as it is).
    if (n.capsule != kNone && n.capsule < patch_.nodes.size() && patch_.nodes[n.capsule].circuit) continue;
    graph::Point2 o{patch_.bands[n.band].x0, patch_.bands[n.band].y};
    if (n.capsule != kNone && n.capsule < patch_.nodes.size()) o = {patch_.nodes[n.capsule].frameX0, patch_.nodes[n.capsule].frameY0};
    const bool capsule = n.group && n.groupOpen;
    out.push_back({n.device.value, (capsule ? n.frameX0 : n.x) - o.x, (capsule ? n.frameY0 : n.y) - o.y});
  }
  return out;
}

std::vector<ProjectPatchView::Held> ProjectPatchView::heldPlaces() const {
  std::vector<Held> out;
  for (const Node& n : patch_.nodes) {
    if (n.kind != NodeKind::Device || !n.device.valid() || n.capsule != kNone || n.band >= patch_.bands.size()) continue;
    const Band& b = patch_.bands[n.band];
    const bool capsule = n.group && n.groupOpen;
    out.push_back({n.device.value, b.track.value, (capsule ? n.frameX0 : n.x) - b.x0, (capsule ? n.frameY0 : n.y) - b.y,
                   capsule ? n.frameX1 - n.frameX0 : n.w, capsule ? n.frameY1 - n.frameY0 : n.h});
  }
  // BR.Z: the bands' mixers (device 0): an unplaced mixer follows the lanes' right end, which a cable change moves.
  for (const Band& b : patch_.bands)
    if (b.mixer != kNone && b.mixer < patch_.nodes.size())
      out.push_back({0, b.track.value, patch_.nodes[b.mixer].x - b.x0, patch_.nodes[b.mixer].y - b.y, 0.0f, 0.0f});
  return out;
}

// BR.Z: per band (by its track id) the document cables shown between its top-level blocks, its source, its mixer
// (sorted wire ids; ids are never reused, so two equal lists are the same cables).
ProjectPatchView::BandCables ProjectPatchView::bandCables() const {
  BandCables out;
  auto top = [&](uint32_t n) { return n < patch_.nodes.size() && patch_.nodes[n].capsule == kNone && patch_.nodes[n].band < patch_.bands.size(); };
  for (const Edge& e : patch_.edges) {
    if (!e.wire.valid() || !top(e.from) || !top(e.to)) continue;
    const uint32_t a = patch_.bands[patch_.nodes[e.from].band].track.value, b = patch_.bands[patch_.nodes[e.to].band].track.value;
    out[a].push_back(e.wire.value);
    if (b != a) out[b].push_back(e.wire.value);
  }
  for (auto& [track, ids] : out) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  }
  return out;
}

void ProjectPatchView::noteSeenBlocks() {
  for (const Node& n : patch_.nodes)
    if (n.kind == NodeKind::Device && n.device.valid() && n.capsule == kNone && n.band < patch_.bands.size())
      seenBlocks_[n.device.value] = patch_.bands[n.band].track.value;
}

bool ProjectPatchView::holdPlaces(const std::vector<Held>& before, const BandCables& cablesBefore,
                                  const std::unordered_map<uint32_t, float>& heightsBefore) {
  if (before.empty()) return false;
  // The bands whose every top-level block was shown before on that band, and whose blocks changed (one went, or one it
  // showed earlier came back) or (BR.Z) whose cables did: a band with the same blocks and cables as before (a param
  // change, a face that grew) lays out as it did.
  std::vector<uint8_t> holds(patch_.bands.size(), 1), changed(patch_.bands.size(), 0);
  std::vector<uint32_t> nowCount(patch_.bands.size(), 0);
  std::unordered_map<uint32_t, uint32_t> wasOn, wasCount;  // device → its track before; track → its blocks before
  std::unordered_map<uint32_t, const Held*> wasAt;         // BR.Z: device → its place and size before
  std::vector<uint8_t> sized(patch_.bands.size(), 0);      // BR.Z: a block of the band changed size
  wasOn.reserve(before.size());
  for (const Held& h : before)
    if (h.device != 0) wasOn[h.device] = h.track, ++wasCount[h.track], wasAt[h.device] = &h;
  for (const Node& n : patch_.nodes) {
    if (n.kind != NodeKind::Device || !n.device.valid() || n.capsule != kNone || n.band >= patch_.bands.size()) continue;
    ++nowCount[n.band];
    const auto it = seenBlocks_.find(n.device.value);
    if (it == seenBlocks_.end() || it->second != patch_.bands[n.band].track.value) holds[n.band] = 0;
    if (const auto w = wasOn.find(n.device.value); w == wasOn.end() || w->second != patch_.bands[n.band].track.value)
      changed[n.band] = 1;  // back (an undo): not on this band before
    if (const auto w = wasAt.find(n.device.value); w != wasAt.end()) {
      const bool capsule = n.group && n.groupOpen;
      const float nw = capsule ? n.frameX1 - n.frameX0 : n.w, nh = capsule ? n.frameY1 - n.frameY0 : n.h;
      if (std::fabs(nw - w->second->w) >= 0.5f || std::fabs(nh - w->second->h) >= 0.5f) sized[n.band] = 1;
    }
  }
  bool relaid = false;
  bool blocksChanged = false;  // some band lost a block or got one back (BR.M's change: mixers and heights follow, as before)
  const BandCables cablesNow = bandCables();
  static const std::vector<uint32_t> kNoCables;
  auto cablesOf = [](const BandCables& c, uint32_t track) -> const std::vector<uint32_t>& {
    const auto it = c.find(track);
    return it != c.end() ? it->second : kNoCables;
  };
  for (uint32_t b = 0; b < patch_.bands.size(); ++b) {
    const auto w = wasCount.find(patch_.bands[b].track.value);
    if ((w == wasCount.end() ? 0u : w->second) != nowCount[b]) changed[b] = 1;  // (no block new to it: one went)
    if (changed[b] != 0) blocksChanged = true, relaid = heldBandH_.erase(patch_.bands[b].track.value) != 0 || relaid;
    // BR.Z: its cables changed — unless a block of it changed size in the same change (a face that grew makes its
    // room: laid out afresh, as before).
    if (sized[b] == 0 && cablesOf(cablesBefore, patch_.bands[b].track.value) != cablesOf(cablesNow, patch_.bands[b].track.value))
      changed[b] = 1;
    // BR.Z: a band that lays out afresh (a block new to it) or whose blocks changed (above) takes its own height
    // again; one held for its cables keeps the height it was shown at (below: else its path's or its off-path row's
    // slots — where none of its blocks is any more — would grow or shrink it, and every band under it would move).
    if (holds[b] == 0 && heldBandH_.erase(patch_.bands[b].track.value) != 0) relaid = true;  // (built with it: again)
    holds[b] &= changed[b];
  }
  SavedPlaces nudges = saved();
  bool moved = relaid;
  // BR.Z: a change of CABLES only (every band's blocks as before) also keeps the bands' heights and the mixers:
  const bool cablesOnly = !blocksChanged && std::find(holds.begin(), holds.end(), uint8_t{1}) != holds.end();
  for (uint32_t b = 0; cablesOnly && b < patch_.bands.size(); ++b) {
    const Band& band = patch_.bands[b];
    if (holds[b] == 0 || band.folded) continue;
    const auto h = heightsBefore.find(band.track.value);
    if (h == heightsBefore.end() || std::fabs(band.h - laneBlock(band) - h->second) < 0.5f) continue;
    heldBandH_[band.track.value] = h->second;
    moved = true;
  }
  // … no mixer moves either (the held band's own, and the others' that line up with it at the lanes' right end): one
  // that would is PLACED where it was shown (PatchNudge::mixerPlaced, as a drag places it; its menu's Home lets it
  // follow the lanes again). (Not when blocks went or came back: a spawn's undo takes the mixer back with it.)
  if (cablesOnly)
    for (const Held& h : before) {
      if (h.device != 0) continue;
      const uint32_t bi = patch_.bandOf(doc::TrackId{h.track});
      if (bi == kNone || bi >= patch_.bands.size() || patch_.bands[bi].mixer == kNone) continue;
      const Band& b = patch_.bands[bi];
      const Node& mx = patch_.nodes[b.mixer];
      if (std::fabs(mx.x - b.x0 - h.x) < 0.5f && std::fabs(mx.y - b.y - h.y) < 0.5f) continue;
      (void)nudges.placeMixer(h.track, h.x, h.y);
      moved = true;
    }
  for (const Held& h : before) {
    if (h.device == 0) continue;
    const uint32_t i = patch_.nodeOf(doc::DeviceId{h.device});
    if (i == kNone || i >= patch_.nodes.size()) continue;
    const Node& n = patch_.nodes[i];
    if (n.kind != NodeKind::Device || n.device.value != h.device || n.capsule != kNone || n.band >= patch_.bands.size()) continue;
    const Band& b = patch_.bands[n.band];
    if (holds[n.band] == 0 || b.track.value != h.track) continue;
    const bool capsule = n.group && n.groupOpen;
    const float dx = h.x - ((capsule ? n.frameX0 : n.x) - b.x0), dy = h.y - ((capsule ? n.frameY0 : n.y) - b.y);
    if (std::fabs(dx) < 0.5f && std::fabs(dy) < 0.5f) continue;
    if (const doc::PatchNudge* e = nudges.find(h.device); e != nullptr && e->placeIn != 0) continue;  // (BR.H's)
    nudges.move(h.device, dx, dy, n.frameScale > 0.0f ? n.frameScale : 1.0f);
    moved = true;
  }
  if (moved) ctx_.viewStateChanged();
  return moved;
}

bool ProjectPatchView::keepPlaces(const std::vector<Place>& before) {
  sync();
  if (before.empty()) return false;
  std::unordered_map<uint32_t, graph::Point2> was;
  was.reserve(before.size());
  for (const Place& p : before) was.emplace(p.device, graph::Point2{p.x, p.y});
  commitPlaces();  // BR.H
  SavedPlaces nudges = saved();
  bool moved = false;
  for (const Place& now : places()) {
    const auto it = was.find(now.device);
    if (it == was.end()) continue;
    const float dx = it->second.x - now.x, dy = it->second.y - now.y;
    if (std::fabs(dx) < 0.5f && std::fabs(dy) < 0.5f) continue;
    const float unit = placeUnit(now.device);
    nudges.move(now.device, dx, dy, unit);
    nudges.tidy(now.device);
    moved = true;
  }
  if (!moved) return false;
  ctx_.viewStateChanged();
  const bool held = settleHeld_;
  settleHeld_ = true;  // (the caller's change settles once it is done)
  relayout();
  settleHeld_ = held;
  return true;
}

void ProjectPatchView::resetLayout() {
  // TX.resize: the positions only; a block's size is the user's choice for that block (Reset Size / S + double-click).
  const bool held = !heldBandH_.empty();
  heldBandH_.clear();  // BR.Z: the bands at the layout's own heights again
  const bool changed = saved().homeAll() || held;
  if (changed) {
    ctx_.viewStateChanged();
    stale_ = true;
  }
  if (wholeSong()) return resetIsland({});  // IS.7b
  if (changed) sync();
}

// ---- TX.mixer-look: a placed mixer ----------------------------------------------------------------------------------

bool ProjectPatchView::placeMixer(doc::TrackId track, graph::Point2 at) {
  const uint32_t b = patch_.bandOf(track);
  if (b == kNone || patch_.bands[b].mixer == kNone || !std::isfinite(at.x) || !std::isfinite(at.y)) return false;
  const Band& band = patch_.bands[b];
  // From the band's top-left (whole units), never left of it nor over its title strip (the layout keeps that too).
  const float rx = std::max(0.0f, std::round(at.x - band.x0)), ry = std::max(metrics::kTitle, std::round(at.y - band.y));
  if (!saved().placeMixer(track.value, rx, ry)) return false;
  ctx_.viewStateChanged();
  stale_ = true;
  sync();
  return true;
}

bool ProjectPatchView::unplaceMixer(doc::TrackId track) {
  if (!saved().unplaceMixer(track.value)) return false;
  ctx_.viewStateChanged();
  stale_ = true;
  sync();
  return true;
}

bool ProjectPatchView::mixerPlaced(doc::TrackId track) const noexcept {
  return saved().mixerPlaced(track.value);
}

float ProjectPatchView::blockScale(doc::DeviceId device) const noexcept {
  const doc::PatchNudge* n = saved().find(device.value);
  return n == nullptr ? 1.0f : n->scale;
}

float ProjectPatchView::clampBlockScale(float scale, bool snap) noexcept {
  if (!std::isfinite(scale)) return 1.0f;
  float k = std::clamp(scale, doc::kMinPatchScale, doc::kMaxPatchScale);
  if (snap) return std::clamp(std::round(k / kBlockScaleStep) * kBlockScaleStep, doc::kMinPatchScale, doc::kMaxPatchScale);
  if (std::fabs(k - 1.0f) < kBlockScaleDetent) return 1.0f;  // a detent at its own size
  return std::round(k * 100.0f) / 100.0f;                    // whole percent (tidy files, fewer re-layouts)
}

bool ProjectPatchView::setBlockScale(doc::DeviceId device, float scale) {
  const float k = clampBlockScale(scale, false);
  if (k == blockScale(device)) return false;
  SavedPlaces nudges = saved();
  doc::PatchNudge& n = nudges.at(device.value);
  n.scale = k;
  nudges.tidy(device.value);
  ctx_.viewStateChanged();
  ++stats_.rescales;
  if (std::find(resized_.begin(), resized_.end(), device.value) == resized_.end()) resized_.push_back(device.value);
  relayout();  // model + scene again (the lowering kept: view state is not the document)
  return true;
}

void ProjectPatchView::setCircuitLayout(std::optional<doc::CircuitLayout> layout) {
  if (layout == layout_) return;
  if (morph_.active) finishMorph();  // (it moves the keys)
  const CablesStill still(*canvas_);
  landPush();
  // IS.5: what the view is on: the track around its middle, when that takes up most of it. None: the whole.
  const doc::TrackId on = shown() && fitted_ ? trackOn() : doc::TrackId{};
  leaveRoots();
  layout_ = layout;
  pendingPlaces_.clear();
  viewAnim_.active = false;
  animTarget_ = {};
  fitted_ = false;
  stale_ = true;
  layoutChanged();
  if (!shown() || embedded()) return;  // (showing it lays it out and frames it)
  if (wholeSong()) (void)setShownTracks({});
  if (tree() != nullptr) tree()->layoutNow();  // (the canvas is another size: the path bar)
  if (wholeSong()) {
    if (pathBar_ != nullptr) pathBar_->showSwitch(!floating());
    followed_ = selectedTracks();
    if (!on.valid() || !goToTracks({&on, 1}, false)) (void)goToLevel({}, false);
    return;
  }
  // CV.2: the selected tracks again; the one looked at, if it is none of them.
  std::vector<doc::TrackId> tracks = selectedTracks();
  if (on.valid() && !tracks.empty() && !coveredBy(*ctx_.doc(), tracks, on)) tracks = {on};
  (void)setShownTracks(tracks);
  sync();
  if (floating() && !tracks.empty()) foldAllBut(tracks);
  else if (openBands(tracks)) relayout();
  if (tree() != nullptr) tree()->layoutNow();  // (the lanes' ruler)
  if (on.valid()) focusBand(on, false);
  else frameTracks(tracks);
}

doc::TrackId ProjectPatchView::trackOn() const {
  if (wholeSong()) {
    for (size_t i = levels_.size(); i-- > 0;)
      if (levels_[i].kind == Level::Kind::Track) return doc::TrackId{levels_[i].id};
    return {};
  }
  if (patch_.rooted && !rootPath_.empty()) {
    const doc::DeviceLoc at = ctx_.findDevice(root());
    return at.track != nullptr ? at.track->id : doc::TrackId{};
  }
  const ui::IRect r = canvas_->rect();
  const uint32_t b = canvas_->bandAt({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
  if (b == kNone) return {};
  const Band& band = patch_.bands[b];
  const Rect on = canvas_->deviceRect(band.x0, band.y, band.x1 - band.x0, band.h);
  return on.y1 - on.y0 >= 0.4f * static_cast<float>(r.h) || patch_.bands.size() == 1 ? band.track : doc::TrackId{};
}

ui::MenuItem ProjectPatchView::zoomOutItem() {
  ui::MenuItem out = ui::MenuItem::item("Zoom Out", [this] { goOneOut(); }, "Q");
  out.enabled = canZoomOut() || (space_ != nullptr && space_->asks());
  return out;
}

float ProjectPatchView::mixerBaseScale() const noexcept {
  return patch_.mixerScale;
}

float ProjectPatchView::mixerScale(doc::TrackId track) const noexcept {
  const doc::PatchNudge* n = saved().find(track.value);
  const float f = n == nullptr || !std::isfinite(n->scale) ? 1.0f : n->scale;
  return std::clamp(mixerBaseScale() * f, doc::kMinPatchScale, doc::kMaxPatchScale);
}

bool ProjectPatchView::setMixerScale(doc::TrackId track, float scale) {
  // Clamped and detented as a block's (at the default size), stored as the factor on the default.
  const float base = mixerBaseScale();
  const float k = std::clamp(clampBlockScale(scale / base, false) * base, doc::kMinPatchScale, doc::kMaxPatchScale);
  if (k == mixerScale(track)) return false;
  SavedPlaces nudges = saved();
  doc::PatchNudge& n = nudges.at(track.value);
  n.scale = k / base;
  nudges.tidy(track.value);
  ctx_.viewStateChanged();
  ++stats_.rescales;
  relayout();
  return true;
}

// ---- TX.orbit-ports ---------------------------------------------------------------------------------------------------

bool ProjectPatchView::portPinned(doc::DeviceId device, bool input) const noexcept {
  const doc::PatchNudge* n = saved().find(device.value);
  return n != nullptr && (input ? n->inPinned : n->outPinned);
}

bool ProjectPatchView::pinPort(doc::DeviceId device, bool input, float angle) {
  if (!device.valid() || !std::isfinite(angle)) return false;
  const float a = doc::patchPinQuantise(angle);
  SavedPlaces nudges = saved();
  doc::PatchNudge& n = nudges.at(device.value);
  bool& pinned = input ? n.inPinned : n.outPinned;
  float& at = input ? n.inAngle : n.outAngle;
  if (pinned && at == a) return false;
  pinned = true;
  at = a;
  ctx_.viewStateChanged();
  relayout();  // model + scene again (the lowering kept: view state is not the document)
  return true;
}

bool ProjectPatchView::unpinPort(doc::DeviceId device, bool input) {
  if (!portPinned(device, input)) return false;
  SavedPlaces nudges = saved();
  doc::PatchNudge& n = nudges.at(device.value);
  (input ? n.inPinned : n.outPinned) = false;
  (input ? n.inAngle : n.outAngle) = 0.0f;
  nudges.tidy(device.value);
  ctx_.viewStateChanged();
  relayout();
  return true;
}

bool ProjectPatchView::deleteCable(uint32_t edge) {
  if (edge >= patch_.edges.size()) return false;
  const Edge& e = patch_.edges[edge];
  if (!e.cable || !e.wire.valid() || doc::findWire(*ctx_.doc(), e.wire) == nullptr) return false;
  const doc::WireId one[1] = {e.wire};
  return apply(doc::ops::deleteWires(*ctx_.doc(), one), "Delete Cable");
}

// ---- menus ----------------------------------------------------------------------------------------------------------

ui::Menu* ProjectPatchView::openAudioInMenu(uint32_t node, Vec2 at) {
  if (node >= patch_.nodes.size() || patch_.nodes[node].kind != NodeKind::AudioIn || patch_.nodes[node].band >= patch_.bands.size())
    return nullptr;
  return ui::openContextMenu(*canvas_, at, audio_from::menu(ctx_, patch_.bands[patch_.nodes[node].band].track));
}

ui::Menu* ProjectPatchView::openBandMenu(uint32_t band, Vec2 at) {
  if (band >= patch_.bands.size()) return nullptr;
  const Band b = patch_.bands[band];
  std::vector<ui::MenuItem> items;
  std::vector<ui::MenuItem> add;
  if (ctx_.deviceLibrary() != nullptr)
    for (const doc::ModuleInfo& m : doc::moduleInfos()) {  // GU.11: the modules (group presets) onto the band's path
      if (m.instrument && b.kind != doc::TrackKind::Midi) continue;
      const doc::TrackId track = b.track;
      const std::string patch = std::string(doc::kModuleItemPrefix) + std::string(m.key);
      add.push_back(ui::MenuItem::item(std::string(m.name), [this, track, patch] { (void)addDevice(track, patch); }));
    }
  // TMM.10: the meta modules, as chain devices of the band, at its end (TMM.10-fix1: any type on any band; its chain
  // input takes the last device's signal; it replaces nothing).
  if (!add.empty()) {
    add.push_back(ui::MenuItem::sep());
    ui::MenuItem head = ui::MenuItem::item("Modules");
    head.enabled = false;
    add.push_back(std::move(head));
    for (const meta::Type* t : metaModuleTypes(true)) {
      const doc::TrackId track = b.track;
      const std::string patch = std::string(doc::kMetaDevicePrefix) + std::string(t->id);
      ui::MenuItem it = ui::MenuItem::item("   " + std::string(t->name), [this, track, patch] { (void)addDevice(track, patch); });
      it.enabled = doc::ops::metaDeviceKindAt(*ctx_.doc(), *t, track).ok();
      add.push_back(std::move(it));
    }
  }
  ui::MenuItem sub = ui::MenuItem::sub("Add Device", std::move(add));
  sub.enabled = !sub.submenu.empty();
  items.push_back(std::move(sub));
  // TX.patching (SPEC §15 2026-11-01 "free patching in the circuit"): a device placed in the band unconnected (out of
  // its series, under the chain): it plays only through the wires drawn to and from it.
  std::vector<ui::MenuItem> addFree = addFreeDeviceItems(b.track);
  ui::MenuItem freeSub = ui::MenuItem::sub("Add Free Device", std::move(addFree));
  freeSub.enabled = !freeSub.submenu.empty();
  items.push_back(std::move(freeSub));
  items.push_back(ui::MenuItem::sep());
  const doc::TrackId track = b.track;
  items.push_back(ui::MenuItem::item(wholeSong() ? "Zoom to Track" : "Zoom to Band", [this, track] { focusBand(track); }));
  items.push_back(ui::MenuItem::item("Zoom to Project", [this] { fitAll(); }, "F"));
  if (wholeSong()) {
    items.push_back(zoomOutItem());  // IS.5
  } else if (!embedded()) {  // CV.2
    if (!b.linked.empty())
      items.push_back(ui::MenuItem::item("Show " + b.linkedNames + " Too", [this, more = b.linked] {
        std::vector<doc::TrackId> all = shownTracks_;
        all.insert(all.end(), more.begin(), more.end());
        showTracks(std::move(all));
      }));
    if (!b.linked.empty()) items.back().info = "Shows the tracks this one is cabled with as well";
    ui::MenuItem every = ui::MenuItem::item("Show All Tracks", [this] { setAllTracks(!allTracks_); });
    every.checked = allTracks_;
    items.push_back(std::move(every));
  }
  // TL.1: a band's circuit folded to its title strip and its lane (all of them: the view reads as the arrangement).
  if (patch_.islands.empty()) {  // (an island has no strip to fold to, and no lane)
  items.push_back(ui::MenuItem::sep());
  items.push_back(ui::MenuItem::item(b.folded ? "Unfold Circuit" : "Fold Circuit", [this, track, f = b.folded] { setBandFolded(track, !f); }));
  items.push_back(ui::MenuItem::item("Fold All Circuits", [this] { setAllFolded(true); }));
  items.push_back(ui::MenuItem::item("Unfold All Circuits", [this] { setAllFolded(false); }));
  if (b.laneH != metrics::kLaneH)
    items.push_back(ui::MenuItem::item("Reset Lane Height", [this, track] { setLaneHeight(track, metrics::kLaneH); }));
  }
  // TL.2: the automation sub-lanes under the lane (the arrangement's lanes of the track: one state).
  if (!embedded() && b.laneH > 0.0f && arrangement() != nullptr) {
    const bool shown = subLanesShown(track);
    items.push_back(ui::MenuItem::item(shown ? "Hide Automation Lanes" : "Show Automation Lanes", [this, track, shown] { showSubLanes(track, !shown); }));
    items.push_back(ui::MenuItem::item("Add Automation Lane", [this, track] {
      ArrangementView* arr = arrangement();
      (void)laneEditReady();
      if (arr != nullptr && arr->automation().addLane(track)) subLanesChanged();
    }));
  }
  appendMixerSide(items, band);  // IS.16
  if (wholeSong() && b.kind != doc::TrackKind::Master) {  // IS.7b
    ui::MenuItem one = ui::MenuItem::item("Reset Track Layout", [this, track] { resetIsland(track); });
    const doc::ops::EditResult e = doc::ops::resetCircuitLayout(*ctx_.doc(), *layout_, track);
    one.enabled = e.ok() && !e->empty();
    items.push_back(std::move(one));
  }
  ui::MenuItem reset = ui::MenuItem::item("Reset Layout", [this] { resetLayout(); });
  reset.enabled = wholeSong() || !saved().empty();
  items.push_back(std::move(reset));
  ui::MenuItem tidy = ui::MenuItem::item(selectedCables().empty() ? "Tidy Cables" : "Tidy Selected Cables", [this] { (void)tidyCables(); });  // CB.1
  tidy.enabled = routedCables() != 0;
  items.push_back(std::move(tidy));
  items.push_back(ui::MenuItem::sep());
  ui::MenuItem cost = ui::MenuItem::item("Show CPU Cost", [this] { setShowCosts(!showCosts_); });
  cost.checked = showCosts_;
  cost.enabled = costSource_ != nullptr;
  items.push_back(std::move(cost));
  return ui::openContextMenu(*canvas_, at, std::move(items));
}

ui::Menu* ProjectPatchView::openNodeMenu(uint32_t node, Vec2 at) {
  if (node >= patch_.nodes.size()) return nullptr;
  const Node n = patch_.nodes[node];
  std::vector<ui::MenuItem> items;
  if (n.kind == NodeKind::Device) {
    const doc::DeviceId d = n.device;
    // TX.knob-curves: over a knob / slider of the block's face or panel, its curve first.
    const doc::Device* pdev = ctx_.doc() != nullptr ? ctx_.findDevice(d).device : nullptr;
    // MD.5: over a control (or its modulation ring): its Depth cables' items first, a submenu per cable.
    if (const doc::Binding c = controlAt(at); c.device.valid()) {
      appendControlDepthItems(items, ctx_, c.device, c.name);
      const size_t before = items.size();
      if (c.kind == doc::BindingKind::Control && c.meta.empty()) appendMidiLearnItems(items, ctx_, doc::ParamRef::device(c.device, c.name), c.name);  // MM.1
      if (items.size() != before) items.push_back(ui::MenuItem::sep());
    }
    if (pdev != nullptr && doc::isPluginDevice(*pdev)) {  // PB.7: a plugin param's strip entry (no knob curves: plugins have none)
      const circuit::CircuitCanvas::FaceParamHit fh = canvas_->faceParamAt(at);
      if (const std::optional<uint32_t> id = doc::pluginParamId(fh.param)) {
        const bool configured = std::find(pdev->configured.begin(), pdev->configured.end(), *id) != pdev->configured.end();
        ui::MenuItem it = ui::MenuItem::item(configured ? "Remove from Strip" : "Add to Strip", [this, d, id = *id, configured] {
          (void)ctx_.store().dispatch(doc::SetPluginParamConfigured{d, id, !configured});
        });
        items.push_back(std::move(it));
        items.push_back(ui::MenuItem::sep());
      }
    } else if (const circuit::CircuitCanvas::FaceParamHit fh = canvas_->faceParamAt(at); !fh.param.empty())
      if (std::optional<ui::MenuItem> curve = knobCurveMenu(ctx_, d, fh.param)) {
        items.push_back(std::move(*curve));
        items.push_back(ui::MenuItem::sep());
      }
    // BR17.K (model.h "Bus nodes"): a Send / Return node's bus — one item per return track (checked: its own), one undo
    // step (the setting and the name).
    if (pdev != nullptr && doc::isBusDevice(*pdev) && ctx_.doc() != nullptr) {
      const bool send = doc::isBusSendDevice(*pdev);
      const doc::TrackId now = doc::busOf(*pdev);
      std::vector<ui::MenuItem> buses;
      for (const doc::TrackPtr& r : ctx_.doc()->returns) {
        const doc::TrackId rid = r->id;
        const std::string name = std::string(send ? "Send " : "Return ") + r->name;
        ui::MenuItem it = ui::MenuItem::item(r->name, [this, d, rid, name] {
          doc::Batch b{"Set Bus", {}};
          b.commands.push_back(doc::SetDeviceSetting{d, std::string(doc::kBusSetting), static_cast<double>(rid.value)});
          b.commands.push_back(doc::RenameDevice{d, name});
          (void)ctx_.store().dispatch(b);
        });
        it.checked = rid == now;
        buses.push_back(std::move(it));
      }
      if (buses.empty()) {
        buses.push_back(ui::MenuItem::item("No return tracks"));
        buses.back().enabled = false;
      }
      items.push_back(ui::MenuItem::sub("Bus", std::move(buses)));
      items.push_back(ui::MenuItem::sep());
    }
    // MX.22b (Q?-MX.18b-a): a Math module's ready-made equations (the radial the equation box's right-click opens; the
    // round face's right-click is this menu), centred where the menu was asked for; a pick is one undo step.
    if (n.group && ctx_.doc() != nullptr)
      if (const std::optional<doc::MathInfo> mi = doc::mathInfo(*ctx_.doc(), d)) {
        items.push_back(ui::MenuItem::item("Equations\xE2\x80\xA6", [this, d, at, current = mi->equation] {
          const int32_t rd = tree() != nullptr ? tree()->uiScale().px(16.0f) : 16;
          const ui::IRect anchor{static_cast<int32_t>(std::lround(at.x)) - rd, static_cast<int32_t>(std::lround(at.y)) - rd, 2 * rd, 2 * rd};
          (void)panel::openMathEquationRadial(*canvas_, anchor, current, [this, d](std::string text) {
            (void)apply(doc::ops::setMathEquation(*ctx_.doc(), ctx_.store().ids(), d, text), "Set Equation");
          });
        }));
        items.push_back(ui::MenuItem::sep());
      }
    // TX.groups: Ctrl+G / Ctrl+Shift+G, and a group's capsule opened or closed.
    {
      std::vector<doc::DeviceId> sel = selectedDevices();
      if (std::find(sel.begin(), sel.end(), d) == sel.end()) sel.assign(1, d);
      // GU.2: groups nest — a group, or blocks inside a capsule, group too (the builder says why when it cannot).
      items.push_back(ui::MenuItem::item("Group", [this, sel] { (void)groupDevices(sel); }, "Ctrl+G"));
      const doc::DeviceId grp = n.group ? d : n.capsule != kNone ? patch_.nodes[n.capsule].device : doc::DeviceId{};
      if (grp.valid()) {
        items.push_back(ui::MenuItem::item("Ungroup", [this, grp] { (void)ungroup(grp); }, "Ctrl+Shift+G"));
        const bool open = groupOpen(grp);
        items.push_back(ui::MenuItem::item(open ? "Close Group" : "Open Group", [this, grp, open] {
          setGroupOpen(grp, !open);
        }));
      }
      // FD.9: a module with an N on a plain stereo cable (its cable is refused): Lanes before, Merge after, one step.
      if (const doc::Device* dev = ctx_.findDevice(d).device; dev != nullptr && dev->setting(doc::kLaneCountSetting) != nullptr)
        if (const doc::LaneCableEdges edges = doc::laneCableEdges(*ctx_.doc(), d); !edges.in.empty() || !edges.out.empty())
          items.push_back(ui::MenuItem::item("Wrap in Lanes / Merge", [this, d] {
            (void)apply(doc::ops::wrapInLanes(*ctx_.doc(), ctx_.store().ids(), d), "Wrap in Lanes / Merge");
          }));
      // SL.2: the kind of a lane module's cable (ops::setLaneStereo: the whole cable, one undo step) — on every module
      // with an N on a lane cable (Lanes, Merge, Unpack, Pack, Matrix, Spread; not the Reverb: its lanes are inside it),
      // so a cable without a Matrix can be switched, and the faces without room for the Stereo | Mono cells have it.
      if (const doc::Device* dev = ctx_.findDevice(d).device;
          dev != nullptr && dev->setting(doc::kLaneCountSetting) != nullptr && !doc::laneCableModules(*ctx_.doc(), d).empty()) {
        const bool stereo = doc::laneStereoOf(*dev);
        ui::MenuItem it = ui::MenuItem::item("Stereo Lanes", [this, d, stereo] {
          (void)apply(doc::ops::setLaneStereo(*ctx_.doc(), ctx_.store().ids(), d, !stereo), stereo ? "Mono Lanes" : "Stereo Lanes");
        });
        it.checked = stereo;
        items.push_back(std::move(it));
      }
      if (n.capsule != kNone) {  // GU.2: out into the group around its capsule (or out of every group)
        const doc::DeviceLoc l = ctx_.findDevice(patch_.nodes[n.capsule].device);
        const doc::DeviceId outer = l.device != nullptr ? l.device->group : doc::DeviceId{};
        items.push_back(ui::MenuItem::item("Take Out of Group", [this, d, outer] { (void)setDeviceGroup(d, outer); }));
      }
      // GU.2: copy / paste of blocks with the wires among them; a group saved as a group preset (the node menu spawns it).
      items.push_back(ui::MenuItem::item("Cut", [this, sel] {
        if (!copyBlocks(sel)) return;
        (void)apply(doc::ops::dissolveDevices(*ctx_.doc(), ctx_.store().ids(), ctx_.deviceLibrary(), sel), "Delete");
      }, "Ctrl+X"));
      items.push_back(ui::MenuItem::item("Copy", [this, sel] { (void)copyBlocks(sel); }, "Ctrl+C"));
      items.push_back(ui::MenuItem::item("Duplicate", [this] { (void)duplicateSelection(); }, "Ctrl+D"));  // DU.1
      items.push_back(ui::MenuItem::item("Rename", [this, d] { (void)renameBlock(d); }, "Ctrl+R"));  // SV.1b
      // SV.1b: the user library's entries, of a plain block or a rack. (A group of one's own has its own entry below.)
      // PS.1: what has a preset list gets that list's entries (further down).
      if (!presetItemOf(ctx_, d).empty() && !hasPresets(ctx_, d)) appendPresetItems(items, ctx_, d);
      if (n.group)
        items.push_back(ui::MenuItem::item("Save as Group Preset", [this, d] { (void)saveGroupPreset(d); }));
      // SM.12: a Sampler's slices as a note clip at the start marker (one undo step).
      if (doc::ops::samplerEngineOf(*ctx_.doc(), d).valid())
        items.push_back(ui::MenuItem::item("Slice to Notes", [this, d] {
          auto e = doc::ops::sliceToNotes(*ctx_.doc(), ctx_.store().ids(), d, ctx_.startMarker());
          if (!e) ctx_.setStatus(e.error().message);
          else if (Status s = ctx_.store().dispatch(e->command); !s) ctx_.setStatus(s.error().message);
        }));
      // GU.5: the group's panel window; a control of the block (or the block's controls) onto its group's panel.
      if (n.group && !embedded()) {
        ui::MenuItem win = ui::MenuItem::item("Panel Window", [this, d] { (void)togglePanelWindow(d); });
        win.checked = panelWindowOpen(d);
        items.push_back(std::move(win));
      }
      if (!embedded() && n.capsule != kNone) {
        const doc::Binding c = controlAt(at);
        std::vector<doc::Binding> bs = c.bound() ? std::vector<doc::Binding>{c} : controlsOf(d);
        ui::MenuItem send = ui::MenuItem::item(c.bound() ? "Send Control to Panel" : "Send Controls to Panel", [this, bs] {
          if (!bs.empty()) (void)sendToPanel(panelGroupFor(bs.front().device), bs);
        }, "P");
        send.enabled = !bs.empty();
        items.push_back(std::move(send));
      }
    }
    // VP.6: a plugin's editor — off, in its own window, or projected into this block.
    if (const doc::Device* pd = ctx_.findDevice(d).device; pd != nullptr && doc::isPluginDevice(*pd)) {
      items.push_back(pluginEditorMenu(ctx_, d));
      items.push_back(ui::MenuItem::item("Parameters\xE2\x80\xA6", [this, d, at] {  // SV.1b
        (void)openPluginParamPicker(*canvas_, {static_cast<int32_t>(std::lround(at.x)), static_cast<int32_t>(std::lround(at.y)), 1, 1}, ctx_, d,
                                    PluginParamList::Strip);
      }));
    }
    if (std::optional<ui::MenuItem> merge = mergeEqItem(ctx_, d, [this](const doc::ops::EditResult& e) { (void)apply(e, "Merge EQs"); })) items.push_back(std::move(*merge));  // VS.46
    // PS.1: its presets (a module, a plugin, an engine, a note device).
    if (std::vector<ui::MenuItem> presets = presetMenuItems(ctx_, *canvas_, at, d); !presets.empty()) {
      items.push_back(ui::MenuItem::sep());
      for (ui::MenuItem& m : presets) items.push_back(std::move(m));
      items.push_back(ui::MenuItem::sep());
    }
    // RD.1: a module's values back to a freshly placed one's (ops::resetModule: cables kept, one undo step). Absent on
    // a group no module definition holds (a user's own group), a rack's parts, a plugin and every non-group block.
    if (n.group && ctx_.doc() != nullptr && doc::ops::canResetModule(*ctx_.doc(), d))
      items.push_back(ui::MenuItem::item("Reset to Default", [this, d] {
        (void)apply(doc::ops::resetModule(*ctx_.doc(), ctx_.store().ids(), d), "Reset to Default");
      }));
    // MX.19: the block's running state (and everything inside it) back to a fresh compile's: no undo step.
    items.push_back(ui::MenuItem::item("Reset State", [this, d] {
      if (!ctx_.transport().resetDeviceState(d.value)) ctx_.setStatus("Reset State: nothing plays this block now.");
    }));
    {  // VS.45: the bands of the selected EQs folded away, or shown.
      std::vector<doc::DeviceId> blocks = selectedDevices();
      if (std::find(blocks.begin(), blocks.end(), d) == blocks.end()) blocks.assign(1, d);
      if (std::optional<ui::MenuItem> strip = foldItemsItem(ctx_, blocks, [this](const doc::ops::EditResult& e) { (void)apply(e, "Fold"); }))
        items.push_back(std::move(*strip));
    }
    // BR21.D: Delete heals the path through the block (Dissolve's old job); Delete and Unwire leaves its neighbours apart.
    items.push_back(ui::MenuItem::item("Delete", [this, d] { (void)dissolve(d); }, "Delete"));
    items.push_back(ui::MenuItem::item("Delete and Unwire", [this, d] {
      const doc::DeviceId one[1] = {d};
      (void)apply(doc::ops::deleteDevices(*ctx_.doc(), one), "Delete Device");
    }, "Ctrl+Delete"));
    items.push_back(ui::MenuItem::item(n.active ? "Deactivate" : "Activate", [this, d] {
      const doc::DeviceId one[1] = {d};
      (void)toggleDevicesActive(one);
    }, "0"));
    appendChainItems(items, node);  // SV.2: a rack's chain: Chain On, Solo Chain
    // TX.all-free: off the main path (its neighbours joined; it keeps its other cables).
    if (!n.offPath)
      items.push_back(ui::MenuItem::item("Take Off Path", [this, d] {
        const doc::DeviceId one[1] = {d};
        (void)takeOffPath(one);
      }));
    // T5.x-one-circuit: its band opened here, framed on this device (racks too).
    const doc::TrackId bandTrackId = patch_.bands[n.band].track;
    ui::MenuItem circuit = ui::MenuItem::item("Open in Circuit View", [this, d, bandTrackId] { (void)openCircuit(bandTrackId, d); });
    items.push_back(std::move(circuit));
    const doc::PatchNudge* own = saved().find(d.value);
    const bool kept = patch_.nudged || n.capsule != kNone;  // IS.5: the layout has the place of a track's own blocks
    ui::MenuItem reset = ui::MenuItem::item("Reset Position", [this, d] {
      if (!saved().home(d.value)) return;  // TX.resize: its size stays
      ctx_.viewStateChanged();
      stale_ = true;
      sync();
    });
    reset.enabled = own != nullptr && (own->dx != 0.0f || own->dy != 0.0f || own->placeIn != 0);
    if (kept) items.push_back(std::move(reset));
    // TX.resize: S-drag scales a block; this (or S + double-click) gives it its own size again.
    ui::MenuItem size = ui::MenuItem::item("Reset Size", [this, d] { (void)setBlockScale(d, 1.0f); });
    size.enabled = !n.expanded && blockScale(d) != 1.0f;
    items.push_back(std::move(size));
  } else if (n.kind == NodeKind::Mixer) {
    const doc::TrackId t = patch_.bands[n.band].track;
    items.push_back(ui::MenuItem::sub("Pan Law", panLawItems(t)));  // TX.pan-laws
    items.push_back(ui::MenuItem::item(mixerExpanded(t) ? "Collapse Mixer" : "Expand Mixer", [this, t] { setMixerExpanded(t, !mixerExpanded(t)); }));
    // TX.mixer-look: a placed mixer back where the layout puts it (the band's top right).
    if (patch_.nudged) {  // (IS.5: else the layout has its place)
      ui::MenuItem home = ui::MenuItem::item("Mixer to Top Right", [this, t] { (void)unplaceMixer(t); });
      home.enabled = mixerPlaced(t);
      items.push_back(std::move(home));
    }
    // Output ▸: the master, the groups (not the track itself or its members), Sends Only.
    std::vector<ui::MenuItem> outs;
    outs.push_back(ui::MenuItem::item("Master", [this, t] {
      if (const ProjectPatch& pp = patch_; pp.master != kNone) (void)routeTo(t, pp.bands[pp.master].track);
    }));
    const uint32_t self = n.band;
    for (uint32_t i = 0; i < patch_.bands.size(); ++i) {
      const Band& g = patch_.bands[i];
      if (g.kind != doc::TrackKind::Group || i == self) continue;
      if (patch_.bands[self].kind == doc::TrackKind::Group && i > self && i <= patch_.bands[self].lastMember) continue;
      const doc::TrackId gt = g.track;
      outs.push_back(ui::MenuItem::item(g.name, [this, t, gt] { (void)routeTo(t, gt); }));
    }
    outs.push_back(ui::MenuItem::item("Sends Only", [this, t] {
      (void)dispatch(doc::Batch{"Route Output", {doc::SetTrackOutput{t, doc::Output{doc::OutputKind::None, {}}}}}, "Route");
    }));
    if (patch_.bands[self].kind != doc::TrackKind::Master) items.push_back(ui::MenuItem::sub("Output", std::move(outs)));
    appendMixerSide(items, n.band);  // IS.16
  } else if (n.kind == NodeKind::Tuning && n.band < patch_.bands.size()) {
    // BR.tuning-block: open / close it in place, then the track's tuning chip menu (choose a tuning, New Tuning, the
    // full MOS wheel, …).
    const doc::TrackId t = patch_.bands[n.band].track;
    const bool open = tuningOpen(t), wheel = tuningWheel(t);
    items.push_back(ui::MenuItem::item(open ? "Close Tuning" : "Open Tuning", [this, t, open] { setTuningOpen(t, !open); }));
    items.push_back(ui::MenuItem::item(wheel ? "Circle Only" : "Open Wheel Here", [this, t, wheel] { setTuningWheel(t, !wheel); }));
    items.push_back(ui::MenuItem::sep());
    for (ui::MenuItem& it : tuningMenuItems(*canvas_, ctx_, TuningTarget::forTrack(t))) items.push_back(std::move(it));
  } else if (n.kind == NodeKind::Groove && n.band < patch_.bands.size()) {
    // GL.2: open / close it in place; GL.5: copy / paste the groove, then the track's groove chip menu.
    const doc::TrackId t = patch_.bands[n.band].track;
    const bool open = grooveOpen(t);
    items.push_back(ui::MenuItem::item(open ? "Close Groove" : "Open Groove", [this, t, open] { setGrooveOpen(t, !open); }));
    items.push_back(ui::MenuItem::sep());
    items.push_back(ui::MenuItem::item("Copy Groove", [this, t] { (void)copyGroove(t); }, "Ctrl+C"));
    ui::MenuItem link = ui::MenuItem::item("Paste Groove (Linked)", [this, t] { (void)pasteGroove(t, false); }, "Ctrl+V");
    ui::MenuItem copy = ui::MenuItem::item("Paste Groove as a Copy", [this, t] { (void)pasteGroove(t, true); }, "Ctrl+Shift+V");
    link.enabled = copy.enabled = ctx_.doc() && ctx_.grooveClipboard() != nullptr;
    items.push_back(std::move(link));
    items.push_back(std::move(copy));
    items.push_back(ui::MenuItem::sep());
    for (ui::MenuItem& it : groove::grooveMenuItems(ctx_, {t})) items.push_back(std::move(it));
  } else {
    return openBandMenu(n.band, at);
  }
  return ui::openContextMenu(*canvas_, at, std::move(items));
}

ui::Menu* ProjectPatchView::openWireMenu(uint32_t edge, Vec2 at) {
  if (edge >= patch_.edges.size()) return nullptr;
  const Edge& e = patch_.edges[edge];
  const char* label = nullptr;
  switch (e.kind) {
    case EdgeKind::Modulation: label = "Delete Wire"; break;
    case EdgeKind::Send: label = e.silent ? nullptr : "Send to -inf"; break;
    case EdgeKind::Route: label = "Sends Only"; break;
    default: break;
  }
  // CB.1: an orthogonal cable's route (every signal cable, also a chain link or a notes cable, which have no other entry).
  auto routeItems = [&](std::vector<ui::MenuItem>& items) {
    if (!e.ortho || !e.routable) return;
    if (!items.empty()) items.push_back(ui::MenuItem::sep());
    ui::MenuItem reset = ui::MenuItem::item("Automatic Route", [this, wire = e.wire] {
      doc::SetWireRoute cmd;
      cmd.wires.push_back({wire, {}});
      tapOnly_ = true;
      (void)dispatch(std::move(cmd), "Reset Cable Route");
      tapOnly_ = false;
    });
    reset.enabled = !e.route.automatic();
    items.push_back(std::move(reset));
    ui::MenuItem tidy = ui::MenuItem::item(selectedCables().empty() ? "Tidy Cables" : "Tidy Selected Cables", [this] { (void)tidyCables(); });
    tidy.enabled = routedCables() != 0;
    items.push_back(std::move(tidy));
  };
  if (label == nullptr) {
    std::vector<ui::MenuItem> items;
    routeItems(items);
    return items.empty() ? nullptr : ui::openContextMenu(*canvas_, at, std::move(items));
  }
  std::vector<ui::MenuItem> items;
  const Band from = patch_.bands[patch_.nodes[e.from].band];
  const Band to = patch_.bands[patch_.nodes[e.to].band];
  const EdgeKind kind = e.kind;
  const doc::WireId wire = e.wire;
  items.push_back(ui::MenuItem::item(label, [this, kind, wire, from, to] {
    switch (kind) {
      case EdgeKind::Modulation: {
        const doc::WireId one[1] = {wire};
        (void)apply(doc::ops::deleteWires(*ctx_.doc(), one), "Delete Wire");
        break;
      }
      case EdgeKind::Send: (void)dispatch(doc::Batch{"Send Off", {doc::SetSendLevel{from.track, to.track, doc::kMinVolumeDb}}}, "Send"); break;
      case EdgeKind::Route:
        (void)dispatch(doc::Batch{"Route Output", {doc::SetTrackOutput{from.track, doc::Output{doc::OutputKind::None, {}}}}}, "Route");
        break;
      default: break;
    }
  }, "Delete"));
  if (kind == EdgeKind::Modulation) appendDepthItems(items, ctx_, wire);  // MD.1: Unipolar / Bipolar / Raw / Invert / Reset
  routeItems(items);
  return ui::openContextMenu(*canvas_, at, std::move(items));
}

ui::Menu* ProjectPatchView::openParamMenu(doc::DeviceId from, const std::string& port, uint32_t toNode, Vec2 at,
                                          doc::TrackId notes) {
  if (toNode >= patch_.nodes.size() || patch_.nodes[toNode].kind != NodeKind::Device) return nullptr;
  const Node& n = patch_.nodes[toNode];
  const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
  const doc::Project& p = *ctx_.doc();
  const doc::DeviceLoc loc = doc::findDevice(p, n.device);
  const doc::DeviceInfo* info = lib != nullptr && loc.device != nullptr ? lib->infoOf(*loc.device) : nullptr;
  if (info == nullptr) {
    ctx_.setStatus("Wire: no parameters known for " + n.title);
    return nullptr;
  }
  std::vector<ui::MenuItem> items;
  const doc::DeviceId to = n.device;
  for (const doc::DeviceParamInfo& prm : info->params) {
    if (prm.kind == graph::Kind::Bool) continue;  // bool params are not modulation targets (T4.7)
    const std::string name = prm.name;
    items.push_back(ui::MenuItem::item(prm.label.empty() ? prm.name : prm.label, [this, from, port, to, name, notes] {
      (void)(notes.valid() ? connectNotes(notes, port, to, name) : connect(from, port, to, name));  // TMM.10-fix2
    }));
  }
  // TX.patching: its inputs too (an audio input: the signal adds to the chain's; a meta module's frequency or phase
  // modulation input). A meta device's are its type's real inputs (the expansion has an `in` for one only once wired).
  std::vector<std::pair<std::string, std::string>> inputs;  // (name, label)
  if (n.face != nullptr || n.meta) {
    if (const meta::Type* t = meta::findType(doc::metaDeviceType(*loc.device)))
      for (const meta::InputSpec& in : t->inputs)
        if (in.kind == graph::Kind::Real) inputs.emplace_back(std::string(in.name), in.label.empty() ? std::string(in.name) : std::string(in.label));
  } else {
    for (const Port& q : n.inputs)
      if (!q.param && q.name != "notes") inputs.emplace_back(q.name, q.label.empty() ? std::string("Audio In") : q.label);
  }
  if (!inputs.empty() && !items.empty()) items.push_back(ui::MenuItem::sep());
  for (const auto& [name, label] : inputs)
    items.push_back(ui::MenuItem::item("Input: " + label, [this, from, port, to, name, notes] {
      (void)(notes.valid() ? connectNotes(notes, port, to, name) : connect(from, port, to, name));
    }));
  if (items.empty()) return nullptr;
  return ui::openContextMenu(*canvas_, at, std::move(items));
}

// ---- readouts -------------------------------------------------------------------------------------------------------

void ProjectPatchView::setMeterSource(MeterSource* source) { meters_ = source; }

void ProjectPatchView::updateReadout(uint32_t edge) {
  if (edge == readout_.edge) return;
  readout_ = {};
  readout_.edge = edge;
  if (readoutTimer_) {
    cancelTimer(readoutTimer_);
    readoutTimer_ = 0;
  }
  if (edge == kNone || edge >= patch_.edges.size()) {
    canvas_->markDirty();
    return;
  }
  pollReadout();
}

void ProjectPatchView::onTimer(uint32_t id) {
  if (autoFollow_.fired(id)) {  // TL.6
    applyAutomation();
    return;
  }
  if (id == playheadTimer_) {
    playheadTimer_ = 0;
    readPlayhead();
    return;
  }
  if (id == costTimer_) {
    costTimer_ = 0;
    pollCosts();
    return;
  }
  if (id != readoutTimer_) return;
  readoutTimer_ = 0;
  pollReadout();
}

// ---- cost labels ----------------------------------------------------------------------------------------------------

void ProjectPatchView::setCostSource(DeviceCostSource* source) {
  if (source == costSource_) return;
  if (costSource_ != nullptr && showCosts_) costSource_->setCostMetering(false);
  costSource_ = source;
  if (costSource_ != nullptr && showCosts_ && shown()) {
    costSource_->setCostMetering(true);
    pollCosts();
  }
}

void ProjectPatchView::setShowCosts(bool on) {
  if (on == showCosts_) return;
  showCosts_ = on;
  if (costSource_ != nullptr) costSource_->setCostMetering(on && shown());
  if (!on) {
    if (costTimer_) cancelTimer(costTimer_);
    costTimer_ = 0;
    costs_.clear();
    canvas_->markDirty();
    return;
  }
  pollCosts();
}

void ProjectPatchView::pollCosts() {
  if (!showCosts_ || costSource_ == nullptr || !shown()) return;
  std::vector<doc::DeviceId> ids;
  std::vector<uint32_t> nodes;
  for (uint32_t n = 0; n < patch_.nodes.size(); ++n)
    if (patch_.nodes[n].kind == NodeKind::Device) {
      ids.push_back(patch_.nodes[n].device);
      nodes.push_back(n);
    }
  std::vector<float> ns(ids.size(), -1.0f);
  costSource_->readDeviceCosts(ids, ns);
  std::vector<float> next(patch_.nodes.size(), -1.0f);
  bool changed = costs_.size() != next.size();
  for (size_t i = 0; i < nodes.size(); ++i) {
    const float prev = nodes[i] < costs_.size() ? costs_[nodes[i]] : -1.0f;
    // Smoothed like the circuit editor's labels (a reading every 250 ms jitters).
    next[nodes[i]] = ns[i] < 0.0f ? -1.0f : (prev < 0.0f ? ns[i] : prev + 0.35f * (ns[i] - prev));
    changed = changed || std::fabs(next[nodes[i]] - prev) > 0.05f * std::max(1.0f, prev);
  }
  costs_ = std::move(next);
  if (changed) canvas_->markDirty();
  if (costSource_->costLive()) costTimer_ = requestTimer(kCostPollSeconds);
}


void ProjectPatchView::pollReadout() {
  const uint32_t edge = readout_.edge;
  if (edge == kNone || edge >= patch_.edges.size()) return;
  const bool first = readout_.title.empty() && readout_.value.empty();  // (a wire just hovered: updateReadout)
  readoutBefore_.assign(readout_.title).append(1, '\n').append(readout_.value);
  const Edge& e = patch_.edges[edge];
  const Band& from = patch_.bands[patch_.nodes[e.from].band];
  const Band& to = patch_.bands[patch_.nodes[e.to].band];
  const doc::Project& p = *ctx_.doc();
  bool live = false;
  auto level = [&](doc::TrackId t) -> std::string {
    if (meters_ == nullptr) return "no meter";
    const doc::TrackId ids[1] = {t};
    ui::MeterLevels lv[1];
    meters_->read(ids, lv);
    live = meters_->live();
    const float peak = std::max(lv[0].peakDb[0], lv[0].channels > 1 ? lv[0].peakDb[1] : -200.0f);
    if (!(peak > -120.0f)) return "silent";
    char buf[48];
    std::snprintf(buf, sizeof buf, "peak %.1f dB", static_cast<double>(peak));
    return buf;
  };
  switch (e.kind) {
    case EdgeKind::Notes:
      readout_.title = from.name + " notes";
      readout_.value = "per voice, into the instrument";
      break;
    case EdgeKind::Chain:
      readout_.title = from.name + ": " + patch_.nodes[e.from].title + " \xE2\x86\x92 " + patch_.nodes[e.to].title;
      readout_.value = "audio";
      if (e.lanes != 0) readout_.value += ", " + std::to_string(e.lanes) + (e.lanesStereo ? " stereo lanes" : " lanes");  // FD.2, SL.2
      if (const std::string* err = e.typeError ? ctx_.wireError(e.wire) : nullptr)  // (a cut link: the compiler's reason)
        readout_.value += ", not played: " + *err;
      break;
    case EdgeKind::Route:
      readout_.title = from.name + " \xE2\x86\x92 " + to.name;
      readout_.value = level(from.track);
      break;
    case EdgeKind::Send: {
      float db = doc::kMinVolumeDb;
      if (const doc::Track* t = doc::findTrackPtr(p, from.track))
        for (const doc::Send& s : t->mixer.sends)
          if (s.target == to.track) db = s.levelDb;
      readout_.title = "Send " + from.name + " \xE2\x86\x92 " + to.name + (e.pre ? " (pre)" : " (post)");
      readout_.value = "send " + formatVolume(db) + " dB" + (e.delayed ? ", 1-sample delay" : "") + " \xC2\xB7 track " + level(from.track);
      break;
    }
    case EdgeKind::Modulation: {
      const doc::Wire* w = doc::findWire(p, e.wire);
      const Node& tn = patch_.nodes[e.to];
      const doc::NoteOutput* no = w != nullptr && w->fromNoteSource() ? doc::findNoteOutput(w->port) : nullptr;
      // TMM.10-fix2: a note output reads as "<track> notes: Hz → …" (the note source has no device name).
      const std::string source = no != nullptr ? from.name + " notes: " + std::string(no->label)
                                               : patch_.nodes[e.from].title + "." + patch_.nodes[e.from].outputs[e.fromPort].name;
      const std::string& toLabel = tn.inputs[e.toPort].label.empty() ? tn.inputs[e.toPort].name : tn.inputs[e.toPort].label;
      readout_.title = source + " \xE2\x86\x92 " + tn.title + "." + toLabel;
      char buf[96];
      // MD.1: a Depth cable reads its depth and polarity; a Raw one how it adds (GU.1: in position before a curved
      // control's curve, or in the curve's units on a linear one: dB for a dB gain).
      enum class Adds : uint8_t { Depth, KnobTravel, Units, Db, Input } adds = Adds::Depth;
      if (w != nullptr && w->raw()) {
        adds = Adds::Input;
        const doc::DeviceLoc tl = doc::findDevice(p, w->to);
        const doc::DeviceLibrary* devlib = ctx_.deviceLibrary();
        const graph::Patch* callee =
            tl.device != nullptr && devlib != nullptr ? devlib->patchOf(*tl.device) : nullptr;
        if (const graph::ParamDecl* decl = callee != nullptr ? doc::findParamDecl(*callee, w->param) : nullptr) {
          const dsp::Curve c = doc::controlCurve(*tl.device, w->param, *decl);
          adds = !doc::addsInUnits(c) ? Adds::KnobTravel : c.output == dsp::CurveOutput::DbToGain ? Adds::Db : Adds::Units;
        }
      }
      switch (adds) {
        case Adds::Depth:
          if (w != nullptr && doc::depthInUnits(p, *w))  // MX.5: a number curve's depth is in its units
            std::snprintf(buf, sizeof buf, "depth %+.3g units %s", w->amount, w->bipolar ? "bipolar" : "unipolar");
          else
            std::snprintf(buf, sizeof buf, "depth %+.0f %% %s", w != nullptr ? w->amount * 100.0 : 0.0,
                          w != nullptr && w->bipolar ? "bipolar" : "unipolar");
          break;
        case Adds::KnobTravel: std::snprintf(buf, sizeof buf, "raw: adds in knob position (1 = the whole range)"); break;
        case Adds::Units: std::snprintf(buf, sizeof buf, "raw: adds in the knob's units"); break;
        case Adds::Db: std::snprintf(buf, sizeof buf, "raw: adds in dB"); break;
        case Adds::Input: std::snprintf(buf, sizeof buf, "adds to the input"); break;
      }
      readout_.value = buf;
      if (no != nullptr) {
        static constexpr const char* kReducers[] = {"sum", "last", "highest", "lowest", "loudest"};
        readout_.value += std::string(" \xC2\xB7 per voice (into a global param: ") + kReducers[static_cast<size_t>(w->reducer)] + ")";
      }
      if (e.lanes != 0) readout_.value += ", " + std::to_string(e.lanes) + (e.lanesStereo ? " stereo lanes" : " lanes");  // FD.2, SL.2
      if (e.delayed) readout_.value += ", z\xE2\x81\xBB\xC2\xB9";
      if (e.frozen)  // VS.53
        readout_.value += ", frozen: the track's render plays";
      else if (e.notesRefused)  // BR20.A
        readout_.value += ", carries nothing: " + std::string(doc::kNotesRefusal);
      else if (e.status == doc::WireStatus::Inactive)
        readout_.value += ", inactive";
      if (const std::string* err = e.typeError ? ctx_.wireError(e.wire) : nullptr)  // WI.2: the compiler's message
        readout_.value += ", not played: " + *err;
      else if (e.status == doc::WireStatus::Refused)
        readout_.value += ", refused (a loop the engine cannot run)";
      if (ModulationSource* src = ctx_.modulationSource(); src != nullptr && w != nullptr) {
        const ModTarget t[1] = {{w->to, w->param}};
        ModSweep s[1];
        src->readModulation(t, s);
        live = src->modulationLive();
        if (s[0].known && adds == Adds::Db) {  // TX.knob-curves: the tap is in nepers
          constexpr double kDbPerNeper = 20.0 / std::numbers::ln10;
          std::snprintf(buf, sizeof buf, " \xC2\xB7 moved +%.3g / -%.3g dB", static_cast<double>(s[0].up) * kDbPerNeper,
                        static_cast<double>(s[0].down) * kDbPerNeper);
          readout_.value += buf;
        } else if (s[0].known && (adds == Adds::Units || adds == Adds::Input)) {
          // a Raw wire's tap is in the param's units
          std::snprintf(buf, sizeof buf, " \xC2\xB7 moved +%.4g / -%.4g", static_cast<double>(s[0].up), static_cast<double>(s[0].down));
          readout_.value += buf;
        } else if (s[0].known) {
          std::snprintf(buf, sizeof buf, " \xC2\xB7 swept +%.0f %% / -%.0f %%", static_cast<double>(s[0].up) * 100.0,
                        static_cast<double>(s[0].down) * 100.0);
          readout_.value += buf;
        }
      }
      break;
    }
  }
  // BR.U: the canvas repainted whole at every poll (30 a second while a wire with a live meter was hovered), the text
  // changed or not: now the readout's box, when its text changed.
  if (first) {
    canvas_->markDirty();
  } else if (readoutBefore_.size() != readout_.title.size() + 1 + readout_.value.size() ||
             readoutBefore_.compare(0, readout_.title.size(), readout_.title) != 0 ||
             readoutBefore_.compare(readout_.title.size() + 1, std::string::npos, readout_.value) != 0) {
    canvas_->damageReadout();
  }
  if (live) readoutTimer_ = requestReadoutTimer();
}

}  // namespace pq::views::project_patch

// ---- install --------------------------------------------------------------------------------------------------------

namespace pq::views {

project_patch::ProjectPatchView& installProjectPatch(Shell& shell) {
  ViewContext& ctx = shell.context();
  auto& view = shell.slot(ShellSlot::Patch).add<project_patch::ProjectPatchView>(ctx);
  MixerView* mixer = findMixer(shell);
  view.showSongsAround();  // SS.1
  if (const std::optional<doc::CircuitLayout> l = ctx.viewPrefs().circuitLayout) view.followLayout(l);  // IS.5
  view.hideOthers = [mixer] {
    if (mixer != nullptr && mixer->shown()) mixer->setShown(false);
  };
  ctx.setViewAction("view.togglePatch", [&view, &shell] {
    if (InlineCircuits* in = inlineCircuits(shell); in != nullptr && in->active()) in->toggle();  // CI.1
    else view.toggle();
  });
  // T5.x-one-circuit: every "Open in Circuit View" opens this view on the device's band; Ctrl+Alt+C on the selected track.
  ctx.setCircuitOpener([&view, &shell](doc::TrackId track, doc::DeviceId device) {
    if (InlineCircuits* in = inlineCircuits(shell); in != nullptr && in->active()) return in->open(track, device);  // CI.1
    return view.openCircuit(track, device);
  });
  ctx.setViewAction("view.trackCircuit", [&ctx, &view, &shell] {
    const InlineCircuits* in = inlineCircuits(shell);
    if (!ctx.selectedTrack().valid() && view.wholeSong() && (in == nullptr || !in->active())) return view.setShown(true);  // IS.5: none: all of the song
    (void)ctx.openProjectCircuit(ctx.selectedTrack());
  });
  // A clip opened from a band lane: its editor takes the keyboard (as a double-click in the arrangement does).
  view.onOpenClip = [&shell](const doc::ClipRef& ref) {
    if (shell.context().openFloatingClip(ref, true)) return;  // PR.1: Floating: its window takes the keyboard
    const doc::ClipSlot* slot = nullptr;
    if (const doc::Track* t = doc::findTrackPtr(*shell.context().doc(), ref.track))
      for (const doc::ClipSlot& c : t->clips)
        if (c.id == ref.clip) slot = &c;
    shell.tree().layoutNow();
    if (ui::Widget* w = shell.slot(ShellSlot::ClipDetail).find(slot != nullptr && slot->isAudio() ? "audio-clip-view" : "clip-view/notes"))
      shell.tree().setFocus(w);
  };
  if (mixer != nullptr)  // the mixer view takes the track area from the patch view too (SV.1: none while it is shelved)
    ctx.setViewAction("view.toggleMixer", [&view, mixer] {
      if (view.shown() && !view.floating()) view.setShown(false, false);  // (CW.1: a floating circuit stays)
      mixer->toggle();
    });
  installCircuitWindows(shell, view);  // CW.1
  installInlineCircuits(shell, view);  // CI.1
  return view;
}

project_patch::ProjectPatchView* findProjectPatch(const Shell& shell) noexcept {
  if (auto* v = dynamic_cast<project_patch::ProjectPatchView*>(shell.slot(ShellSlot::Patch).find("project-patch"))) return v;
  CircuitWindows* w = circuitWindows(shell);  // CW.1: in its floating window
  return w != nullptr ? &w->view() : nullptr;
}

}  // namespace pq::views
