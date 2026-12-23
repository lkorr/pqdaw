#pragma once

// MOS wheel: circle view (T3.14, SPEC §4.2). A port of mos-explorer's drawMOSCircle (index.html ~3693–4650) and its
// handlers (handleModeButton, navigateToParent / navigateToChild, the hardness slider, the MODMOS dot drag, the
// "all intervals" toggle and the MODMOS reset button):
//
//            5L 2s  2.00 (2:1)  Mode 4 · 5|1  Ionian            title (drops UDP / mode name / tags to fit)
//      [◀ gen ▶]           LLsLLLs           [◀ step ▶]         mode rotation by generator / by step
//      ( ·  · · ·  ·  ·  ┃══════●· · ·  ·  · )                sister slider: collapsed ↔ equalized ↔ collapsed
//      collapsed        equalized         collapsed          ticks at L/s = 4:3, 3:2, 5:3, 2, 5:2, 3, 4 per half
//             2L 5s                  5L 2s                    the MOS of each half (the current one bright)
//      ▲ 4L 1s       ╭──── 0 ────╮         7L 5s ▼               parent / child arrows (findParentMos / childMoses)
//                  ╱  L    │    L ╲                              step slices (L / s / M…), degree spokes and dots
//                 │ s ─── ● ─── L │  degree cents outside        with cents, the tonic in red, JI markers inside
//                  ╲  L    │    L ╱                              (n/d, n, d < 20), MODMOS alterations (# / b)
//                    ╰────────╯              [all intervals]
//      [reset intervals]                                       BR.J: always there, live while MODMOS alters
//
// Input: the MOS from the chart (setSelection: key, region, generator, mode rotation) and the MODMOS alterations
// (setModmos). Output: plain values through onChange(selection, modmos, gesture) — Live while the hardness slider or
// a MODMOS dot is dragged, Commit for a release / button / arrow, Cancel when Esc (or a right click) ends a drag.
// The circle has no document dependency (the popover, pq/views/mos_wheel/mos_wheel.h, turns values into commands).
//
//   - Sister slider (bug-mos-sister; was the explorer's one-region hardness slider): one continuous slider over the
//     MOS and its sister — xL ys and yL xs, the same n notes on the two sides of the equalized generator, one
//     generator line (tuning::MosSisterSpan) — left to right in generator order: the low region's collapsed end (0),
//     the equalized EDO (0.5), the high region's collapsed end (1). In each half the thumb sits at 0.5 ± 0.5·u, u =
//     1 − s/L of that half's MOS (L/s = 2 a quarter in), so its ticks are the explorer's hardness ratios mirrored:
//     L:s of the low half's MOS on the left, of the high half's on the right — in terms of one MOS's step classes,
//     L:s on its own side and s:L on the other (its L steps shrink into the sister's s). Dragging sets the generator
//     for that half's hardness (generatorForHardnessIn: generatorForHardness's semantics, solved exactly); crossing
//     the middle selects the sister region (its name, step pattern, colours) with no jump in the generator, the mode
//     carried by transferModeRotation (the same chain position: the same rotation index, its pattern with L and s
//     swapped). It snaps to the ticks and the equalized middle within kHardnessSnapPx; Alt bypasses.
//   - Mode buttons: tuning::applyModeAction (rotation by step / by generator, MODMOS carried to the same notes).
//   - Arrows: the parent / child region containing the generator (the explorer's navigateToParent /
//     navigateToChild), the mode carried by tuning::transferModeRotation.
//   - Dots: press a non-tonic dot and drag around the circle to alter it (snaps to whole chromas, the EDO grid when
//     the generator is an EDO generator, and zero); the tonic auditions (onAudition).
//
// Rendering: one widget; the scale model (pitches, steps, colours, labels, title parts) is rebuilt only when the
// selection, MODMOS, config or rect changes, the JI marker table only when the displayed period or stretch changes;
// paint emits geometry from the model. Every change damages the whole widget (the whole circle moves). Colours:
// theme group `mosCircle.*` (surfaces from the Live 12 look, data colours from the explorer) and the explorer's
// region palette for the step colours (TU.2: back from TU.1's piano-roll key colours): L in the region's colour for
// this hardness (collapsed ↔ equalized by softness), s toward its complement as the scale hardens, MODMOS sizes
// between their neighbours pushed apart.
//
// Motion (TU.2, the explorer's drawMOSCircle / getGlowState):
//   - Colour smoothing: each step class (L, s, the MODMOS sizes by rank) eases toward its colour at the explorer's
//     rate (1 − e^(−8·dt)), so a generator drag or a mode change morphs the colours instead of snapping. A class
//     seen for the first time takes its colour at once (a fresh circle paints its final colours: goldens are exact).
//   - Lit notes: noteOn(id, degree, hz) lights degree `degree mod degreeCount()` in the colour of `hz` (voiceColour,
//     the Phase Accumulator's frequency colours) with the explorer's synth envelope (attack 15 ms, decay 100 ms to
//     sustain 1; after noteOff a 1.5 s release that follows the audio's perceptual decay): the spoke and the dot
//     glow (additive), the dot grows 5 → 9 px and its line and label tint toward the colour. A degree several notes
//     light shows the brightest.
//   Both run from onFrame (the tree's frame clock): frames are requested only while a colour still eases or a glow
//   is alive; the last frame damages once more and stops (no idle repaint loop). A note's onset and release are
//   stamped at the first frame after the call.
//
// UI thread only. Nothing here is RT-safe.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/tuning/mos.h"
#include "pq/tuning/mos_regions.h"
#include "pq/ui/widget.h"
#include "pq/views/mos_wheel/mos_chart.h"

