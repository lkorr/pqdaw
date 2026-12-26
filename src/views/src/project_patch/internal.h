#pragma once

// The project patch view's private helpers shared by canvas.cpp, view.cpp and lane_window.cpp (T5.x-one-circuit).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "../arrangement/edit_surface.h"
#include "pq/core/time.h"
#include "pq/document/change_set.h"
#include "pq/document/commands.h"
#include "pq/document/edit_core.h"
#include "pq/ui/widget.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::ui {
class TextEdit;
}
namespace pq::views {
class MosChart;
namespace panel {
class PanelTarget;
}
class MosCircle;
}

namespace pq::views::groove {
class GrooveCircle;
}

namespace pq::views::project_patch {

// Builders applied in turn to a scratch snapshot (each reads what the previous made), kept as the steps of one Batch
// (the node menu's placements, SM.8's sample drops).
class Composer {
public:
  Composer(doc::Snapshot s, doc::IdSource& ids) : snap_(std::move(s)), ids_(ids) {}
  const doc::Project& doc() const noexcept { return *snap_; }
  doc::IdSource& ids() noexcept { return ids_; }
  std::vector<doc::Command> steps;
  std::string why;
  bool add(const doc::ops::EditResult& e) {
    if (!e) {
      why = e.error().message;
      return false;
    }
    if (e->empty()) return true;
    return add(e->command);
  }
  bool add(const doc::Command& c) {
    doc::ChangeSet cs;
    auto next = doc::apply(snap_, c, cs);
    if (!next) {
      why = next.error().message;
      return false;
    }
    snap_ = std::move(*next);
    steps.push_back(c);
    return true;
  }

private:
  doc::Snapshot snap_;
  doc::IdSource& ids_;
};

// Several dispatches as one undo step (a store gesture, unless one runs already): what is not committed is taken back. A
// plugin added and then wired (PB.3), blocks pasted and then put into the path (CD.1).
class StoreGesture {
public:
  StoreGesture(doc::DocumentStore& s, const std::string& label) : store_(s), own_(!s.inGesture() && s.beginGesture(label).ok()) {}
  ~StoreGesture() {
    if (own_) (void)store_.cancelGesture();
  }
  void commit() {
    if (own_) (void)store_.commitGesture();
    own_ = false;
  }
  StoreGesture(const StoreGesture&) = delete;
  StoreGesture& operator=(const StoreGesture&) = delete;

private:
  doc::DocumentStore& store_;
  bool own_ = false;
};

inline ui::Rect snapRect(ui::Rect r) noexcept { return {std::round(r.x0), std::round(r.y0), std::round(r.x1), std::round(r.y1)}; }

inline ui::IRect toIRect(const ui::Rect& r) noexcept {
  const auto x0 = static_cast<int32_t>(std::floor(r.x0)), y0 = static_cast<int32_t>(std::floor(r.y0));
  return {x0, y0, static_cast<int32_t>(std::ceil(r.x1)) - x0, static_cast<int32_t>(std::ceil(r.y1)) - y0};
}

inline bool shownNode(const Node& n) noexcept { return n.kind != NodeKind::Lane && !n.folded && !n.rootHost; }  // (MX.18: a rooted model's root module)
inline bool overlaps(const ui::Rect& r, const ui::IRect& clip) noexcept {
  return r.x1 >= static_cast<float>(clip.x) && r.x0 <= static_cast<float>(clip.right()) && r.y1 >= static_cast<float>(clip.y) &&
         r.y0 <= static_cast<float>(clip.bottom());
}

// TL.1: band `b`'s lane body (TL.4: its clip row, under its ruler) in device px, snapped (dy: world units it is drawn
// shifted by: a drag growing a band above it): painting, hit tests and the playhead's damage agree on it.
inline ui::Rect laneBodyDevice(const ProjectCanvas& c, const ProjectPatch& pp, const Band& b, float dy = 0.0f) {
  const LaneRect r = laneBody(pp, b);
  return snapRect(c.deviceRect(r.x0, r.y0 + dy, r.x1 - r.x0, r.y1 - r.y0));
}
// TL.4: the whole lane (its ruler and clip row) and its ruler alone, as laneBodyDevice.
inline ui::Rect laneStripDevice(const ProjectCanvas& c, const ProjectPatch& pp, const Band& b, float dy = 0.0f) {
  const LaneRect r = laneStrip(pp, b);
  return snapRect(c.deviceRect(r.x0, r.y0 + dy, r.x1 - r.x0, r.y1 - r.y0));
}
inline ui::Rect laneRulerDevice(const ProjectCanvas& c, const ProjectPatch& pp, const Band& b, float dy = 0.0f) {
  const LaneRect r = laneRuler(pp, b);
  return snapRect(c.deviceRect(r.x0, r.y0 + dy, r.x1 - r.x0, r.y1 - r.y0));
}

// TL.2: band `b`'s lane and its automation sub-lanes under it, one device rect (snapped as laneBodyDevice).
inline ui::Rect laneAreaDevice(const ProjectCanvas& c, const ProjectPatch& pp, const Band& b, float dy = 0.0f) {
  const LaneRect r = laneStrip(pp, b);
  return snapRect(c.deviceRect(r.x0, r.y0 + dy, r.x1 - r.x0, r.y1 - r.y0 + b.subH));
}

// The playhead's column (device px, the line's left edge) in a lane showing [start, start + span).
inline float lanePlayheadX(const ui::Rect& body, double t, double start, double span) noexcept {
  const double u = (t - start) / (span > 0.0 ? span : 1.0);
  return std::floor(body.x0 + static_cast<float>(u * static_cast<double>(body.x1 - body.x0)));
}

// TL.1: every visible band lane of the view (lane_window.cpp): the lane's grid, clips with their names, MIDI notes (the
// arrangement's clip previews) and audio waveforms (the overview cache), the playhead; group / return / master lanes
// are empty strips (their automation: TL.2 sub-lanes under every lane, drawn here, their envelopes by the arrangement). Called from paintUnderlay with each band (under the blocks and cables).
// TX.lane-edit: with the arrangement next to the view, the clips are drawn by the arrangement's painters (selection
// outline, hover, audio handles, drag previews of a gesture in a lane), with the arrangement's time selection over the
// selected tracks' lanes and, in automation mode, their chosen envelopes.
void paintLanes(ui::PaintContext& ctx, const ProjectCanvas& canvas, ProjectPatchView& view);
// TL.1: the time ruler over the lanes — the arrangement's Ruler on the lanes' axis, a child of the canvas (lane_edit.cpp).
ui::Widget& addLaneRuler(ProjectCanvas& canvas, ProjectPatchView& view);
// TL.4: the compact one (hidden: drawn into each lane's ruler strip and handed the presses there) and its use.
ui::Widget& addCompactLaneRuler(ProjectCanvas& canvas, ProjectPatchView& view);
void paintLaneRuler(ui::Widget& ruler, ui::PaintContext& ctx, const ui::IRect& strip, uint32_t band);  // (IS.3: `strip`: that band's)
bool laneRulerPointer(ui::Widget& ruler, const ui::PointerEvent& e, const ui::IRect& strip, uint32_t band);
void cancelLaneRuler(ui::Widget& ruler);

// TX.mixer-look: a track's mixer drawn as a face (mixer_face.cpp). A mixer node's SceneFace has the track as its owner
// and mixerFacePath as its path (the prefix, its size and its send pins: a new layout of the strip is a new face); the
// view's panelMaker makes the face for it.
inline constexpr std::string_view kMixerFacePrefix = "\x01mixer:";
// IS.4: the SceneFace path of a track node (NodeKind::Track; owner: the track): makeTrackFace (track_face.h).
inline constexpr std::string_view kTrackFacePrefix = "\x01track:";
// GU.3: the SceneFace path of a closed group drawn as its panel ("<prefix><w>x<h>").
inline constexpr std::string_view kGroupPanelFacePrefix = "\x01group-panel:";
// GU.5b: the SceneFace path of a value block drawn as its knob ("<prefix><w>x<h>"): a one-knob panel bound to it.
inline constexpr std::string_view kValueKnobFacePrefix = "\x01value-knob:";
// BR22.B: the SceneFace path of a group's strip node (NodeKind::Strip; "<prefix><w>", owner: the group).
inline constexpr std::string_view kStripFacePrefix = "\x01strip:";
inline constexpr char kStripWithPreset = 'p';  // IS.8: … last in it: with the group's preset (it has no title strip that shows it)
// AP.9: the SceneFace path of a device drawn as the panel its type supplies ("<prefix><w>x<h>").
inline constexpr std::string_view kTypePanelFacePrefix = "\x01type-panel:";
// VP.6: the SceneFace path of a plugin device drawn as its node editor (BR.S: the prefix alone: one face per device,
// whatever its sizes — it reads them from its node).
inline constexpr std::string_view kEditorFacePrefix = "\x01" "editor:";
// VP.6 (editor_face.cpp): the face of a node editor — the editor's picture under a title strip, input forwarded.
std::unique_ptr<Face> makeEditorFace(ProjectPatchView& view, doc::DeviceId device,
                                     std::unique_ptr<panel::PanelTarget> target);  // PB.7: the strip edits through it
// The name in a plugin block's title strip (metrics::kEditorTitleH; the node editor's and the plugin face's).
void paintPluginTitle(ui::FacePainter& p, std::string_view title, const ui::Theme& th);
// PB.7 / BR.S (editor_face.cpp): the Configure toggle of a plugin block (the node editor's title and the plugin
// face's): its glyph in `r`, its hover text, and the toggle itself (ViewContext::setPluginConfiguring + the status line).
void paintConfigureGlyph(ui::FacePainter& p, const ui::Rect& r, bool on, const ui::Theme& th);
std::string pluginConfigureHelp(bool on);
void togglePluginConfiguring(ViewContext& ctx, doc::DeviceId device);
// PB.4: the SceneFace path of a plugin device drawn as its plugin face ("<prefix><block w>x<h>").
inline constexpr std::string_view kPluginFacePrefix = "\x01" "plugin-face:";
// PB.4 (plugin_face.cpp): the face of a plugin block that does not show its editor — name, vendor and format, the "Open
// editor" button (doc::PluginEditorMode Node, or its Window when the plugin is "always in a window" or its node failed;
// in a Window already: raises it), the params of pluginFaceParams as knobs through `target` (one undo step per drag;
// double-click: the default). A double-click on the block outside a knob opens the editor too (the canvas).
std::unique_ptr<Face> makePluginFace(ProjectPatchView& view, doc::DeviceId device, ui::Vec2 block, std::unique_ptr<panel::PanelTarget> target);
// What the "Open editor" button / a double-click on plugin device `d`'s block does (nothing without an editor).
void openPluginEditor(ViewContext& ctx, doc::DeviceId d);
// PB.4: the hover text of plugin device `d`'s block: its name (title) and "<vendor> · <format> plugin" with what a
// click, a double-click and its menu do (body).
void pluginBlockInfo(ViewContext& ctx, const doc::Device& d, std::string& title, std::string& body);
struct MixerSend {
  doc::TrackId target;  // the return
  std::string letter;   // its letter (the pin's label)
};
std::string mixerFacePath(const Node& n);
std::unique_ptr<Face> makeMixerFace(ProjectPatchView& view, const ProjectPatch& pp, const Node& n);
// TL.3: where a mixer face draws its control of track param `p` now (face-local; nullopt: not a mixer face, not its
// track's, no such control).
std::optional<ControlAnchor> mixerControlAnchor(const Face& f, const doc::ParamRef& p);
// TL.6: the track a mixer face shows (invalid: not a mixer face); what its control of track param `p` shows instead of
// the track's value (an automated control at the playhead; nullopt: the track's own): true when that changed, with
// the face-local rect to repaint in `area`.
doc::TrackId mixerFaceTrack(const Face& f);
bool mixerShow(Face& f, const doc::ParamRef& p, std::optional<double> value, ui::Rect& area);

// BR.tuning-block: a MIDI band's tuning block drawn as its face (tuning_face.cpp): closed, a narrow vertical panel
// labelled TUNING; opened, a tree of its own (the MOS circle, the EDO entry, a button to the full wheel) laid out at the
// canvas's scale, editing the track's tuning (TuningEdit), its degrees lit as the track's notes sound (CircleNotes). A
// tuning node's SceneFace has the track as its owner and tuningFacePath as its path (closed and opened: two faces).
inline constexpr std::string_view kTuningFacePrefix = "tuning:";
std::string tuningFacePath(const Node& n);
std::unique_ptr<Face> makeTuningFace(ProjectPatchView& view, const ProjectPatch& pp, const Node& n);
// The opened face's widgets (tests): its MOS circle and EDO entry (null: not an opened tuning face, not laid out yet);
// BR.tuning-outside: the wheel's chart (null: not grown to the wheel).
MosCircle* tuningFaceCircle(Face& f);
ui::TextEdit* tuningFaceEdo(Face& f);
MosChart* tuningFaceChart(Face& f);
// BR.tuning-outside: an opened tuning block grown to the full wheel (Node::w past the circle's column).
bool tuningWheelShown(const Node& n) noexcept;
// The opened face's Wheel button (world units from the block's top-left; none: not an opened tuning face, not laid out).
// The canvas takes its presses (a toggle re-lays out and replaces the face: never from inside the face's dispatch).
std::optional<ui::Rect> tuningFaceWheelButton(const Face& f);

// GL.2: a MIDI / audio band's groove block drawn as its face (groove_face.cpp): closed, a narrow plate labelled GROOVE;
// opened, a tree of its own (the groove circle, the Bar | Beat switch, the shared groove controls) editing the track's
// groove (groove::TrackGroove). A groove node's SceneFace has the track as its owner and grooveFacePath as its path.
inline constexpr std::string_view kGrooveFacePrefix = "groove:";
std::string grooveFacePath(const Node& n);
std::unique_ptr<Face> makeGrooveFace(ProjectPatchView& view, const ProjectPatch& pp, const Node& n);
// The opened face's circle and a widget of its panel by name ("layer-bar", "create", "mode", "mos-picker", …) (tests; null: not
// an opened groove face, not laid out yet).
groove::GrooveCircle* grooveFaceCircle(Face& f);
ui::Widget* grooveFaceWidget(Face& f, std::string_view name);

// TX.lane-edit: the title strip of the clips in a window body `bodyH` device px high (0: the body is too low for one).
inline float laneClipTitleH(float bodyH, float uiScale) noexcept {
  return bodyH >= std::round(16.0f * uiScale) ? std::round(std::clamp(bodyH * 0.28f, 3.0f * uiScale, 14.0f * uiScale)) : 0.0f;
}

// TX.lane-edit: the band lanes as an edit surface of the arrangement's editor and automation (src/arrangement/
// edit_surface.h): its rows are the lanes with a clip row (MIDI and audio bands, in band order), all on one time axis
// (TL.1: the lanes' x range over the shared time window). Registered with the arrangement next to the view.
class LaneEditSurface final : public arrangement::EditSurface {
public:
  explicit LaneEditSurface(ProjectPatchView& view) : view_(view) {}
  ui::Widget& widget() const override;
  bool active() const override;
  std::span<const ArrangementRow> rows() const override;
  int32_t rowAt(float deviceY) const override;
  int32_t clampRow(float deviceY) const override;
  ui::IRect rowLaneRect(int32_t row) const override;
  ui::IRect viewport() const override;
  arrangement::TimeAxis axis(int32_t row) const override;
  double gridPxPerTick() const override;
  int32_t clipTitleHeight(int32_t row) const override;
  void revealTick(Ticks t) override;
  // TL.2: the bands' automation sub-lanes (ProjectPatchView::subLanes) in device px, sorted top to bottom: y is the
  // window y of a lane's top (laneRect(i).y == laneRows()[i].y), row its band's row (−1: a group / return / master).
  // Recomputed when the model, the canvas's view or rect, or a drag's band shift changed; a band dragged by its title
  // (lifted) has none meanwhile.
  std::span<const AutomationLaneRow> laneRows() const override;
  ui::IRect laneRect(size_t i) const override;
  void damageAll() override;
  void tracksSelected() override;  // CV.2
  void trackClicked() override;    // IS.5
  void headersChanged() override;  // BR25.B
  std::vector<ui::MenuItem> menuItems() override;
  // TX.lane-drop: a band's lane (its ruler, clip row and sub-lanes) under the pointer is a drop onto its track (the
  // master's and a return's are refused by the shared rules); elsewhere on the canvas no drop. New tracks show under
  // the band, each as tall as its lane's clip row.
  std::optional<DropSpot> dropSpotAt(ui::Vec2 device) const override;
  DropInsert dropInsert(const DropSpot& s) const override;

  // The band of a row / the row of a band (−1: none); the lane of a row (device px, snapped).
  uint32_t bandOf(int32_t row) const;
  int32_t rowOfBand(uint32_t band) const;
  ui::Rect body(int32_t row) const;
  // The row a right-click menu was opened on (its automation entries).
  int32_t menuRow = -1;

private:
  void sync() const;
  void syncLanes() const;
  ProjectPatchView& view_;
  // TL.2: laneRows' cache and what it was computed at.
  mutable std::vector<AutomationLaneRow> lanes_;
  mutable std::vector<std::pair<int32_t, int32_t>> laneXW_;  // IS.3: x and width (device px), per lane of lanes_
  mutable std::vector<double> laneKey_;    // view x, y, zoom, rect, scale, rebuilds, then each band's drag shift (lifted: 1e300)
  mutable doc::Snapshot laneDoc_;          // the document lanes_' lane pointers point into
  mutable doc::Snapshot doc_;          // what rows_ point into
  mutable uint64_t built_ = ~uint64_t{0};  // the view's rebuild count rows_ were made at
  mutable std::vector<ArrangementRow> rows_;
  mutable std::vector<uint32_t> bands_;    // per row
  mutable std::vector<int32_t> rowOfBand_;  // per band
};

// While everything goes somewhere else at once (another layout, a shuffle): the cables hang there, none swings over from where it was.
class CablesStill {
public:
  explicit CablesStill(ProjectCanvas& canvas) : canvas_(canvas), swing_(canvas.cablesAnimated()) { canvas_.setCablesAnimated(false); }
  ~CablesStill() { canvas_.setCablesAnimated(swing_); }
  CablesStill(const CablesStill&) = delete;
  CablesStill& operator=(const CablesStill&) = delete;

private:
  ProjectCanvas& canvas_;
  const bool swing_;
};

// IS.4: the least x and y a top-level block of band `b` has in `p`: its strip's wall and title. An island has neither (its
// outline follows what it holds), nor has a scoped patch.
inline bool walled(const ProjectPatch& p) noexcept { return !p.scoped && p.islands.empty(); }
inline float leastX(const ProjectPatch& p, const Band& b) noexcept { return walled(p) ? bandWall(b) : -1e9f; }
inline float leastY(const ProjectPatch& p, const Band& b) noexcept { return walled(p) ? b.y + metrics::kTitle : -1e9f; }

}  // namespace pq::views::project_patch