namespace pq::views {

// Layout metrics (logical px).
namespace mos_circle_metrics {
inline constexpr float kTitleY = 14.0f;          // title line centre
inline constexpr float kModeRowY = 36.0f;        // mode buttons / step pattern centre
inline constexpr float kModeBtnW = 18.0f, kModeBtnH = 14.0f, kModeBtnGap = 3.0f, kModeLabelW = 30.0f;
inline constexpr float kSliderY = 52.0f;         // hardness slider top
inline constexpr float kSliderH = 14.0f;
inline constexpr float kSliderPad = 6.0f;        // hit slop (hitSlider)
inline constexpr float kSliderLabelY = 76.0f;    // "collapsed" / "equalized" / "collapsed" centre
inline constexpr float kSliderNameY = 90.0f;     // the two halves' MOS names
inline constexpr float kCircleTop = 112.0f;      // circle top (cy − r) at the smallest layout
inline constexpr float kBottom = 36.0f;          // below the circle (labels + the all-intervals button)
inline constexpr float kSideMargin = 45.0f;      // each side of the circle (degree labels)
inline constexpr float kMinRadius = 40.0f;
inline constexpr float kRefRadius = 170.0f;      // the explorer's default radius (rScale = radius / 170)
inline constexpr float kArrowR = 11.0f;
inline constexpr float kDotR = 5.0f;
inline constexpr float kDotHitR = 12.0f;         // hitCircleDot
inline constexpr float kHardnessSnapPx = 4.0f;
inline constexpr float kClickSlop = 3.0f;
}  // namespace mos_circle_metrics

// The generator in `sel`'s region whose exact step ratio L/s is `ratio` (≥ 1; +∞ = the collapsed end, 1 = the
// equalized end): the closed form of tuning::mos_calc::generatorForHardness. L and s are linear in the generator inside
// a region, so L − ratio·s = 0 is solved from two points on the unrounded steps; the CLI bisects on 0.01-cent-rounded
// steps (≤ ~1e-4 off in L/s, Q6), takes ~0.4 ms, and fails on regions ending at 0 or P/2 (tests check agreement
// wherever it solves). nullopt when the region is degenerate.
std::optional<double> generatorForHardnessIn(const MosSelection& sel, double ratio);
// Exact L/s of the unrotated MOS at `sel`'s generator (unrounded steps; +∞ when collapsed).
double exactHardness(const MosSelection& sel);

class MosCircle : public ui::Widget {
public:
  explicit MosCircle(std::string name = "mos-circle", const MosChartConfig& config = {});
  ~MosCircle() override;

  // Period, periods per equave, max size (the regions the arrows may navigate to), max EDO (the MODMOS EDO grid and
  // the title's EDO step ratio), octave stretch (labels). Rebuilds the regions; keeps the selection.
  void setConfig(const MosChartConfig& config);
  const MosChartConfig& config() const noexcept { return config_; }
  const tuning::MosRegionSet& regionSet() const noexcept { return regions_; }

  // --- value ---
  // The MOS shown (no onChange). nullopt: an empty circle with the explorer's hint text.
  void setSelection(const std::optional<MosSelection>& sel);
  const std::optional<MosSelection>& selection() const noexcept { return sel_; }
  // MODMOS alterations in chromas per degree of the rotated scale (tuning::applyModmos). No onChange.
  void setModmos(std::vector<double> modmos);
  std::span<const double> modmos() const noexcept { return modmos_; }
  // The tuning: selection().params() + the MODMOS alterations (trimmed to n, empty when none is > 0.01).
  std::optional<tuning::MosParams> params() const;

  using ChangeFn = std::function<void(const std::optional<MosSelection>&, std::span<const double> modmos, MosGesture)>;
  void setOnChange(ChangeFn fn) { onChange_ = std::move(fn); }
  std::function<void(double cents)> onAudition;  // a click on the tonic (unstretched cents from the tonic)
  // BR.AO: a right press on the hardness slider while nothing is dragged (the host's menu: Show Automation); true:
  // taken. Unset: a right press there is not the circle's.
  std::function<bool(ui::Vec2 pos)> onSliderMenu;
  // MM.2: a left press on the hardness slider, asked before it drags (MIDI Map mode: the host picks the slider's param
  // instead); true: taken, nothing moves.
  std::function<bool(ui::Vec2 pos)> onSliderPress;

  // --- actions (the buttons and arrows; each emits onChange, Commit) ---
  bool modeAction(tuning::ModeAction a);
  bool navigateToParent();
  bool navigateToChild();
  // Generator for L/s = ratio in the selected region (generatorForHardnessIn). Emits `g`.
  bool setHardness(double ratio, MosGesture g = MosGesture::Commit);
  // The sister slider (see the file comment): position 0 … 0.5 … 1 = the low region's collapsed end … equalized … the
  // high region's collapsed end. Setting a position in the other half selects the sister region. Emits `g`.
  bool setSliderPosition(double pos, MosGesture g = MosGesture::Commit);
  double sliderPosition() const;  // the selection's (0.5 without one)
  void resetModmos();  // emits Commit if there were alterations
  void setShowAllIntervals(bool on);
  bool showAllIntervals() const noexcept { return showAll_; }

  // --- what is shown (tests, the popover) ---
  std::optional<tuning::MosKey> parentKey() const;  // findParentMos of the selected (whole-scale) key
  std::optional<tuning::MosKey> childKey() const;   // the child the arrow names (the one containing the generator)
  double hardness() const;                          // exactHardness of the selection (+∞ collapsed)
  // The MOS on the slider's other half (whole-scale key: yL xs for xL ys); nullopt without a selection.
  std::optional<tuning::MosKey> sisterKey() const;
  bool dragging() const noexcept { return drag_ != Drag::None; }

  // --- geometry (device px, from the last layout) ---
  struct Geometry {
    ui::Vec2 centre{};
    float radius = 0.0f;
    ui::IRect slider{};
    ui::IRect genDown{}, genUp{}, stepDown{}, stepUp{};
    ui::Vec2 parentArrow{}, childArrow{};
    ui::IRect allIntervals{}, reset{};  // reset: {} without MODMOS
  };
  const Geometry& geometry() const;
  // Device x of the slider thumb for L/s = ratio in the selected region's half, and for a slider position.
  float sliderXOfHardness(double ratio) const;
  float sliderXOfPosition(double pos) const;
  // Position of displayed degree i's dot (i < degreeCount()).
  ui::Vec2 dotPos(int32_t degree) const;
  int32_t degreeCount() const;
  // Displayed pitches in cents (the rotated, altered scale repeated over the equave).
  std::span<const double> displayPitches() const;
  // Step letters per slice ("L", "s", "M", …) and the title parts as drawn (tests, info).
  std::span<const std::string> stepLabels() const;
  std::string titleText() const;
  // The step pattern between the mode buttons ("LLsLLLs"; with MODMOS "L s L L s M s", lettered as stepLabels).
  std::string stepPatternText() const;

  // --- lit notes (TU.2; see the file comment) ---
  // A note sounds: `degree` is any degree index of the tuning the circle shows (wrapped by degreeCount()), `hz` its
  // frequency (its colour). The same `id` again restarts that note. `holdSeconds` > 0: it releases by itself that long
  // after its onset (an audition).
  void noteOn(uint64_t id, int64_t degree, double hz, double holdSeconds = 0.0);
  void noteOff(uint64_t id);  // its release starts (no-op for an unknown or released id)
  void notesOff();            // every held note releases
  bool noteHeld(uint64_t id) const noexcept;
  // Displayed degree i's glow (0 … 1) and colour at the last frame.
  float glowOf(int32_t degree) const noexcept;
  ui::Rgba glowColourOf(int32_t degree) const noexcept;
  // A colour still eases or a glow is alive: frames are requested.
  bool animating() const noexcept { return animating_; }
  // The colour step slice i shows now (smoothed; tests).
  ui::Rgba sliceColour(int32_t slice) const;

  struct Stats {
    uint64_t models = 0;  // scale model rebuilds
    uint64_t jiBuilds = 0;
    uint64_t paints = 0;
    uint32_t jiLabels = 0;  // last paint
  };
  const Stats& stats() const noexcept { return stats_; }

  // --- widget ---
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  bool holdsMoves() const noexcept override { return drag_ == Drag::Slider || drag_ == Drag::Modmos; }
  bool onKey(const ui::KeyEvent& e) override;
  void onCaptureLost() override;
  void onInteractionCancelled() override;  // a drag ends as Esc ends it (Cancel)
  void onHoverChanged(bool hovered) override;
  void onFrame(double now) override;
  void onTimer(uint32_t id) override;
  ui::InfoText info() const override;
  // T4.16a: the mode / step buttons, the parent / child arrows, the toggles and the tonic (audition) Pointer; the
  // hardness slider ResizeEW; a degree's dot Move (drags its MODMOS alteration); during a drag the drag's cursor.
  ui::Cursor cursorAt(ui::Vec2 pos) const override;

  struct Model;  // the cached scale model (mos_circle.cpp)

private:
  enum class Drag : uint8_t { None, Slider, Modmos, Pending };
  struct ModmosDrag {
    int32_t origDeg = 0;
    double baseCents = 0, chroma = 0, startOffset = 0, edoStep = 0, prevCents = 0, nextCents = 0;
  };
  struct JiMarker {
    std::string ratio;
    double cents = 0;
    int32_t complexity = 0;
  };

  void rebuildRegions();
  int32_t findRegion(const MosSelection& s) const noexcept;
  void invalidate();
  void ensureModel() const;
  void ensureGeometry() const;
  void ensureJi() const;
  void emit(MosGesture g);
  MosSelection inRegion(int32_t region, double gen, int32_t rotation) const;
  void selectRegion(int32_t region, double gen, int32_t rotation);
  int32_t sisterRegion() const noexcept;  // the region across the selected one's equalized end (−1: none)
  double positionAtSliderX(float x, bool snap) const;
  bool applyHardness(double ratio, MosGesture g, bool emitUnchanged);
  bool applyPosition(double pos, MosGesture g, bool emitUnchanged);
  void dragModmos(ui::Vec2 p);
  void cancelDrag();
  int32_t dotAt(ui::Vec2 p) const;
  // What a left press at p hits, in onPointer's order (cursorAt).
  enum class Part : uint8_t { None, Button, Slider, Tonic, Dot };
  Part partAt(ui::Vec2 p) const;

  MosChartConfig config_;
  tuning::MosRegionSet regions_;
  std::vector<tuning::EdoGenerator> edos_;

  std::optional<MosSelection> sel_;
  int32_t region_ = -1;
  std::vector<double> modmos_;
  bool showAll_ = false;
  ChangeFn onChange_;

  mutable std::unique_ptr<Model> model_;
  mutable bool modelDirty_ = true;
  mutable bool geoDirty_ = true;
  mutable ui::IRect geoRect_{};
  mutable float geoScale_ = 0.0f;
  mutable Geometry geo_;
  mutable std::vector<JiMarker> ji_;
  mutable double jiPeriod_ = -1.0, jiStretch_ = 0.0;

  Drag drag_ = Drag::None;
  ui::Vec2 pressPos_{};
  std::optional<MosSelection> pressSel_;
  std::vector<double> pressModmos_;
  ModmosDrag mdrag_;
  int32_t pressDot_ = -1;
  int32_t hoverDot_ = -1;

  mutable std::vector<ui::Vec2> scratchPts_;  // paint scratch, reused (no allocation per paint once grown)
  mutable std::vector<ui::Rect> scratchRects_;
  mutable Stats stats_;

  // TU.2: colour smoothing — per step-class rank (Model::sliceRank) the colour shown now (RGB, 0 … 255 as floats).
  struct Smooth {
    float r = 0, g = 0, b = 0;
    bool set = false;
  };
  mutable std::vector<Smooth> smooth_;
  void syncSmooth() const;      // after a model rebuild: unused ranks dropped, new ones at their target
  bool stepSmooth(float rate);  // eases every rank by `rate`; true while one still differs
  // TU.2: lit notes.
  struct Glow {
    uint64_t id = 0;
    int64_t rawDegree = 0;       // as given (re-wrapped when the degree count changes)
    ui::Rgba colour = 0;
    double start = -1.0;         // frame time of the onset (−1: stamped at the next frame)
    double releaseStart = -1.0;  // frame time the release began
    double hold = 0.0;           // > 0: releases by itself this long after the onset
    float releaseLevel = 1.0f, lastEnv = 0.0f;
    bool held = true;
    bool releasePending = false;  // noteOff before the onset was stamped
  };
  std::vector<Glow> glows_;
  std::vector<float> glowLevel_;  // per displayed degree, from the last frame
  std::vector<ui::Rgba> glowColour_;
  // Envelopes at `now`; true while one still moves (an onset or a release). SW.6 (SW-A-28): a held note at its sustain
  // is steady and needs no frames; a timed hold (an audition) wakes the circle by a timer when it releases.
  bool stepGlows(double now);
  double glowWake_ = -1.0;  // > 0: seconds until the next timed hold releases (set by stepGlows)
  void kick();                    // requests frames (no-op while animating)
  bool animating_ = false;
  bool settling_ = false;  // SW.6: settled for one frame (the next one stops)
  double lastFrame_ = -1.0;
  bool liveOpen_ = false;  // BR21.F: a Live step was sent and no Commit / Cancel since (a drag back to its start commits)
};

}  // namespace pq::views
