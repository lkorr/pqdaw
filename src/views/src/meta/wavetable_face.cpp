// The Wavetable face (TMM.7, docs/plans/MM.md "Wavetable face", "Per-voice dots"; the user's sketch rotated upright,
// the display after Live's Wavetable). Label-free, in the Phase accumulator's language (the same theme tokens: a dark
// body, quiet tracks and frame, values in the accent, voices as neon-blue glowing dots).
//
//   top        the Phase / Shape mode switch by the input jack; the draw tools (pencil, line, smooth curve: TMM.9;
//              nodes: bug-wavetable); WT.7: the TABLE SELECTOR — ◀, the table's name (a click opens the table menu:
//              Init, the factory tables by category — pq/meta/wavetable_factory.h, all generated —, User: the User
//              Library's Wavetables/*.pqwavetable, right-click one to delete it), ▶ (step through factory then user
//              tables, wrapping), Save (types a name into the bar; Enter saves to User, asking before it replaces a
//              table of that name; Esc or a press elsewhere cancels). Loading replaces the table data (keyframes,
//              gaps, frames, flags) in one undo step and keeps every knob.
//   harmonics  TMM.9, Serum-like: the edited keyframe's harmonics as two rows of bars — amplitude (linear, 1 = full
//              height; Alt shows dB, −60 … 0) and phase about a centre line (relative to a sine) —, 32 visible at first;
//              the wheel scrolls, Ctrl+wheel zooms (8 … all 1024: DC and harmonics 1 … 1023), a thin scrollbar below
//              shows where the view is. Dragging paints across the bars (Shift: a straight line from the press),
//              right-click / right-drag or a double-click resets bars (amplitude 0, phase 0). Bars too thin for the
//              screen are drawn as columns of the loudest bar they cover.
//   display    (a draw tool chosen: the edited keyframe's cycle, large, on a grid, AS IT SOUNDS — TMM.16: the table's
//              frame where it is heard (the position when edits follow it, else the keyframe's own position), fold /
//              warp / sync, normalise, remove DC and the band limit included — over the raw drawing as a faint guide,
//              with the snap grid / normalise / remove-DC options in its corner; drag to draw — see wavetable_edit.h;
//              click the lit tool or Esc to leave). bug-wavetable: beside them the stroke's options — the pencil's
//              smoothing (off and three amounts) and symmetry (off, mirror, half-wave: the half a stroke starts in
//              drives the other) — and the cycle's actions, one undo step per click: Smooth (a periodic blur step),
//              Invert, Reverse, Shift (a sixteenth of the cycle later; Shift-click: earlier). The NODE tool shows
//              the cycle as nodes (wavetable_edit.h "Nodes": the keyframe's stored nodes while they still render its
//              cycle, else nodes fitted to the drawing, dashed until the first node edit applies them):
//              a click on the line adds a node (and drags it), a node drags (its phase between its neighbours; the
//              two ends are one node, tying the cycle's start to its end), a segment's middle handle drags up / down
//              to bend it as the knob-curve editor does (a straight segment becomes a power curve), double-click a
//              node or Delete removes it, double-click a handle straightens a bent segment (a straight one becomes
//              an S-curve). Snapped to the grid when it is on. Hovering the display reads the phase and the values
//              there.
//              the table's dense frames as offset lines receding up-right (a static layer keyed by the instance's
//              data and baked values), the frame at the position highlighted in the accent with a fill; with no voice,
//              a dashed line at the phase slider's read phase; per sounding voice a glowing dot on its own frame at
//              the newest sampled read phase, a dotted vertical bar, and the faint glow density of the phases sampled
//              during the last displayed frame (the dot is a sample; the glow shows where the reads landed). Voices
//              fade in and out over 80 ms.
//   right      the position slider with the keyframe markers (click selects, drag moves — Ctrl snaps to dense frames —,
//              double-click on the track adds a keyframe from the frame there, Delete removes the selected one but
//              never the last) and a glyph per gap toggling spectral ↔ crossfade
//   below      the phase slider (the phase input's base value; per-voice ticks when the input is wired)
//   bottom     fold / warp / sync knobs, the warp mode as a 3-glyph switch under the warp knob; WT.4: right of them a
//              stack of outlined buttons — Print (WT.2: bakes the shaping into the frame the position reads,
//              meta::wavetablePrint, and resets the shaping knobs, one undo step) and the oversampling cell. WT.6: a
//              second knob row under them, pd / drive / bias (WT.3's shapers; they were in a popup panel), the same
//              knobs with a caption each — every knob takes cables and shows its modulation rings alike
//
// The EDITED KEYFRAME (harmonics, drawing) is the selected one (a marker click selects). Once the
// position slider has been dragged, it is the keyframe at the position instead — and with the position between
// keyframes, a hollow marker shows where the first edit creates one from the blended frame (the plan: "the first
// stroke creates one there"). Drawing and the harmonic rows are two views of the same 2048 samples: viewing writes
// nothing, a harmonic edit changes only the harmonics edited (wavetable_edit.h).
//
// TMM.16 — THE PICTURE IS THE SOUND: bound by the app (a reader that knows the instance's slot), every curve that
// stands for the table (the stacked frames, the highlighted frame, the dots, draw mode's cycle) is read from the table
// the audio side plays now (wavetable_model.h wt::Heard), at the level the lowest sounding voice reads, so previews
// during a drag are drawn as they are heard; without an engine the face's own model renders them from the state.
//
// Every drag and click is one undo step and never a compile: params are runtime values, fold / warp / sync are baked by
// the link off the audio thread, data edits are the MetaData class. The warp mode is a setting (one compile, as every
// setting; TMM.8's live path reads it). TMM.8-fix: the Phase / Shape switch sets the mode (a setting: one compile);
// in Shape mode the display's x axis is the input's table position u = (x + 1)/2 and the dots sit at it (the kernel's
// voice tap). The stack's middle button cycles the `os` setting (auto, ×2, ×4, ×8, ×16).
//
// WT.6: keyframe markers — double-click deletes that keyframe (never the last), dragging one past a neighbour
// REORDERS the keyframes (their cycles move between the slots, the positions stay; a drop line shows where it lands),
// one undo step each. The stacked display (no draw tool) TILTS: a vertical drag raises the view up to +45° above the
// default angle (the minimum), double-click resets (view state per face, not undoable; Draw / Nodes keep their own
// gestures: the tilt is the stack's only).
//
// World units (204 × 286): see the layout constants below.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "faces.h"
#include "pq/dsp/frame_table_build.h"
#include "pq/dsp/wave_live.h"
#include "pq/meta/wavetable.h"
#include "pq/meta/wavetable_factory.h"
#include "pq/ui/lines.h"
#include "pq/ui/overlay.h"
#include "pq/views/browser/library.h"
#include "pq/views/face_type_in.h"
#include "wavetable_edit.h"
#include "wavetable_model.h"

namespace pq::views {

namespace {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float deg(float d) noexcept { return d * kPi / 180.0f; }

// ---- layout (world units) ----
constexpr float kW = 204.0f, kH = 286.0f;  // WT.6: + the second knob row
constexpr float kRadius = 12.0f;
// top row: the mode switch by the input jack, the draw tools, the table selector at the right (WT.7)
constexpr float kRowY0 = 17.0f, kRowY1 = 31.0f;
constexpr float kModeX0 = 14.0f, kCell = 14.0f, kCellGap = 1.5f;
constexpr float kToolCell = 12.0f;  // tools (bug-wavetable: four tools in the row)
constexpr float kToolX0 = 48.0f;
constexpr uint32_t kToolCount = 4;
// WT.7: the selector — ◀, the name bar, ▶, Save
constexpr Rect kPrevCell{104.0f, kRowY0, 113.0f, kRowY1};
constexpr Rect kNameCell{114.5f, kRowY0, 163.5f, kRowY1};
constexpr Rect kNextCell{165.0f, kRowY0, 174.0f, kRowY1};
constexpr Rect kSaveCell{175.5f, kRowY0, 194.0f, kRowY1};
constexpr float kNameText = 7.0f, kNameMinText = 5.0f;
// harmonic rows and their scrollbar
constexpr float kHarmX0 = 16.0f, kHarmX1 = 188.0f;
constexpr float kAmpY0 = 36.0f, kAmpY1 = 58.0f;
constexpr float kPhY0 = 60.5f, kPhY1 = 71.5f;
constexpr float kScrollY = 73.7f, kScrollHalfH = 0.75f;
constexpr uint32_t kMinBars = 8, kDefaultBars = 32;
// draw mode: the cycle's place in the display, the option cells in its corner
constexpr float kDrawX0 = 20.0f, kDrawW = 138.0f, kDrawCy = 129.0f, kDrawA = 35.0f;
constexpr float kOptW = 12.0f, kOptY0 = 80.5f, kOptY1 = 90.5f;
// The option cells: the table's (grid, normalise, remove DC), the stroke's (smoothing, symmetry), the actions.
enum Opt : uint32_t { kOptGrid, kOptNorm, kOptDc, kOptSmooth, kOptSym, kOptSmoothNow, kOptInvert, kOptReverse, kOptShift, kOptCount };
constexpr float kOptX[kOptCount] = {19.0f, 32.5f, 46.0f, 62.0f, 75.5f, 92.0f, 105.5f, 119.0f, 132.5f};
// display
constexpr Rect kDisp{16.0f, 78.0f, 162.0f, 172.0f};
// position slider (right of the display), its markers and gap glyphs
constexpr float kPosX = 178.0f, kPosHalfW = 2.0f;
constexpr float kMarkTipX = 174.5f, kMarkBaseX = 168.5f, kMarkHalfH = 3.2f;
constexpr float kGapX = 192.0f;
// phase slider (below the display)
constexpr float kPhaseY = 182.0f, kPhaseHalfH = 2.0f;
// AQ.6: the live layer's parts, each with all it draws (paintLive leaves out those outside the clip). The display's own
// ends where the harmonic rows' section begins; kDispLive is what a moving voice changes of it (its glow is clipped to it).
constexpr Rect kHarmRows{kHarmX0 - 1.0f, kAmpY0 - 1.0f, kHarmX1 + 1.0f, kScrollY + kScrollHalfH + 1.0f};
constexpr Rect kPosColumn{kMarkBaseX - 7.0f, kDisp.y0 - 6.0f, kGapX + 5.0f, kDisp.y1 + 6.0f};
constexpr Rect kPhaseRow{kDisp.x0 - 4.0f, kPhaseY - 7.0f, kDisp.x1 + 4.0f, kPhaseY + 7.0f};
constexpr Rect kDispPart{kDisp.x0 - 10.0f, kDisp.y0, kDisp.x1 + 10.0f, kDisp.y1 + 10.0f};
constexpr Rect kDispLive{kDisp.x0 - 10.0f, kDisp.y0 - 2.0f, kDisp.x1 + 10.0f, kDisp.y1 + 10.0f};
// knobs
constexpr float kKnobY = 212.0f, kKnobR = 12.0f, kKnobTrackW = 3.5f;
constexpr float kKnobX[3] = {38.0f, 89.0f, 140.0f};
constexpr float kKnobReach = kKnobR + kKnobTrackW * 0.5f + 3.0f;  // all a knob draws (its pointer's end) is this near its centre
constexpr float kKnobA0 = 135.0f, kKnobSweep = 270.0f;
constexpr float kGlyphY = 233.0f;
constexpr float kKnob2Y = 256.0f, kCaptionY = 276.5f;  // WT.6: the second knob row (pd / drive / bias), its captions
constexpr float kWarpCellW = 13.0f, kWarpCellY0 = 227.0f, kWarpCellY1 = 239.0f;

constexpr float kFade = 0.08f;  // voices fade in / out (seconds)

// ---- parts ----
enum Part : int32_t {
  kPhasePart = 0,
  kPositionPart = 1,
  kFoldPart = 2,
  kWarpPart = 3,
  kSyncPart = 4,
  kPdPart = 5,     // WT.3 / WT.6: the second knob row (the parts are the params' indices, as above)
  kDrivePart = 6,
  kBiasPart = 7,
  kWarpMode0 = 10,  // + mode
  kModePhase = 20,
  kModeShape = 21,
  kPrevPart = 30,  // WT.7: the selector — ◀, the name bar, ▶, Save
  kNamePart = 31,
  kNextPart = 32,
  kSavePart = 33,
  kHarmAmp = 40,     // the amplitude row
  kHarmPhase = 41,   // the phase row
  kHarmScroll = 42,  // the harmonic view's scrollbar
  kTool0 = 50,       // + tool − 1 (pencil, line, curve, nodes)
  kDrawPart = 60,    // the display in draw mode
  kGridPart = 61,
  kNormPart = 62,
  kDcPart = 63,
  kOsPart = 64,     // TMM.8-fix: the oversampling setting
  kSmoothAmtPart = 65,  // bug-wavetable: the pencil's smoothing, symmetry, the cycle's actions
  kSymPart = 66,
  kSmoothNowPart = 67,
  kInvertPart = 68,
  kReversePart = 69,
  kShiftPart = 70,
  kPrintPart = 71,  // WT.2: print the shaping into the data, reset the shaping controls
  kTiltPart = 74,   // WT.6: the stacked display (a vertical drag tilts it)
  kKeyBase = 1000,  // + keyframe
  kGapBase = 3000,  // + gap
};

Rect modeCell(uint32_t i) noexcept {
  const float x0 = kModeX0 + static_cast<float>(i) * (kCell + kCellGap);
  return {x0, kRowY0, x0 + kCell, kRowY1};
}
Rect toolCell(uint32_t i) noexcept {
  const float x0 = kToolX0 + static_cast<float>(i) * (kToolCell + kCellGap);
  return {x0, kRowY0, x0 + kToolCell, kRowY1};
}
Rect optCell(uint32_t i) noexcept { return {kOptX[i], kOptY0, kOptX[i] + kOptW, kOptY1}; }
constexpr int32_t optPart(uint32_t i) noexcept { return i < kOptSmooth ? kGridPart + static_cast<int32_t>(i) : kSmoothAmtPart + static_cast<int32_t>(i - kOptSmooth); }
Rect warpCell(uint32_t i) noexcept {
  const float total = 3.0f * kWarpCellW + 2.0f * kCellGap;
  const float x0 = kKnobX[1] - total * 0.5f + static_cast<float>(i) * (kWarpCellW + kCellGap);
  return {x0, kWarpCellY0, x0 + kWarpCellW, kWarpCellY1};
}
// WT.4: the BUTTON STACK right of the knob row — outlined buttons, their labels inside: Print (WT.2) on top, the
// oversampling cell (TMM.8-fix) under it. Its own panel section (engine_elements.cpp "wtbuttons") so the Wavetable
// module's panel and every embed of it show it.
constexpr Rect kPrintCell{161.0f, 196.0f, 199.0f, 209.0f};
constexpr Rect kOsCell{161.0f, 211.5f, 199.0f, 224.5f};
constexpr float kButtonText = 8.0f;
constexpr uint32_t kButtonLabels = 7;  // Print, the five oversampling texts, Save (WT.7)
constexpr bool isKnobPart(int32_t p) noexcept { return p >= kFoldPart && p <= kBiasPart; }
// WT.6: a knob's centre: fold / warp / sync in the first row, pd / drive / bias in the second (the same columns).
constexpr Vec2 knobCentre(int32_t p) noexcept {
  return p <= kSyncPart ? Vec2{kKnobX[p - kFoldPart], kKnobY} : Vec2{kKnobX[p - kPdPart], kKnob2Y};
}
// WT.6: the tilt's range above the default view (degrees).
constexpr float kTiltMax = 45.0f;

bool inside(const Rect& r, Vec2 p, float slack = 0.0f) noexcept {
  return p.x >= r.x0 - slack && p.x <= r.x1 + slack && p.y >= r.y0 - slack && p.y <= r.y1 + slack;
}
Vec2 centreOf(const Rect& r) noexcept { return {(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}; }

float posY(float u) noexcept { return kDisp.y1 - u * (kDisp.y1 - kDisp.y0); }
float phaseX(float ph) noexcept { return kDisp.x0 + ph * (kDisp.x1 - kDisp.x0); }
float knobAngle(float t) noexcept { return deg(kKnobA0 + kKnobSweep * t); }
Vec2 polarAt(Vec2 c, float r, float a) noexcept { return {c.x + r * std::cos(a), c.y + r * std::sin(a)}; }

// A frame's place in the display: x0 + φ·w, centre line cy, half-height a (value 1).
struct FrameGeom {
  float x0, w, cy, a;
};

// ---- glyphs (drawn into a cell: centre c, half-width hw, half-height hh) ----
enum class Glyph : uint8_t {
  Sine, Prev, Next, PhaseMode, ShapeMode, Bend, Mirror, PulseWidth, Fold, Sync,
  Pencil, Line, Curve, Normalise, RemoveDc,  // TMM.9 (the grid glyph: gridGlyph)
  Nodes, SmoothNow, Invert, Reverse, Shift    // bug-wavetable (smoothing and symmetry: smoothGlyph, symmetryGlyph)
};

class Glyphs {
public:
  void draw(ui::FacePainter& p, Glyph g, Vec2 c, float hw, float hh, float th, Rgba col) {
    pts_.clear();
    auto at = [&](float x, float y) { pts_.push_back({c.x - hw + 2.0f * hw * x, c.y - hh * y}); };
    switch (g) {
      case Glyph::Sine:
        for (int i = 0; i <= 16; ++i) at(i / 16.0f, std::sin(2.0f * kPi * i / 16.0f));
        break;
      case Glyph::Prev: at(0.7f, 1), at(0.3f, 0), at(0.7f, -1); break;  // WT.7: the selector's arrows
      case Glyph::Next: at(0.3f, 1), at(0.7f, 0), at(0.3f, -1); break;
      case Glyph::PhaseMode: at(0, -1), at(0.5f, 1), at(0.5f, -1), at(1, 1), at(1, -1); break;  // phase ramps, wrapping
      case Glyph::ShapeMode:  // a transfer curve
        for (int i = 0; i <= 12; ++i) {
          const float x = i / 12.0f;
          at(x, std::tanh(2.6f * (2.0f * x - 1.0f)) / std::tanh(2.6f));
        }
        break;
      case Glyph::Bend:
        for (int i = 0; i <= 12; ++i) {
          const float x = i / 12.0f;
          at(x, 2.0f * (x / (0.28f + 0.72f * x)) - 1.0f);
        }
        break;
      case Glyph::Mirror: at(0, -1), at(0.5f, 1), at(1, -1); break;
      case Glyph::PulseWidth: at(0, -1), at(0.12f, -1), at(0.12f, 1), at(0.36f, 1), at(0.36f, -1), at(1, -1); break;
      case Glyph::Fold:
        for (int i = 0; i <= 20; ++i) {
          const float x = i / 20.0f;
          at(x, std::sin(2.4f * std::sin(2.0f * kPi * x)) / std::sin(2.4f > kPi * 0.5f ? 1.0f : 2.4f));
        }
        break;
      case Glyph::Sync: at(0, -1), at(0.4f, 0.6f), at(0.4f, -1), at(0.8f, 0.6f), at(0.8f, -1), at(1, -0.2f); break;
      case Glyph::Pencil: {  // a freehand scribble ending in a dot
        static constexpr float kP[][2] = {{0, -0.2f}, {0.12f, 0.5f}, {0.22f, 0.7f}, {0.32f, 0.1f}, {0.42f, -0.7f},
                                         {0.55f, -0.5f}, {0.66f, 0.4f}, {0.78f, 0.75f}, {0.9f, 0.2f}};
        for (const auto& q : kP) at(q[0], q[1]);
        p.polyline(pts_, th, col);
        p.disc(pts_.back(), th * 1.1f, col);
        return;
      }
      case Glyph::Line:  // two points joined
        at(0.08f, -0.7f), at(0.92f, 0.7f);
        p.polyline(pts_, th, col);
        p.disc(pts_[0], th * 1.25f, col);
        p.disc(pts_[1], th * 1.25f, col);
        return;
      case Glyph::Curve: {  // a smooth S through three points
        for (int i = 0; i <= 16; ++i) {
          const float x = i / 16.0f;
          at(0.06f + 0.88f * x, -0.75f * std::cos(kPi * x));
        }
        p.polyline(pts_, th, col);
        p.disc(pts_[0], th * 1.1f, col);
        p.disc(pts_[8], th * 1.1f, col);
        p.disc(pts_[16], th * 1.1f, col);
        return;
      }
      case Glyph::Normalise:  // a wave touching both rails
        p.line({c.x - hw, c.y - hh}, {c.x + hw, c.y - hh}, th * 0.8f, col);
        p.line({c.x - hw, c.y + hh}, {c.x + hw, c.y + hh}, th * 0.8f, col);
        for (int i = 0; i <= 16; ++i) at(i / 16.0f, 0.9f * std::sin(2.0f * kPi * i / 16.0f));
        break;
      case Glyph::RemoveDc: {  // a wave centred on its (dashed) centre line
        const Vec2 mid[2] = {{c.x - hw, c.y}, {c.x + hw, c.y}};
        p.dashed(mid, th * 0.8f, 1.2f, 1.0f, col);
        for (int i = 0; i <= 16; ++i) at(i / 16.0f, 0.75f * std::sin(2.0f * kPi * i / 16.0f));
        break;
      }
      case Glyph::Nodes: {  // straight and bent segments between dotted nodes
        static constexpr float kN[][2] = {{0.06f, -0.55f}, {0.36f, 0.7f}, {0.64f, -0.25f}, {0.94f, 0.55f}};
        at(kN[0][0], kN[0][1]), at(kN[1][0], kN[1][1]);
        for (int i = 1; i <= 8; ++i) {  // the middle segment bent
          const float u = i / 8.0f;
          at(kN[1][0] + (kN[2][0] - kN[1][0]) * u, kN[1][1] + (kN[2][1] - kN[1][1]) * u * u);
        }
        at(kN[3][0], kN[3][1]);
        p.polyline(pts_, th, col);
        for (const auto& q : kN) p.disc({c.x - hw + 2.0f * hw * q[0], c.y - hh * q[1]}, th * 1.2f, col);
        return;
      }
      case Glyph::SmoothNow: {  // jagged on the left, smooth on the right
        static constexpr float kJ[][2] = {{0.0f, 0.0f}, {0.08f, 0.7f}, {0.16f, -0.5f}, {0.24f, 0.8f}, {0.32f, -0.3f}, {0.4f, 0.5f}};
        for (const auto& q : kJ) at(q[0], q[1]);
        for (int i = 1; i <= 12; ++i) {
          const float x = 0.4f + 0.6f * i / 12.0f;
          at(x, 0.5f * std::cos(kPi * (x - 0.4f) / 0.6f * 1.5f));
        }
        break;
      }
      case Glyph::Invert: {  // a wave over its upside-down copy
        for (int i = 0; i <= 12; ++i) at(i / 12.0f, 0.8f * std::sin(2.0f * kPi * i / 12.0f));
        p.polyline(pts_, th, col);
        pts_.clear();
        for (int i = 0; i <= 12; ++i) at(i / 12.0f, -0.8f * std::sin(2.0f * kPi * i / 12.0f));
        p.polyline(pts_, th * 0.7f, ui::mulAlpha(col, 0.55f));
        return;
      }
      case Glyph::Reverse: {  // a ramp and a double-headed arrow below it
        at(0.1f, 0.0f), at(0.9f, 0.9f), at(0.9f, 0.0f);
        p.polyline(pts_, th, col);
        const float y = c.y + hh * 0.65f, x0 = c.x - hw * 0.9f, x1 = c.x + hw * 0.9f, a = hh * 0.35f;
        p.line({x0, y}, {x1, y}, th * 0.9f, col);
        p.line({x0, y}, {x0 + a, y - a}, th * 0.9f, col);
        p.line({x0, y}, {x0 + a, y + a}, th * 0.9f, col);
        p.line({x1, y}, {x1 - a, y - a}, th * 0.9f, col);
        p.line({x1, y}, {x1 - a, y + a}, th * 0.9f, col);
        return;
      }
      case Glyph::Shift: {  // a wave with an arrow head at its right end
        for (int i = 0; i <= 12; ++i) at(0.75f * i / 12.0f, 0.7f * std::sin(2.0f * kPi * i / 12.0f));
        at(1.0f, 0.0f);
        p.polyline(pts_, th, col);
        const Vec2 tip = pts_.back();
        p.line(tip, {tip.x - hw * 0.35f, tip.y - hh * 0.4f}, th, col);
        p.line(tip, {tip.x - hw * 0.35f, tip.y + hh * 0.4f}, th, col);
        return;
      }
    }
    p.polyline(pts_, th, col);
  }
  // bug-wavetable: the pencil's smoothing — off: a jagged scribble; on: a smooth hump over 1 … 3 level ticks.
  void smoothGlyph(ui::FacePainter& p, Vec2 c, float hw, float hh, float th, uint32_t level, Rgba col) {
    pts_.clear();
    auto at = [&](float x, float y) { pts_.push_back({c.x - hw + 2.0f * hw * x, c.y - hh * y}); };
    if (level == 0) {
      static constexpr float kJ[][2] = {{0.0f, -0.3f}, {0.15f, 0.5f}, {0.3f, -0.1f}, {0.45f, 0.8f}, {0.6f, 0.1f}, {0.75f, 0.6f}, {0.9f, -0.2f}, {1.0f, 0.2f}};
      for (const auto& q : kJ) at(q[0], q[1]);
      p.polyline(pts_, th, col);
      return;
    }
    for (int i = 0; i <= 12; ++i) at(i / 12.0f, 0.9f * std::sin(kPi * i / 12.0f) - 0.2f);
    p.polyline(pts_, th, col);
    for (uint32_t k = 0; k < level; ++k) {
      const float x = c.x + (static_cast<float>(k) - 0.5f * static_cast<float>(level - 1)) * hw * 0.55f;
      p.disc({x, c.y + hh * 0.78f}, th * 0.75f, col);
    }
  }
  // bug-wavetable: symmetry — off: one stroke left of a dashed centre; mirror: the stroke and its mirror image;
  // half-wave: a hump up on the left and the same hump down on the right.
  void symmetryGlyph(ui::FacePainter& p, Vec2 c, float hw, float hh, float th, wt::Symmetry s, Rgba col) {
    const Vec2 mid[2] = {{c.x, c.y - hh}, {c.x, c.y + hh}};
    p.dashed(mid, th * 0.7f, 1.0f, 1.0f, col);
    pts_.clear();
    auto at = [&](float x, float y) { pts_.push_back({c.x - hw + 2.0f * hw * x, c.y - hh * y}); };
    for (int i = 0; i <= 8; ++i) at(0.45f * i / 8.0f, 0.8f * std::sin(kPi * i / 8.0f) * (1.0f - 0.6f * i / 8.0f));
    p.polyline(pts_, th, col);
    if (s == wt::Symmetry::Off) return;
    for (Vec2& q : pts_) {
      const float dx = q.x - c.x;
      q.x = s == wt::Symmetry::Mirror ? c.x - dx : q.x + hw * 1.1f;
      if (s == wt::Symmetry::HalfWave) q.y = 2.0f * c.y - q.y;
    }
    p.polyline(pts_, th, col);
  }
  // The snap grid's glyph: a box with 1 / 2 / 3 / 4 inner lines each way (off: a plain box with one).
  static void gridGlyph(ui::FacePainter& p, Vec2 c, float hw, float hh, float th, uint32_t grid, Rgba col) {
    const int n = grid == 0 ? 1 : (grid <= 8 ? 2 : (grid <= 16 ? 3 : 4));
    const float x0 = c.x - hw, x1 = c.x + hw, y0 = c.y - hh, y1 = c.y + hh;
    for (int i = 0; i <= n + 1; ++i) {
      const float t = static_cast<float>(i) / static_cast<float>(n + 1);
      const float w = (i == 0 || i == n + 1) ? th : th * 0.7f;
      p.line({x0 + t * (x1 - x0), y0}, {x0 + t * (x1 - x0), y1}, w, col);
      p.line({x0, y0 + t * (y1 - y0)}, {x1, y0 + t * (y1 - y0)}, w, col);
    }
  }

private:
  std::vector<Vec2> pts_;
};

class WavetableFace final : public MetaFace {
public:
  explicit WavetableFace(const meta::Type& t) : MetaFace(t) {
    curve_.reserve(wt::kPoints + 1);
    blend_.resize(wt::kPoints + 1);
    shown_.reserve(2 * kMaxVoices);
  }

  Vec2 worldSize() const noexcept override { return {kW, kH}; }
  FaceShape shape() const noexcept override { return {false, {}, kRadius}; }  // TX.orbit-ports

  // Inputs on the left edge: x by the mode switch (the sketch), pos beside the display; a wired param's pin by its
  // control (phase by the phase slider, position level with the display, the knobs' by the knob row).
  float inputY(size_t i, size_t n) const noexcept override {
    if (n != type().inputs.size() + type().params.size()) return MetaFace::inputY(i, n);
    static constexpr float kY[] = {24.0f, 140.0f, kPhaseY, 112.0f, 205.0f, 219.0f, 233.0f};
    return i < std::size(kY) ? kY[i] : MetaFace::inputY(i, n);
  }
  // The output leaves the display's row at the right edge, past the position slider.
  float outputY(size_t, size_t) const noexcept override { return (kDisp.y0 + kDisp.y1) * 0.5f; }

  // ---- static layers: body, tracks, frame + glyphs (shared by the type); this instance's stacked frames (or, in
  // draw mode, the drawing grid), the edited keyframe's harmonic bars (amplitude, phase) and the harmonic view's slots
  // — data and view state, not values: drawn once into tiles, not per frame ----
  uint32_t staticLayerCount() const noexcept override { return 8; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    switch (layer) {
      case 0: return th.face.body;
      case 1: return th.face.track;
      case 2: return th.face.frame;
      case 3: return th.face.tick;
      case 4: return th.face.track;  // the harmonic slots (under the bars)
      case 5: return th.face.value;
      case 7: return th.face.ink;  // TMM.13-fix2: the glyphs, lifted off the frame's grey (2.57:1 -> 5.1:1)
      default: return th.face.handle;
    }
  }
  uint64_t staticKey(uint32_t layer) const override {
    if (layer < 3 || layer == 7) return 0;
    refresh();
    const uint64_t view = (static_cast<uint64_t>(hFirst_) << 20) ^ (static_cast<uint64_t>(hCount_) << 8);
    switch (layer) {
      case 3:
        return tool_ != wt::Tool::None ? (0xC2B2AE3D27D4EB4Full ^ (static_cast<uint64_t>(grid_) + 1)) | 1u
                                       : mix(dispKey(), std::bit_cast<uint32_t>(tilt_)) | 1u;  // WT.6: the tilt
      case 4: return (view * 0x2545F4914F6CDD1Dull) | 1u;
      case 5: return (targetKey_ ^ view ^ (alt_ ? 0x9E3779B97F4A7C15ull : 0u)) | 1u;
      default: return (targetKey_ ^ view ^ 0x5851F42D4C957F2Dull) | 1u;
    }
  }

  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rgba w = ui::rgba(255, 255, 255);
    switch (layer) {
      case 0: p.roundedRect({1.0f, 1.0f, kW - 1.0f, kH - 1.0f}, kRadius, w); return;
      case 1: paintTracks(p, w); return;
      case 2: paintFrame(p, w); return;
      case 3:
        if (tool_ != wt::Tool::None) paintGrid(p);
        else paintStack(p);
        return;
      case 4: paintSlots(p); return;
      case 7: paintGlyphs(p, w); return;
      case 5:
      default: paintHarmonics(p, layer == 5); return;
    }
  }

  void paintLive(ui::FacePainter& p, const FaceEnv& env) override {
    ghostPass_ = env.ghost;  // (reset at the end of the paint: every other path reads the solid display)
    refresh();
    followHeard();  // TMM.16 (also on every voice poll: a new table wakes the face like a record)
    const ui::Theme& th = *env.theme;
    const double now = clockNow();
    // AQ.6: only the parts that meet the clip (each rect holds all its part draws). A panel shows the face as five
    // sections, each painting it under its own clip, and a sounding note damages the display alone: every section used to
    // draw the whole face, four times a frame, ten times under modulation (the ghosts).
    if (!env.ghost) {  // (nothing modulation moves: a ghost pass drew them twice)
      paintCells(p, th);
      if (p.meetsClip(kHarmRows)) paintHarmonicLive(p, th);
    }
    if (p.meetsClip(kPosColumn)) paintPosition(p, env);
    if (p.meetsClip(kPhaseRow)) paintPhase(p, env);
    paintKnobs(p, env);
    if (p.meetsClip(kDispPart) || p.meetsClip(kPhaseRow)) {  // (the voices' ticks are on the phase row)
      if (tool_ != wt::Tool::None) paintDrawMode(p, th);
      else paintDisplay(p, env, now);
    }
    if (!env.ghost) paintOutputLead(p, env);
    // The selection / hover ring.
    const Rgba ring = env.selected ? th.circuit.selected : (env.hovered && hovered_ == kFrame ? th.circuit.hover : 0);
    outline(p, 0.75f, env.selected ? 1.75f : 1.25f, ring);
    paintDepthArcs(p, env);  // MD.2: the focused cables' ranges round the knobs, beside the sliders
    ghostPass_ = false;
  }

  // What the voices move: the display (their glow is clipped to it) and their ticks on the phase row. (The cells, Print
  // and the oversampling among them, change with the document or the pointer: the host repaints the face then.)
  void liveRects(std::vector<Rect>& out) const override {
    out.push_back(kDispLive);
    out.push_back(kPhaseRow);
  }
  void sectionLiveRects(std::vector<Rect>& out) const override {
    liveRects(out);
    if (typing_) out.push_back(kNameCell);  // WT.7: the name's caret
  }

  // AQ.6: a ghost is the display's (its curve follows every param) and the moved control's own.
  void ghostParts(std::vector<Rect>& out) const override {
    bool any = false;
    for (size_t i = 0; i < type().params.size(); ++i) {
      if (!target().ghostPosition(i)) continue;
      any = true;
      if (i >= static_cast<size_t>(kFoldPart) && i <= static_cast<size_t>(kBiasPart)) {
        // (a knob's travel leaves the quarter under it free: the warp modes' cells there are another section's)
        const Vec2 c = knobCentre(static_cast<int32_t>(i));
        out.push_back({c.x - kKnobReach, c.y - kKnobReach, c.x + kKnobReach, c.y + kKnobReach * 0.75f});
      } else if (const std::optional<Rect> r = paramRect(i)) {
        out.push_back({r->x0 - 3.0f, r->y0 - 3.0f, r->x1 + 3.0f, r->y1 + 3.0f});
      }
    }
    if (any) out.push_back(kDispPart);
  }

  bool animating() const noexcept override { return voiceCount_ > 0 || !shown_.empty(); }

  // ---- interaction ----
  // Exact hits first; only where nothing is hit are the targets widened (at small zooms a few device px must still hit
  // a control, but a widened target must never shadow its exactly hit neighbour).
  int32_t hitTest(Vec2 l, float ppu) const noexcept override {
    if (l.x < 0.0f || l.y < 0.0f || l.x > kW || l.y > kH) return kNone;
    refresh();  // the keyframes may have changed since the last paint (undo, another view)
    if (const int32_t d = depthHit(l, ppu); d != kNone) return d;  // MD.2: a depth arc first
    const int32_t exact = hitAt(l, 0.0f);
    if (exact != kFrame) return exact;
    const float slack = std::min(12.0f, std::max(0.0f, 6.0f / std::max(ppu, 1e-6f) - 3.0f));
    return slack > 0.0f ? hitAt(l, slack) : kFrame;
  }

  int32_t hitAt(Vec2 l, float slack) const noexcept {
    const meta::WavetableData& d = model_.data();
    // Keyframe markers (the nearest within reach), then the position track, then the gap glyphs.
    if (l.x >= kMarkBaseX - 2.0f - slack && l.x <= kMarkTipX + 0.5f && l.y >= kDisp.y0 - 5.0f && l.y <= kDisp.y1 + 5.0f) {
      int32_t best = -1;
      float bestD = kMarkHalfH + 1.5f + slack;
      for (size_t k = 0; k < d.keyframes.size(); ++k) {
        const float dy = std::fabs(l.y - posY(d.keyframes[k].position));
        if (dy <= bestD) {
          bestD = dy;
          best = static_cast<int32_t>(k);
        }
      }
      if (best >= 0) return kKeyBase + best;
    }
    if (l.x >= kPosX - 5.0f - slack * 0.5f && l.x <= kPosX + 6.0f + slack * 0.5f && l.y >= kDisp.y0 - 3.0f && l.y <= kDisp.y1 + 3.0f)
      return kPositionPart;
    if (l.x > kPosX + 6.0f && l.x <= kW - 2.0f)
      for (size_t g = 0; g + 1 < d.keyframes.size(); ++g)
        if (gapShown(g) && std::fabs(l.y - gapY(g)) <= 4.5f + slack) return kGapBase + static_cast<int32_t>(g);
    if (l.y >= kPhaseY - 5.0f - slack && l.y <= kPhaseY + 5.0f + slack && l.x >= kDisp.x0 - 2.0f && l.x <= kDisp.x1 + 2.0f)
      return kPhasePart;
    for (int32_t k = kFoldPart; k <= kBiasPart; ++k) {  // WT.6: both rows
      const Vec2 c = knobCentre(k);
      const float dx = l.x - c.x, dy = l.y - c.y;
      if (dx * dx + dy * dy <= (kKnobR + 4.0f + slack) * (kKnobR + 4.0f + slack)) return k;
    }
    for (uint32_t i = 0; i < 3; ++i)
      if (inside(warpCell(i), l, slack * 0.5f)) return kWarpMode0 + static_cast<int32_t>(i);
    for (uint32_t i = 0; i < 2; ++i)
      if (inside(modeCell(i), l, slack * 0.5f)) return kModePhase + static_cast<int32_t>(i);
    if (inside(kOsCell, l, slack * 0.5f)) return kOsPart;
    if (inside(kPrintCell, l, slack * 0.5f)) return kPrintPart;
    if (inside(kNameCell, l, slack * 0.25f)) return kNamePart;  // WT.7: the selector
    if (inside(kPrevCell, l, slack * 0.25f)) return kPrevPart;
    if (inside(kNextCell, l, slack * 0.25f)) return kNextPart;
    if (inside(kSaveCell, l, slack * 0.25f)) return kSavePart;
    for (uint32_t i = 0; i < kToolCount; ++i)
      if (inside(toolCell(i), l, slack * 0.5f)) return kTool0 + static_cast<int32_t>(i);
    if (l.x >= kHarmX0 - 1.0f && l.x <= kHarmX1 + 1.0f) {
      if (l.y >= kAmpY0 - 1.5f && l.y <= 0.5f * (kAmpY1 + kPhY0)) return kHarmAmp;
      if (l.y > 0.5f * (kAmpY1 + kPhY0) && l.y <= kPhY1 + 0.9f) return kHarmPhase;
      if (l.y > kPhY1 + 0.9f && l.y <= kScrollY + 1.8f) return kHarmScroll;
    }
    if (tool_ != wt::Tool::None) {
      for (uint32_t i = 0; i < kOptCount; ++i)
        if (optShown(i) && inside(optCell(i), l, slack * 0.5f)) return optPart(i);
      if (inside(kDisp, l, 2.0f)) return kDrawPart;
    } else if (inside(kDisp, l)) {
      return kTiltPart;  // WT.6
    }
    return kFrame;
  }
  // bug-wavetable: the smoothing cell is the pencil's, symmetry the strokes' (not the node tool's).
  bool optShown(uint32_t i) const noexcept {
    if (i == kOptSmooth) return tool_ == wt::Tool::Pencil;
    if (i == kOptSym) return tool_ != wt::Tool::Nodes;
    return true;
  }

  bool onPointer(const FacePointer& e) override {
    using K = FacePointer::Kind;
    if (depthPointer(e)) return true;  // MD.2
    if (typing_ && e.kind != K::Down && typed_.selecting() && typed_.pointer(e)) return true;  // WT.7: selecting the name
    switch (e.kind) {
      case K::Down: return down(e);
      case K::Move: return move(e);
      case K::Up: {
        if (drag_ == kNone) return false;
        if (begun_) target().end();
        if (reorder_) finishReorder();  // WT.6
        drag_ = kNone;
        begun_ = false;
        nodeDrag_ = NodeGrab::None;
        return true;
      }
      case K::Wheel: return wheel(e);
      case K::Leave: return false;
    }
    return false;
  }

  bool dragging() const noexcept override { return drag_ != kNone || depthDragging() || typed_.selecting(); }
  void cancelDrag() override {
    cancelDepthDrag();
    if (drag_ != kNone && begun_) target().cancel();
    reorder_ = false;
    drag_ = kNone;
    begun_ = false;
    nodeDrag_ = NodeGrab::None;
  }

  bool onKey(const ui::KeyEvent& e) override {
    if (typing_ && e.down) {  // WT.7: the name being saved holds the keys
      if (e.key == ui::key::kEscape) cancelSave();
      else if (e.key == ui::key::kReturn) commitSave();
      else (void)typed_.key(e, FaceTypeIn::clipboardOf(host_ != nullptr ? host_->hostWidget() : nullptr));
      wakeTyping();
      return true;
    }
    if (!e.down || !keyFocus_) return false;
    if ((e.mods & ui::mod::kChordMask) != ui::mod::kNone) return false;
    if (e.key == ui::key::kEscape && tool_ != wt::Tool::None && drag_ == kNone) {  // leave draw mode
      tool_ = wt::Tool::None;
      return true;
    }
    if ((e.key == ui::key::kDelete || e.key == ui::key::kBackspace) && !markerFocus_ && tool_ == wt::Tool::Nodes &&
        drag_ == kNone) {  // bug-wavetable: Delete removes the selected node
      ensureNodes();
      if (nodeSel_ > 0 && nodeSel_ < static_cast<int32_t>(nodes_.segments)) removeNode(static_cast<uint32_t>(nodeSel_));
      return true;
    }
    if (!markerFocus_ || (e.key != ui::key::kDelete && e.key != ui::key::kBackspace)) return false;
    refresh();
    if (!model_.ok() || !target().editable()) return false;
    deleteKeyframe(static_cast<size_t>(std::max(selected_, 0)));
    return true;
  }
  // Removes keyframe k (Delete, WT.6: a double-click on its marker) — never the last one. One undo step.
  void deleteKeyframe(size_t k) {
    const meta::WavetableData& d = model_.data();
    if (!model_.ok() || !target().editable()) return;
    if (d.keyframes.size() <= 1) {
      target().notice("A wavetable keeps at least one keyframe");
      return;
    }
    meta::WavetableData n = d;
    k = std::min<size_t>(k, n.keyframes.size() - 1);
    n.keyframes.erase(n.keyframes.begin() + static_cast<std::ptrdiff_t>(k));
    if (!n.gaps.empty()) {
      // The gaps either side of it become one, which keeps the earlier one's mode (the ends: their only gap goes).
      n.gaps.resize(d.keyframes.size() - 1, dsp::GapMode::Spectral);
      const size_t g = k == 0 ? 0 : (k + 1 == d.keyframes.size() ? k - 1 : k);
      n.gaps.erase(n.gaps.begin() + static_cast<std::ptrdiff_t>(g));
    }
    selected_ = static_cast<int32_t>(std::min(k, n.keyframes.size() - 1));
    commitData("Delete Keyframe", n);
  }
  // WT.6: a marker dragged past a neighbour: where keyframe k's cycle lands for a pointer at table position u — the
  // number of the other keyframes below u (the order with k taken out).
  static size_t reorderSlot(const meta::WavetableData& d, size_t k, float u) noexcept {
    size_t j = 0;
    for (size_t i = 0; i < d.keyframes.size(); ++i)
      if (i != k && d.keyframes[i].position < u) ++j;
    return j;
  }
  // The data with keyframe k's cycle (and nodes) moved to slot j: the cycles change places, the positions and the gaps
  // stay where they are.
  static meta::WavetableData reordered(const meta::WavetableData& d, size_t k, size_t j) {
    meta::WavetableData n = d;
    std::vector<size_t> order(d.keyframes.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    order.erase(order.begin() + static_cast<std::ptrdiff_t>(k));
    order.insert(order.begin() + static_cast<std::ptrdiff_t>(j), k);
    for (size_t i = 0; i < order.size(); ++i) {
      n.keyframes[i].cycle = d.keyframes[order[i]].cycle;
      n.keyframes[i].nodes = d.keyframes[order[i]].nodes;
    }
    return n;
  }
  void finishReorder() {
    reorder_ = false;
    const size_t k = static_cast<size_t>(drag_ - kKeyBase);
    if (reorderTo_ == k || !target().editable()) return;
    selected_ = static_cast<int32_t>(reorderTo_);
    commitData("Reorder Keyframes", reordered(reorderBase_, k, reorderTo_));
  }

  ui::Cursor cursor(int32_t part) const noexcept override {
    if (isDepthPart(part))  // MD.2: an arc drags as its control does
      return (part - kDepthPart) / kDepthStride == kPhasePart ? ui::Cursor::ResizeEW : ui::Cursor::ResizeNS;
    if (part == kPhasePart) return ui::Cursor::ResizeEW;
    if (part == kPositionPart || (part >= kKeyBase && part < kGapBase) || isKnobPart(part) || part == kTiltPart)
      return ui::Cursor::ResizeNS;
    if (part == kDrawPart && tool_ == wt::Tool::Nodes) {
      const NodeGrab k = nodeDrag_ != NodeGrab::None ? nodeDrag_ : nodeHoverKind_;
      if (k == NodeGrab::Point) return ui::Cursor::Move;
      if (k == NodeGrab::Bend) return ui::Cursor::ResizeNS;
    }
    if (part == kHarmAmp || part == kHarmPhase || part == kDrawPart) return ui::Cursor::Crosshair;
    if (part == kHarmScroll) return ui::Cursor::ResizeEW;
    if (part >= kWarpMode0) return ui::Cursor::Pointer;  // switches, shapes, tools, options, gap glyphs
    return ui::Cursor::Inherit;
  }

  void describe(int32_t part, std::string& title, std::string& body) const override;

  // TMM.10: where each param's control sits (the parts kPhasePart … kSyncPart are the params' indices).
  std::optional<Rect> paramRect(size_t param) const noexcept override {
    switch (static_cast<int32_t>(param)) {
      case kPhasePart: return Rect{kDisp.x0, kPhaseY - 5.0f, kDisp.x1, kPhaseY + 5.0f};
      case kPositionPart: return Rect{kPosX - 5.0f, kDisp.y0, kPosX + 5.0f, kDisp.y1};
      case kFoldPart:
      case kWarpPart:
      case kSyncPart:
      case kPdPart:
      case kDrivePart:
      case kBiasPart: {
        const Vec2 c = knobCentre(static_cast<int32_t>(param));
        return Rect{c.x - kKnobR - 2.0f, c.y - kKnobR - 2.0f, c.x + kKnobR + 2.0f, c.y + kKnobR + 2.0f};
      }
      default: return std::nullopt;
    }
  }

  // TX.mod-all: a knob's centre (its rim at kKnobR), the phase and position sliders' handles where they are now.
  std::optional<ControlAnchor> controlAnchor(std::string_view name) const override {
    const int32_t k = type().paramIndex(name);
    switch (k) {
      case static_cast<int32_t>(meta::kWtPhase): {
        const double v = param(meta::kWtPhase);
        return ControlAnchor{{phaseX(static_cast<float>(v - std::floor(v))), kPhaseY}, 3.0f};
      }
      case static_cast<int32_t>(meta::kWtPosition):
        return ControlAnchor{{kPosX, posY(std::clamp(static_cast<float>(param(meta::kWtPosition)), 0.0f, 1.0f))}, 3.0f};
      case static_cast<int32_t>(meta::kWtFold):
      case static_cast<int32_t>(meta::kWtWarp):
      case static_cast<int32_t>(meta::kWtSync):
      case static_cast<int32_t>(meta::kWtPd):  // WT.6: the second row
      case static_cast<int32_t>(meta::kWtDrive):
      case static_cast<int32_t>(meta::kWtBias):
        return ControlAnchor{knobCentre(k), kKnobR};
      default: return std::nullopt;
    }
  }

protected:
  bool voicesPolled(bool changed) override;
  // MD.2: the knobs' arcs round their tracks; the phase slider's bands under it, the position slider's right of it (the
  // drags' laws: 60 units for a knob, the slider's length, never less than 150 px).
  std::optional<DepthTrack> depthTrack(size_t p) const override {
    switch (static_cast<int32_t>(p)) {
      case kPhasePart:
        return DepthTrack::linear({kDisp.x0, kPhaseY}, {kDisp.x1, kPhaseY}, {0.0f, 1.0f}, kPhaseHalfH + 4.0f, 150.0f);
      case kPositionPart:
        return DepthTrack::linear({kPosX, kDisp.y1}, {kPosX, kDisp.y0}, {1.0f, 0.0f}, kPosHalfW + 3.5f, 150.0f);
      case kFoldPart:
      case kWarpPart:
      case kSyncPart:
      case kPdPart:  // WT.6: the second row, alike
      case kDrivePart:
      case kBiasPart: {
        DepthTrack t = DepthTrack::rotary(knobCentre(static_cast<int32_t>(p)), kKnobR + kKnobTrackW * 0.5f + 3.0f,
                                          deg(kKnobA0), deg(kKnobSweep), 150.0f);
        t.dragUnits = 60.0f;
        return t;
      }
      default: return std::nullopt;
    }
  }

private:
  // ---- state from the target ----
  double param(uint32_t i) const { return target().value(i); }
  void refresh() const {
    wt::Bake b;
    b.fold = static_cast<float>(param(meta::kWtFold));
    b.warp = static_cast<float>(param(meta::kWtWarp));
    b.sync = static_cast<float>(param(meta::kWtSync));
    b.pd = static_cast<float>(param(meta::kWtPd));  // WT.3
    b.drive = static_cast<float>(param(meta::kWtDrive));
    b.bias = static_cast<float>(param(meta::kWtBias));
    b.warpMode = static_cast<uint32_t>(std::clamp(std::round(target().setting(meta::kWtWarpMode)), 0.0, 2.0));
    (void)model_.update(target().data(), b);
    const meta::WavetableData& d = model_.data();
    const auto n = static_cast<int32_t>(d.keyframes.size());
    selected_ = std::clamp(selected_, 0, std::max(n - 1, 0));
    // The edited keyframe: the selected one, or (after a position drag) the one at the position — none there: the
    // blended frame at the position, which the first edit turns into a keyframe.
    virtual_ = false;
    if (atPosition_ && model_.ok() && n > 1) {
      const float u = std::clamp(static_cast<float>(param(meta::kWtPosition)), 0.0f, 1.0f);
      const float tol = 0.5f / static_cast<float>(std::max<uint32_t>(model_.frames(), 2) - 1);
      int32_t best = -1;
      float bestD = tol;
      for (int32_t k = 0; k < n; ++k) {
        const float dk = std::fabs(d.keyframes[static_cast<size_t>(k)].position - u);
        if (dk <= bestD) {
          bestD = dk;
          best = k;
        }
      }
      if (best >= 0) selected_ = best;
      else virtual_ = true;
    }
    // Its cycle and spectrum (recomputed only when it changed: a data edit, another keyframe, another position).
    uint64_t key = mix(0x84222325CBF29CE4ull, reinterpret_cast<uintptr_t>(model_.dataPtr().get()));
    key = mix(key, static_cast<uint64_t>(selected_) + (virtual_ ? 1ull << 40 : 0ull));
    if (virtual_) key = mix(key, std::bit_cast<uint32_t>(static_cast<float>(param(meta::kWtPosition))));
    key |= 1u;
    if (key != targetKey_) {
      targetKey_ = key;
      if (virtual_) targetCycle_ = model_.sourceCycle(std::clamp(static_cast<float>(param(meta::kWtPosition)), 0.0f, 1.0f));
      else targetCycle_ = d.keyframes[static_cast<size_t>(selected_)].cycle;
      targetCycle_.resize(wt::kCycleLen, 0.0f);
      wt::cycleSpectrum(targetCycle_, targetSpec_);
    }
  }
  static uint64_t mix(uint64_t h, uint64_t v) noexcept { return (h ^ v) * 0x100000001B3ull ^ (v >> 29); }

  // ---- what is displayed as the table (TMM.16) ----
  // With an engine (the app binds a reader that knows the instance's slot), the frames come from the table the audio
  // side plays (wt::Heard): the level the lowest sounding voice reads (level 0 when none sounds), the live path's
  // controls applied on top. Without one (the circuit viewer, a standalone file, tests without a link), the face's own
  // Model renders them from the state.
  // BR.AM: the ghost pass (bug-mod-ghost: the target reads the modulated values) has its own Heard. Sharing one, the
  // ghost's controls and the knob's alternated in every pass of every frame (≈ 10 a frame: a pass per damage rect,
  // ghost and solid), and each switch reshaped the whole stack for the gain: 70 ms a frame. The ghost draws only the
  // sounding frame (no stack, no voices) at the solid display's gain, so it reads one curve per modulation step.
  wt::Heard& hd() const noexcept { return ghostPass_ ? ghostHeard_ : heard_; }
  void followHeard() const {
    wt::Heard& heard = hd();
    VoiceTapReader* rd = voices();
    if (rd == nullptr) {
      if (heard.active()) (void)heard.update(nullptr, 0, {});
      return;
    }
    HeardTable h = rd->heardTable();
    if (!h.table) {
      if (heard.active()) (void)heard.update(nullptr, 0, {});
      return;
    }
    swept_ = meta::wavetableSwept(h.modulated) >= 0;
    uint32_t level = 0;
    {
      float inc = 0.0f;  // the lowest sounding voice's increment (the richest level heard)
      for (uint32_t i = 0; i < voiceCount_; ++i)
        if (voiceBuf_[i].increment > 0.0f && (inc == 0.0f || voiceBuf_[i].increment < inc)) inc = voiceBuf_[i].increment;
      level = inc > 0.0f ? dsp::frameTableLevel(h.table->view(), inc) : 0u;
    }
    wt::Bake live;
    uint8_t liveBits = 0;
    if (std::any_of(h.modulated.begin(), h.modulated.end(), [](uint8_t m) { return m != 0; })) {
      std::array<double, 3> settings{};
      for (size_t i = 0; i < settings.size() && i < type().settings.size(); ++i) settings[i] = target().setting(i);
      liveBits = meta::wavetableLiveControls(settings, h.modulated);
    }
    if (liveBits & meta::kWtLiveFold) live.fold = static_cast<float>(param(meta::kWtFold));
    if (liveBits & meta::kWtLiveWarp) live.warp = static_cast<float>(param(meta::kWtWarp));
    if (liveBits & meta::kWtLiveSync) live.sync = static_cast<float>(param(meta::kWtSync));
    if (liveBits & meta::kWtLivePd) live.pd = static_cast<float>(param(meta::kWtPd));  // WT.3
    if (liveBits & meta::kWtLiveDrive) live.drive = static_cast<float>(param(meta::kWtDrive));
    if (liveBits & meta::kWtLiveBias) live.bias = static_cast<float>(param(meta::kWtBias));
    live.warpMode = live.warp != 0.0f ? static_cast<uint32_t>(std::clamp(std::round(target().setting(meta::kWtWarpMode)), 0.0, 2.0)) : 0u;
    // AQ.6: whether a control is in the table itself (each of its levels then has its own shape).
    static constexpr std::pair<uint8_t, uint32_t> kShapes[] = {{meta::kWtLiveFold, meta::kWtFold}, {meta::kWtLiveWarp, meta::kWtWarp},
                                                             {meta::kWtLiveSync, meta::kWtSync}, {meta::kWtLivePd, meta::kWtPd},
                                                             {meta::kWtLiveDrive, meta::kWtDrive}, {meta::kWtLiveBias, meta::kWtBias}};
    const bool baked = std::any_of(std::begin(kShapes), std::end(kShapes),
                                   [&](const auto& c) { return (liveBits & c.first) == 0 && param(c.second) != 0.0; });
    (void)heard.update(std::move(h.table), level, live, baked);
  }
  // Where voice `v` reads the table drawn. AQ.11: a swept table's voices report the driven control (the position along
  // the table they play); on the one drawn here they all read at the Position.
  float voiceU(const FaceVoice& v) const {
    return std::clamp(swept_ ? static_cast<float>(param(meta::kWtPosition)) : v.position, 0.0f, 1.0f);
  }
  uint32_t dispFrames() const noexcept { return hd().active() ? hd().frames() : model_.frames(); }
  std::span<const float> dispFrame(uint32_t d) const { return hd().active() ? hd().frame(d) : model_.frame(d); }
  float dispGain() const { return heard_.active() ? heard_.gain() : model_.gain(); }  // (the ghost too: the solid's)
  uint64_t dispKey() const noexcept { return hd().active() ? hd().key() : model_.key(); }            // the stack's
  uint64_t dispSoundKey() const noexcept { return hd().active() ? hd().soundKey() : model_.key(); }  // the sounding frame's
  void dispSounding(float u, std::span<float> out) const {
    if (hd().active()) hd().sounding(u, out);
    else model_.sounding(u, out);
  }
  // TMM.13-fix2 (MM review H5): sound_ = the sounding frame at u, recomputed only when u or what is displayed changed
  // (dispSoundKey): a repaint that only moves the face (a pan) no longer interpolates 1025 samples per face.
  void soundingAt(float u) {
    const uint64_t key = dispSoundKey();
    if (soundValid_ && soundU_ == u && soundKey_ == key) return;
    dispSounding(u, sound_);
    soundValid_ = true;
    soundU_ = u;
    soundKey_ = key;
  }
  float dispSoundAt(float u, float ph) const { return hd().active() ? hd().soundAt(u, ph) : model_.soundAt(u, ph); }
  void dispBlended(float u, std::span<float> out) const {
    if (hd().active()) hd().blended(u, out);
    else model_.blended(u, out);
  }

  // ---- the harmonic view ----
  float barPitch() const noexcept { return (kHarmX1 - kHarmX0) / static_cast<float>(hCount_); }
  float barX(uint32_t h) const noexcept { return kHarmX0 + barPitch() * static_cast<float>(h - hFirst_); }
  uint32_t barAt(float x) const noexcept {
    const float f = std::floor((x - kHarmX0) / barPitch());
    const auto i = static_cast<int64_t>(std::clamp(f, 0.0f, static_cast<float>(hCount_ - 1)));
    return std::min<uint32_t>(hFirst_ + static_cast<uint32_t>(i), wt::kHarmonicCount - 1);
  }
  void setView(int64_t first, int64_t count) const noexcept {
    hCount_ = static_cast<uint32_t>(std::clamp<int64_t>(count, kMinBars, wt::kHarmonicCount));
    hFirst_ = static_cast<uint32_t>(std::clamp<int64_t>(first, 0, wt::kHarmonicCount - hCount_));
  }
  // A row value at local y: amplitude 0 … 1 (bar height), or phase −π … π.
  static float ampAt(float y) noexcept { return std::clamp((kAmpY1 - 0.5f - y) / (kAmpY1 - kAmpY0 - 1.0f), 0.0f, 1.0f); }
  static float phaseAt(float y) noexcept {
    const float mid = (kPhY0 + kPhY1) * 0.5f, half = (kPhY1 - kPhY0) * 0.5f - 0.5f;
    return std::clamp((mid - y) / half, -1.0f, 1.0f) * kPi;
  }
  // The displayed bar height (0 … 1) of an amplitude: linear, or with Alt in dB (−60 … 0).
  float barHeight(float amp) const noexcept {
    if (!alt_) return std::min(amp, 1.0f);
    if (amp <= 1e-3f) return 0.0f;
    return std::clamp((20.0f * std::log10(amp) + 60.0f) / 60.0f, 0.0f, 1.0f);
  }

  // ---- draw mode ----
  static Vec2 drawPoint(float x, float v) noexcept { return {kDrawX0 + kDrawW * x, kDrawCy - kDrawA * v}; }
  static void drawCoords(Vec2 l, float& x, float& v) noexcept {
    x = (l.x - kDrawX0) / kDrawW;
    v = (kDrawCy - l.y) / kDrawA;
  }
  float travel(int32_t part) const {
    const meta::ParamSpec& s = type().params[static_cast<size_t>(part)];
    const double v = param(static_cast<uint32_t>(part));
    if (s.wraps) return static_cast<float>(v - std::floor(v));
    return static_cast<float>(faceValueToTravel(target(), type(), static_cast<size_t>(part), v));  // TX.knob-curves
  }
  bool driven(const FaceEnv& env, std::string_view port) const {
    for (const FaceJack& j : env.jacks)
      if (j.input && j.connected && j.name == port) return true;
    return false;
  }
  // The position the highlighted frame shows: the param, or with the pos input wired the first voice's position.
  float shownPosition(const FaceEnv& env) const {
    if (voiceCount_ > 0 && driven(env, "pos")) return voiceBuf_[0].position;
    return static_cast<float>(param(meta::kWtPosition));
  }

  FrameGeom geom(float u) const noexcept {
    if (dispFrames() <= 1) {
      return {kDisp.x0 + 4.0f, kDisp.x1 - kDisp.x0 - 8.0f, (kDisp.y0 + kDisp.y1) * 0.5f, 40.0f};
    }
    // WT.6: a view from elevation φ = 30° + tilt above the frames' plane: a frame's amplitude projects by cos φ, the
    // depth between the first and the last frame by sin φ (A = 29 / cos 30°, D = 30 / sin 30°: the old look at tilt 0),
    // fitted to the display's height (2a + oy = 88).
    constexpr float ox = 26.0f, kA = 33.486315f, kD = 60.0f, kFit = 88.0f;
    if (geomTilt_ != tilt_) {  // SW.P4: once per tilt (a voice's glow asks per sampled phase: ~800 a paint)
      const float phi = deg(30.0f + tilt_);
      float a = kA * std::cos(phi), oy = kD * std::sin(phi);
      const float fit = kFit / (2.0f * a + oy);
      geomA_ = a * fit;
      geomOy_ = oy * fit;
      geomTilt_ = tilt_;
    }
    const float s = std::clamp(u, 0.0f, 1.0f);
    return {kDisp.x0 + 2.0f + ox * s, kDisp.x1 - kDisp.x0 - ox - 4.0f, kDisp.y1 - 3.0f - geomA_ - geomOy_ * s, geomA_};
  }
  mutable float geomTilt_ = -1.0f, geomA_ = 0.0f, geomOy_ = 0.0f;  // geom's projection for tilt geomTilt_
  // bug-wavetable-look: a periodic cycle of n samples (val(i), i in [0, n)) traced into out for a curve `widthPx`
  // device px wide, through at(x in 0 … 1, value): resampled for the scale it is drawn at from the full-resolution
  // cycle (never a decimated one), so a dense wave keeps its shape at any zoom:
  //   over 2 samples per px  each px column's minimum and maximum in the order they occur (the extent the full
  //                          polyline rasterises to, at two points per px: no averaging, no aliasing);
  //   up to 1 px apart       every sample;
  //   sparser (zoomed in)    a periodic Catmull-Rom spline through the samples, a point per device px (WF.2: it was
  //                          one per 1.5 px), so the curve
  //                          stays smooth instead of turning into straight segments.
  template <class Val, class At>
  static void trace(std::vector<Vec2>& out, uint32_t n, float widthPx, Val val, At at) {
    out.clear();
    const auto cols = static_cast<uint32_t>(std::clamp(std::ceil(widthPx), 16.0f, 16384.0f));
    const float inv = 1.0f / static_cast<float>(n);
    if (n >= 2 * cols) {
      for (uint32_t c = 0; c < cols; ++c) {
        const auto i0 = static_cast<uint32_t>(uint64_t{c} * n / cols), i1 = static_cast<uint32_t>(uint64_t{c + 1} * n / cols);
        uint32_t lo = i0, hi = i0;
        float vlo = val(i0), vhi = vlo;
        for (uint32_t i = i0 + 1; i < i1; ++i) {
          const float v = val(i);
          if (v < vlo) vlo = v, lo = i;
          if (v > vhi) vhi = v, hi = i;
        }
        const uint32_t a = std::min(lo, hi), b = std::max(lo, hi);
        out.push_back(at(static_cast<float>(a) * inv, val(a)));
        if (b != a) out.push_back(at(static_cast<float>(b) * inv, val(b)));
      }
      out.push_back(at(1.0f, val(0)));
      return;
    }
    if (static_cast<float>(n) >= widthPx) {
      for (uint32_t i = 0; i < n; ++i) out.push_back(at(static_cast<float>(i) * inv, val(i)));
      out.push_back(at(1.0f, val(0)));
      return;
    }
    const auto m = static_cast<uint32_t>(std::min(std::ceil(widthPx), 16384.0f));
    const float step = static_cast<float>(n) / static_cast<float>(m);
    for (uint32_t j = 0; j <= m; ++j) {
      const float t = static_cast<float>(j) * step;
      const uint32_t i = std::min(static_cast<uint32_t>(t), n - 1);
      const float f = t - static_cast<float>(i);
      const float p0 = val((i + n - 1) % n), p1 = val(i), p2 = val((i + 1) % n), p3 = val((i + 2) % n);
      const float v = p1 + 0.5f * f * (p2 - p0 + f * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + f * (3.0f * (p1 - p2) + p3 - p0)));
      out.push_back(at(static_cast<float>(j) / static_cast<float>(m), v));
    }
  }
  // Fills curve_ with a closed thumbnail frame v (kPoints + 1 values, σ-smoothed) placed at depth u, for a face drawn
  // at `scale` device px per unit. WF.2: through trace(), as the sounding frame is — every sample, the px columns'
  // extremes when zoomed out, a spline when zoomed in. (It took every 2nd … 64th value: at most 129 points however
  // wide the frame was drawn, straight facets from 2× up, and a plain decimation zoomed out, which aliased.)
  void place(std::span<const float> v, float u, float scale) const {
    const FrameGeom g = geom(u);
    const float k = g.a * dispGain();
    const auto n = static_cast<uint32_t>(v.size() - 1);
    trace(curve_, n, g.w * scale, [&](uint32_t i) { return v[i]; }, [&](float x, float val) { return Vec2{g.x0 + g.w * x, g.cy - k * val}; });
  }
  // The main curves' stroke: 1.5 world units, never wider than 2.25 device px (zoomed in, the world-scaled stroke
  // swelled to 4+ px and a dense wave's cycles ran together).
  static float waveWidth(float scale) noexcept { return std::min(1.5f, 2.25f / scale); }
  // On the sounding frame (TMM.16) at x-axis value `phase`: a read phase in Phase mode (wraps), the input's table
  // position u in Shape mode (clamped, as wavetable_shape clamps it: u = 1 is the right edge, not the left).
  Vec2 pointAt(float u, float phase) const {
    const FrameGeom g = geom(u);
    const float ph = shapeAxis_ ? std::clamp(phase, 0.0f, 1.0f) : phase - std::floor(phase);
    return {g.x0 + g.w * ph, g.cy - g.a * dispGain() * dispSoundAt(u, ph)};
  }
  // Draw mode's position (TMM.16): where the edited cycle is heard — the position when edits follow it (or none is
  // there yet), else the selected keyframe's own position.
  float drawPosition() const {
    const auto& k = model_.data().keyframes;
    if (atPosition_ || virtual_ || model_.frames() <= 1 || k.empty())
      return std::clamp(static_cast<float>(param(meta::kWtPosition)), 0.0f, 1.0f);
    return k[static_cast<size_t>(std::clamp<int32_t>(selected_, 0, static_cast<int32_t>(k.size()) - 1))].position;
  }
  bool shapeAxis_ = false;  // the display's x axis is Shape mode's u (set by paintDisplay, read by pointAt)
  float idleAxis_ = 0.0f;   // the no-voice dot's x-axis value as last painted (tests)
  void recordShown(float u, bool drawMode) {
    shown_u_ = u;
    shownDraw_ = drawMode;
    shownValid_ = true;
  }

public:
  // Tests (faces.h wavetableShown): the main curve the last paint drew — the sounding frame at shownU(), in draw
  // mode or as the highlighted frame.
  std::span<const float> shownCurve() const noexcept { return sound_; }
  float shownU() const noexcept { return shown_u_; }
  bool shownDrawMode() const noexcept { return shownDraw_; }
  bool shownValid() const noexcept { return shownValid_; }
  uint32_t stackFrames() const noexcept { return dispFrames(); }
  std::span<const float> stackFrame(uint32_t d) const { return dispFrame(d); }
  uint32_t shownLevel() const noexcept { return heard_.active() ? heard_.level() : 0u; }
  bool shownHeard() const noexcept { return heard_.active(); }
  const dsp::FrameTable* shownTable() const noexcept { return heard_.table(); }
  float shownIdleAxis() const noexcept { return idleAxis_; }
  float shownTilt() const noexcept { return tilt_; }
  bool shownReordering() const noexcept { return reorder_; }

private:

  bool gapShown(size_t g) const noexcept {
    const auto& k = model_.data().keyframes;
    return g + 1 < k.size() && posY(k[g].position) - posY(k[g + 1].position) >= 9.0f;
  }
  float gapY(size_t g) const noexcept {
    const auto& k = model_.data().keyframes;
    return 0.5f * (posY(k[g].position) + posY(k[g + 1].position));
  }

  // ---- painting ----
  void outline(ui::FacePainter& p, float inset, float th, Rgba col) const {
    // A rounded rectangle's outline: four edges and four corner arcs (the same primitives whatever the colour).
    const float x0 = inset, y0 = inset, x1 = kW - inset, y1 = kH - inset, r = kRadius - inset;
    const Vec2 e[4][2] = {{{x0 + r, y0}, {x1 - r, y0}}, {{x1, y0 + r}, {x1, y1 - r}}, {{x1 - r, y1}, {x0 + r, y1}}, {{x0, y1 - r}, {x0, y0 + r}}};
    for (const auto& s : e) p.line(s[0], s[1], th, col);
    p.arc({x1 - r, y0 + r}, r, deg(-90.0f), deg(0.0f), th, col);
    p.arc({x1 - r, y1 - r}, r, deg(0.0f), deg(90.0f), th, col);
    p.arc({x0 + r, y1 - r}, r, deg(90.0f), deg(180.0f), th, col);
    p.arc({x0 + r, y0 + r}, r, deg(180.0f), deg(270.0f), th, col);
  }

  void paintTracks(ui::FacePainter& p, Rgba w) const {
    // Cells: the mode switch, the shapes, the warp modes.
    for (uint32_t i = 0; i < 2; ++i) p.roundedRect(modeCell(i), 3.0f, ui::mulAlpha(w, 0.8f));
    for (const Rect& r : {kPrevCell, kNameCell, kNextCell}) p.roundedRect(r, 3.0f, ui::mulAlpha(w, 0.8f));  // WT.7
    for (uint32_t i = 0; i < 3; ++i) p.roundedRect(warpCell(i), 3.0f, ui::mulAlpha(w, 0.8f));
    for (uint32_t i = 0; i < kToolCount; ++i) p.roundedRect(toolCell(i), 3.0f, ui::mulAlpha(w, 0.8f));
    // (The harmonic rows' slots follow the harmonic view: paintSlots.) The display's well, the sliders' tracks, the knobs' arcs.
    p.roundedRect({kDisp.x0 - 2.0f, kDisp.y0 - 2.0f, kDisp.x1 + 2.0f, kDisp.y1 + 2.0f}, 5.0f, ui::mulAlpha(w, 0.28f));
    p.roundedRect({kPosX - kPosHalfW, kDisp.y0, kPosX + kPosHalfW, kDisp.y1}, kPosHalfW, w);
    p.roundedRect({kDisp.x0, kPhaseY - kPhaseHalfH, kDisp.x1, kPhaseY + kPhaseHalfH}, kPhaseHalfH, w);
    for (int32_t k = kFoldPart; k <= kBiasPart; ++k)  // WT.6: both rows
      p.arc(knobCentre(k), kKnobR, knobAngle(0.0f), knobAngle(1.0f), kKnobTrackW, w, ui::LineCap::Round);
  }

  void paintFrame(ui::FacePainter& p, Rgba w) const {
    outline(p, 0.75f, 1.25f, w);
    // Ticks: the phase slider's quarters, the position slider's quarters, the knobs' centre (warp: 0).
    for (int i = 0; i <= 4; ++i) {
      const float x = phaseX(0.25f * static_cast<float>(i));
      p.line({x, kPhaseY + kPhaseHalfH + 1.5f}, {x, kPhaseY + kPhaseHalfH + (i % 2 ? 3.0f : 4.0f)}, 0.9f, ui::mulAlpha(w, 0.8f));
      const float y = posY(0.25f * static_cast<float>(i));
      p.line({kPosX + kPosHalfW + 1.5f, y}, {kPosX + kPosHalfW + (i % 2 ? 3.0f : 4.0f), y}, 0.9f, ui::mulAlpha(w, 0.8f));
    }
    for (const int32_t k : {static_cast<int32_t>(kWarpPart), static_cast<int32_t>(kPdPart), static_cast<int32_t>(kBiasPart)}) {
      const Vec2 top = polarAt(knobCentre(k), kKnobR + kKnobTrackW * 0.5f + 1.0f, deg(270.0f));  // bipolar: the centre
      p.line(top, {top.x, top.y - 2.0f}, 1.0f, w);
    }
    // The phase row's centre line (phase 0).
    p.line({kHarmX0, (kPhY0 + kPhY1) * 0.5f}, {kHarmX1, (kPhY0 + kPhY1) * 0.5f}, 0.5f, ui::mulAlpha(w, 0.5f));
  }

  // TMM.13-fix2 (MM review contrast table): the glyphs in their own layer, in face.ink.
  void paintGlyphs(ui::FacePainter& p, Rgba w) const {
    // Glyphs: the modes, the shapes, the warp modes, fold and sync.
    glyphs_.draw(p, Glyph::PhaseMode, centreOf(modeCell(0)), 4.0f, 3.5f, 1.0f, w);
    glyphs_.draw(p, Glyph::ShapeMode, centreOf(modeCell(1)), 4.0f, 3.5f, 1.0f, w);
    glyphs_.draw(p, Glyph::Prev, centreOf(kPrevCell), 2.4f, 3.2f, 1.1f, w);  // WT.7
    glyphs_.draw(p, Glyph::Next, centreOf(kNextCell), 2.4f, 3.2f, 1.1f, w);
    static constexpr Glyph kTools[kToolCount] = {Glyph::Pencil, Glyph::Line, Glyph::Curve, Glyph::Nodes};
    for (uint32_t i = 0; i < kToolCount; ++i) glyphs_.draw(p, kTools[i], centreOf(toolCell(i)), 3.6f, 3.6f, 1.0f, w);
    static constexpr Glyph kWarps[3] = {Glyph::Bend, Glyph::Mirror, Glyph::PulseWidth};
    for (uint32_t i = 0; i < 3; ++i) glyphs_.draw(p, kWarps[i], centreOf(warpCell(i)), 3.8f, 3.2f, 1.0f, w);
    glyphs_.draw(p, Glyph::Fold, {kKnobX[0], kGlyphY}, 5.0f, 3.2f, 1.0f, w);
    glyphs_.draw(p, Glyph::Sync, {kKnobX[2], kGlyphY}, 5.0f, 3.2f, 1.0f, w);
  }

  // The dense frames, back to front, every frame up to 64 lines (more: every k-th, the last always), fainter behind.
  void paintStack(ui::FacePainter& p) const {
    refresh();
    const uint32_t f = dispFrames();
    // TMM.13-fix2 (MM review "UI and aesthetic" 7): about one line per 4 device px of the display's height (24 at 1x,
    // never more than 64): at small scales the 64-line stack had turned into grey texture.
    const auto lines = static_cast<uint32_t>(std::clamp(std::round((kDisp.y1 - kDisp.y0) * p.transform().scale / 4.0f), 12.0f, 64.0f));
    const uint32_t step = std::max(1u, (f + lines - 1) / lines);
    std::array<uint32_t, 72> idx{};
    uint32_t n = 0;
    for (uint32_t d = 0; d < f && n < idx.size(); d += step) idx[n++] = d;
    if (idx[n - 1] != f - 1 && n < idx.size()) idx[n++] = f - 1;
    for (uint32_t i = n; i-- > 0;) {
      const uint32_t d = idx[i];
      const float u = f > 1 ? static_cast<float>(d) / static_cast<float>(f - 1) : 0.0f;
      place(dispFrame(d), u, p.transform().scale);
      const float alpha = f > 1 ? 0.95f - 0.6f * u : 0.55f;
      p.polyline(curve_, f > 1 ? 0.75f : 1.0f, ui::mulAlpha(ui::rgba(255, 255, 255), alpha));
    }
  }

  void paintCells(ui::FacePainter& p, const ui::Theme& th) {
    // The top row (modes, tools, the table selector), the button stack, the warp modes.
    const bool row = p.meetsClip({kModeX0 - 1.0f, kRowY0 - 1.0f, kSaveCell.x1 + 1.0f, kRowY1 + 1.0f});
    const bool stack = p.meetsClip({kPrintCell.x0 - 1.0f, kPrintCell.y0 - 1.0f, kOsCell.x1 + 1.0f, kOsCell.y1 + 1.0f});
    const bool warps = p.meetsClip({warpCell(0).x0 - 1.0f, kWarpCellY0 - 1.0f, warpCell(2).x1 + 1.0f, kWarpCellY1 + 1.0f});
    if (!row && !stack && !warps) return;
    const Rgba lit = ui::mulAlpha(th.face.on, 0.22f);
    auto cell = [&](const Rect& r, bool on, int32_t part, Glyph g, float hw, float hh) {
      const bool hov = hovered_ == part;
      p.roundedRect(r, 3.0f, on ? lit : (hov ? th.face.hover : 0));
      glyphs_.draw(p, g, centreOf(r), hw, hh, 1.1f, on ? th.face.on : (hov ? th.face.handle : 0));
    };
    if (row) {
      const bool shape = target().setting(meta::kWtMode) >= 0.5;
      cell(modeCell(0), !shape, kModePhase, Glyph::PhaseMode, 4.0f, 3.5f);
      cell(modeCell(1), shape, kModeShape, Glyph::ShapeMode, 4.0f, 3.5f);
      cell(kPrevCell, false, kPrevPart, Glyph::Prev, 2.4f, 3.2f);  // WT.7: the selector's arrows
      cell(kNextCell, false, kNextPart, Glyph::Next, 2.4f, 3.2f);
      static constexpr Glyph kTools[kToolCount] = {Glyph::Pencil, Glyph::Line, Glyph::Curve, Glyph::Nodes};
      for (uint32_t i = 0; i < kToolCount; ++i)
        cell(toolCell(i), static_cast<uint32_t>(tool_) == i + 1, kTool0 + static_cast<int32_t>(i), kTools[i], 3.6f, 3.6f);
    }
    // WT.4: the button stack — an outline (brighter when hovered), the body inside, lit when on; the label's size
    // fitted to the button (never clipped), `extra` units beside it left for a glyph. Returns the label's right end.
    // The labels' widths are measured once per scale (a live layer: no text shaping per paint for them).
    static constexpr std::string_view kLabels[kButtonLabels] = {"Print", "os auto", "os x2", "os x4", "os x8", "os x16", "Save"};
    if (labelScale_ != p.transform().scale) {
      labelScale_ = p.transform().scale;
      for (uint32_t i = 0; i < kButtonLabels; ++i) labelW_[i] = p.textWidth(kLabels[i], kButtonText);
    }
    auto button = [&](const Rect& r, int32_t part, bool on, uint32_t label, float extra) {
      const bool hov = hovered_ == part;
      p.roundedRect(r, 3.0f, hov ? ui::mulAlpha(th.face.handle, 0.75f) : th.face.track);
      const Rect in{r.x0 + 1.0f, r.y0 + 1.0f, r.x1 - 1.0f, r.y1 - 1.0f};
      p.roundedRect(in, 2.0f, th.face.body);
      if (on || hov) p.roundedRect(in, 2.0f, on ? lit : th.face.hover);
      const float room = (r.x1 - r.x0) - 5.0f - extra;
      const float w = labelW_[label];
      const float px = w > room && w > 0.0f ? kButtonText * room / w : kButtonText;
      const float tw = w * px / kButtonText;
      const Vec2 c = centreOf(r);
      const float x0 = c.x - 0.5f * (tw + extra);
      p.textAligned({x0, c.y}, kLabels[label], px, on ? th.face.on : th.face.handle, 0.0f);
      return Vec2{x0 + tw, c.y};
    };
    if (row) {
      (void)button(kSaveCell, kSavePart, typing_, 6, 0.0f);  // WT.7: lit while its name is typed
      paintName(p, th);
    }
    if (stack) {
      (void)button(kPrintCell, kPrintPart, false, 0, 0.0f);
      // TMM.8-fix: the oversampling setting ("os auto", else the factor)
      const auto os = static_cast<int32_t>(std::round(target().setting(meta::kWtOversampling)));
      (void)button(kOsCell, kOsPart, os > 0, 1u + static_cast<uint32_t>(std::clamp(os, 0, 4)), 0.0f);
    }
    if (!warps) return;
    static constexpr Glyph kWarps[3] = {Glyph::Bend, Glyph::Mirror, Glyph::PulseWidth};
    const auto wm = static_cast<int32_t>(std::round(target().setting(meta::kWtWarpMode)));
    for (uint32_t i = 0; i < 3; ++i)
      cell(warpCell(i), wm == static_cast<int32_t>(i), kWarpMode0 + static_cast<int32_t>(i), kWarps[i], 3.8f, 3.2f);
  }

  // The harmonic view's columns at this scale: `group` bars per drawn column (bars thinner than ≈ 1.6 device px are
  // merged into columns of the loudest bar they cover), `inset` the gap inside a slot.
  struct Columns {
    uint32_t group = 1;
    float inset = 0.0f;
  };
  Columns columns(float scale) const noexcept {
    Columns c;
    const float devPitch = barPitch() * scale;
    c.group = devPitch >= 1.6f ? 1u : static_cast<uint32_t>(std::ceil(1.6f / std::max(devPitch, 1e-4f)));
    c.inset = c.group > 1 ? 0.0f : std::clamp(barPitch() * 0.16f, 0.0f, 0.9f);
    return c;
  }

  // The edited keyframe's harmonic bars in white for a static layer: the amplitude row (`amplitude`: a bar from the
  // bottom; a bar over full scale gets a cap) or the phase row (a faint bar from the centre line and a bright tick at
  // the value). DC (harmonic 0) is drawn as an outline: it is an offset, not a partial.
  void paintHarmonics(ui::FacePainter& p, bool amplitude) const {
    refresh();
    const Rgba w = ui::rgba(255, 255, 255);
    const Columns col = columns(p.transform().scale);
    const float pitch = barPitch();
    const float mid = (kPhY0 + kPhY1) * 0.5f, half = (kPhY1 - kPhY0) * 0.5f - 0.5f;
    const float rowH = kAmpY1 - kAmpY0 - 1.0f;
    const uint32_t end = hFirst_ + hCount_;
    for (uint32_t h0 = hFirst_; h0 < end; h0 += col.group) {
      const uint32_t h1 = std::min(end, h0 + col.group);
      // The loudest bar of the column (its phase is the column's).
      uint32_t loud = h0;
      float a = 0.0f;
      for (uint32_t h = h0; h < h1; ++h) {
        const float ah = wt::harmonicAmp(targetSpec_, h);
        if (ah > a) {
          a = ah;
          loud = h;
        }
      }
      if (a <= 1e-4f) continue;  // absent (−80 dB): no bar
      const float x0 = barX(h0) + col.inset, x1 = barX(h1) - col.inset;
      const bool dc = loud == 0;
      if (amplitude) {
        // A bar never vanishes below a hairline while the harmonic is present (−60 dB still reads as "there").
        const float hgt = std::max(std::min(1.0f, pitch), barHeight(a) * rowH);
        const Rect r{x0, kAmpY1 - 0.5f - hgt, x1, kAmpY1 - 0.5f};
        if (dc) {
          outlineRect(p, r, 0.6f, ui::mulAlpha(w, 0.8f));
        } else {
          p.roundedRect(r, std::min(0.8f, (x1 - x0) * 0.3f), ui::mulAlpha(w, 0.95f));
          if (a > 1.0f) p.roundedRect({x0, r.y0 - 0.2f, x1, r.y0 + 1.0f}, 0.3f, w);  // over full scale
        }
      } else {
        // A quiet harmonic's phase matters less: its tick is fainter (full from amplitude 0.25 up). Dense columns
        // show ticks only.
        const float k = 0.3f + 0.7f * std::sqrt(std::min(1.0f, a / 0.25f));
        const float yv = mid - wt::harmonicPhase(targetSpec_, loud) / kPi * half;
        if (!dc && col.group == 1) p.roundedRect({x0, std::min(mid, yv), x1, std::max(mid, yv)}, 0.3f, ui::mulAlpha(w, 0.2f * k));
        p.roundedRect({x0, yv - 0.65f, x1, yv + 0.65f}, 0.3f, ui::mulAlpha(w, (dc ? 0.55f : 0.95f) * k));
      }
    }
  }
  static void outlineRect(ui::FacePainter& p, const Rect& r, float th, Rgba col) {
    p.line({r.x0, r.y0}, {r.x1, r.y0}, th, col);
    p.line({r.x1, r.y0}, {r.x1, r.y1}, th, col);
    p.line({r.x1, r.y1}, {r.x0, r.y1}, th, col);
    p.line({r.x0, r.y1}, {r.x0, r.y0}, th, col);
  }

  // The harmonic rows' slots (one per bar while bars are wide enough on screen, else one well per row; DC's slot is
  // narrower) and the scrollbar's track, in white for a static layer.
  void paintSlots(ui::FacePainter& p) const {
    const Rgba w = ui::rgba(255, 255, 255);
    const Columns col = columns(p.transform().scale);
    if (col.group == 1 && barPitch() * p.transform().scale >= 3.0f) {
      for (uint32_t h = hFirst_; h < hFirst_ + hCount_; ++h) {
        float x0 = barX(h) + col.inset * 0.6f, x1 = barX(h + 1) - col.inset * 0.6f;
        if (h == 0) x1 = x0 + (x1 - x0) * 0.6f;
        const float r = std::min(1.0f, (x1 - x0) * 0.3f);
        p.roundedRect({x0, kAmpY0, x1, kAmpY1}, r, ui::mulAlpha(w, 0.45f));
        p.roundedRect({x0, kPhY0, x1, kPhY1}, r, ui::mulAlpha(w, 0.45f));
      }
    } else {
      p.roundedRect({kHarmX0, kAmpY0, kHarmX1, kAmpY1}, 1.0f, ui::mulAlpha(w, 0.45f));
      p.roundedRect({kHarmX0, kPhY0, kHarmX1, kPhY1}, 1.0f, ui::mulAlpha(w, 0.45f));
    }
    p.roundedRect({kHarmX0, kScrollY - kScrollHalfH, kHarmX1, kScrollY + kScrollHalfH}, kScrollHalfH, ui::mulAlpha(w, 0.7f));
  }

  // Draw mode's grid in white for a static layer: the centre line, ±½ and ±1, the snap columns (every 4th brighter;
  // without a grid, quarters).
  void paintGrid(ui::FacePainter& p) const {
    const Rgba w = ui::rgba(255, 255, 255);
    const float x0 = kDrawX0, x1 = kDrawX0 + kDrawW;
    for (const float v : {-1.0f, -0.5f, 0.0f, 0.5f, 1.0f}) {
      const float a = v == 0.0f ? 0.55f : (std::fabs(v) == 1.0f ? 0.35f : 0.18f);
      p.line({x0, kDrawCy - kDrawA * v}, {x1, kDrawCy - kDrawA * v}, v == 0.0f ? 0.8f : 0.6f, ui::mulAlpha(w, a));
    }
    if (grid_ > 0) {  // the value steps, faint
      const float steps = static_cast<float>(grid_) * 0.5f;
      for (uint32_t k = 1; k < grid_; ++k) {
        const float v = -1.0f + static_cast<float>(k) / steps;
        if (std::fabs(v) < 1e-4f || std::fabs(std::fabs(v) - 0.5f) < 1e-4f) continue;
        p.line({x0, kDrawCy - kDrawA * v}, {x1, kDrawCy - kDrawA * v}, 0.4f, ui::mulAlpha(w, 0.1f));
      }
    }
    const uint32_t cols = grid_ > 0 ? grid_ : 4u;
    for (uint32_t c = 0; c <= cols; ++c) {
      const float x = x0 + kDrawW * static_cast<float>(c) / static_cast<float>(cols);
      const bool major = c % 4 == 0 || c == cols;
      p.line({x, kDrawCy - kDrawA - 3.0f}, {x, kDrawCy + kDrawA + 3.0f}, major ? 0.6f : 0.45f,
             ui::mulAlpha(w, grid_ > 0 ? (major ? 0.35f : 0.18f) : 0.15f));
    }
  }

  // The live part of the harmonic rows: the hovered column (both rows), the scrollbar's thumb.
  void paintHarmonicLive(ui::FacePainter& p, const ui::Theme& th) {
    const bool overRows = hovered_ == kHarmAmp || hovered_ == kHarmPhase || drag_ == kHarmAmp || drag_ == kHarmPhase;
    const uint32_t h = std::clamp(hoverBar_, hFirst_, hFirst_ + hCount_ - 1);
    const float x0 = barX(h), x1 = barX(h + 1);
    p.roundedRect({x0, kAmpY0, x1, kAmpY1}, std::min(1.0f, (x1 - x0) * 0.3f), overRows ? th.face.hover : 0);
    p.roundedRect({x0, kPhY0, x1, kPhY1}, std::min(1.0f, (x1 - x0) * 0.3f), overRows ? th.face.hover : 0);
    const float t0 = static_cast<float>(hFirst_) / wt::kHarmonicCount, t1 = static_cast<float>(hFirst_ + hCount_) / wt::kHarmonicCount;
    const float tx0 = kHarmX0 + (kHarmX1 - kHarmX0) * t0, tx1 = std::max(tx0 + 3.0f, kHarmX0 + (kHarmX1 - kHarmX0) * t1);
    const bool hot = hovered_ == kHarmScroll || drag_ == kHarmScroll;
    p.roundedRect({tx0, kScrollY - kScrollHalfH - (hot ? 0.4f : 0.0f), tx1, kScrollY + kScrollHalfH + (hot ? 0.4f : 0.0f)},
                  kScrollHalfH + (hot ? 0.4f : 0.0f), hot ? th.face.handle : ui::mulAlpha(th.face.tick, 0.9f));
  }

  // Draw mode's live layer: the edited cycle AS IT SOUNDS (TMM.16: normalise, fold / warp / sync, remove DC, the
  // band limit — the table's frame where it is heard; dashed and faint while it is still the blended frame between
  // keyframes) over the raw drawing as a faint guide (what the pointer edits), the option cells over the display's
  // corner, and where the pointer would draw.
  void paintDrawMode(ui::FacePainter& p, const ui::Theme& th) {
    // The node overlay's line: about one point per device px, 64 … 1024.
    const float scale = p.transform().scale, widthPx = kDrawW * scale;
    uint32_t n = 64;
    while (n < 1024 && static_cast<float>(n) < widthPx) n *= 2;
    // The raw drawing: a faint guide (bug-wavetable-look: both cycles traced at this scale, see trace).
    const auto clampV = [](float v) { return std::clamp(v, -1.15f, 1.15f); };
    trace(curve_, wt::kCycleLen, widthPx, [&](uint32_t i) { return clampV(targetCycle_[i]); }, drawPoint);
    p.polyline(curve_, std::min(0.8f, 1.25f / scale), ui::mulAlpha(th.face.handle, 0.35f));
    // The sounding cycle at the position it is heard at.
    const float u = drawPosition();
    soundingAt(u);
    recordShown(u, true);
    trace(curve_, wt::kSoundPoints, widthPx, [&](uint32_t i) { return clampV(sound_[i]); }, drawPoint);
    const float k = virtual_ ? 0.5f : 1.0f;
    p.fillUnder(curve_, kDrawCy, ui::mulAlpha(th.face.value, 0.24f * k), ui::mulAlpha(th.face.value, 0.03f * k));
    if (virtual_) {
      p.polyline(curve_, waveWidth(scale), 0);
      p.dashed(curve_, std::min(1.3f, 2.0f / scale), 3.0f, 2.0f, ui::mulAlpha(th.face.value, 0.8f));
    } else {
      p.polyline(curve_, waveWidth(scale), th.face.value);
      p.dashed(curve_, 1.3f, 3.0f, 2.0f, 0);
    }
    if (tool_ == wt::Tool::Nodes && (drag_ == kNone || drag_ == kDrawPart)) paintNodes(p, th, n);
    // The options, on a body-coloured backing: snap grid (off / 8 / 16 / 32), normalise, remove DC (table flags); the
    // pencil's smoothing and the strokes' symmetry (view state); the cycle's actions (one undo step per click).
    const meta::WavetableData& d = model_.data();
    for (uint32_t i = 0; i < kOptCount; ++i) {
      if (!optShown(i)) continue;
      const Rect r = optCell(i);
      const int32_t part = optPart(i);
      const bool on = i == kOptGrid ? grid_ > 0
                    : i == kOptNorm ? d.normalise
                    : i == kOptDc   ? d.removeDc
                    : i == kOptSmooth ? smooth_ > 0
                    : i == kOptSym  ? sym_ != wt::Symmetry::Off
                                    : false;
      const bool hov = hovered_ == part;
      p.roundedRect({r.x0 - 0.5f, r.y0 - 0.5f, r.x1 + 0.5f, r.y1 + 0.5f}, 3.0f, th.face.body);
      p.roundedRect(r, 2.5f, on ? ui::mulAlpha(th.face.on, 0.22f) : (hov ? th.face.hover : th.face.track));
      const Rgba gc = on ? th.face.on : (hov ? th.face.handle : th.face.frame);
      const Vec2 c = centreOf(r);
      switch (i) {
        case kOptGrid: Glyphs::gridGlyph(p, c, 3.4f, 3.0f, 0.8f, grid_, gc); break;
        case kOptNorm: glyphs_.draw(p, Glyph::Normalise, c, 3.6f, 3.0f, 0.9f, gc); break;
        case kOptDc: glyphs_.draw(p, Glyph::RemoveDc, c, 3.6f, 3.0f, 0.9f, gc); break;
        case kOptSmooth: glyphs_.smoothGlyph(p, c, 3.6f, 3.0f, 0.9f, smooth_, gc); break;
        case kOptSym: glyphs_.symmetryGlyph(p, c, 3.6f, 3.0f, 0.9f, sym_, gc); break;
        case kOptSmoothNow: glyphs_.draw(p, Glyph::SmoothNow, c, 3.6f, 3.0f, 0.9f, gc); break;
        case kOptInvert: glyphs_.draw(p, Glyph::Invert, c, 3.6f, 3.0f, 0.9f, gc); break;
        case kOptReverse: glyphs_.draw(p, Glyph::Reverse, c, 3.6f, 3.0f, 0.9f, gc); break;
        default: glyphs_.draw(p, Glyph::Shift, c, 3.6f, 3.0f, 0.9f, gc); break;
      }
    }
    // Where the pointer draws (snapped): a ring and faint cross hairs (the node tool: only where a click adds a node).
    const bool show = hovered_ == kDrawPart && drag_ == kNone && (tool_ != wt::Tool::Nodes || nodeHoverKind_ == NodeGrab::None);
    float x = 0.0f, v = 0.0f;
    drawCoords(hoverLocal_, x, v);
    wt::Stroke::snap(tool_ == wt::Tool::Nodes ? wt::Tool::Line : tool_, grid_, x, v);
    const Vec2 at = drawPoint(x, v);
    const Rgba hair = show ? ui::mulAlpha(th.face.handle, 0.3f) : 0;
    p.line({at.x, kDrawCy - kDrawA - 3.0f}, {at.x, kDrawCy + kDrawA + 3.0f}, 0.6f, hair);
    p.line({kDrawX0, at.y}, {kDrawX0 + kDrawW, at.y}, 0.6f, hair);
    p.ring(at, 2.2f, 0.9f, show ? th.face.handle : 0);
  }
  // bug-wavetable: the node tool's overlay — the node cycle (dashed while it is only fitted to the drawing), the bend
  // handles at the segments' middles, the nodes (the selected one ringed). `n`: the line's points.
  void paintNodes(ui::FacePainter& p, const ui::Theme& th, uint32_t n) {
    ensureNodes();
    curve_.clear();
    for (uint32_t i = 0; i <= n; ++i) {
      const float x = static_cast<float>(i) / static_cast<float>(n);
      curve_.push_back(drawPoint(x, nodeCycle_[(static_cast<size_t>(i) * wt::kCycleLen / n) % wt::kCycleLen]));
    }
    const Rgba line = ui::mulAlpha(th.face.handle, 0.85f);
    if (nodesStored_) {
      p.polyline(curve_, 1.0f, line);
      p.dashed(curve_, 0.9f, 2.5f, 1.8f, 0);
    } else {
      p.polyline(curve_, 1.0f, 0);
      p.dashed(curve_, 0.9f, 2.5f, 1.8f, line);
    }
    const dsp::Curve& c = nodes_;
    for (uint32_t i = 0; i < c.segments; ++i) {
      const bool hot = (nodeDrag_ == NodeGrab::Bend && nodeIndex_ == i) || (nodeHoverKind_ == NodeGrab::Bend && nodeHoverIndex_ == i);
      p.ring(handleAt(c, i), hot ? 2.6f : 2.0f, 0.9f, hot ? th.face.handle : ui::mulAlpha(th.face.handle, 0.7f));
    }
    for (uint32_t i = 0; i <= c.segments; ++i) {
      const Vec2 q = drawPoint(static_cast<float>(c.points[i].t), static_cast<float>(2.0 * c.points[i].y - 1.0));
      const uint32_t id = i == c.segments ? 0u : i;  // the ends are one node
      const bool hot = (nodeDrag_ == NodeGrab::Point && nodeIndex_ == id) || (nodeHoverKind_ == NodeGrab::Point && nodeHoverIndex_ == id);
      const bool sel = nodeSel_ == static_cast<int32_t>(id);
      p.disc(q, hot ? 3.4f : 2.8f, ui::mulAlpha(th.face.body, 0.9f));
      p.disc(q, hot ? 2.6f : 2.0f, hot || sel ? th.face.handle : th.face.value);
      p.ring(q, 3.8f, 0.8f, sel ? th.face.handle : 0);
    }
  }
  // Position: hover, the value from the bottom, the handle; the keyframe markers; the gap glyphs.
  void paintPosition(ui::FacePainter& p, const FaceEnv& env) {
    const ui::Theme& th = *env.theme;
    const meta::WavetableData& d = model_.data();
    const bool posDriven = driven(env, "position");
    const float pos = travel(kPositionPart);
    p.roundedRect({kPosX - kPosHalfW, kDisp.y0, kPosX + kPosHalfW, kDisp.y1}, kPosHalfW, hovered_ == kPositionPart ? th.face.hover : 0);
    p.roundedRect({kPosX - kPosHalfW + 0.75f, posY(pos), kPosX + kPosHalfW - 0.75f, kDisp.y1}, 1.0f,
                  posDriven ? th.face.valueDriven : th.face.value);
    p.line({kPosX - 5.0f, posY(pos)}, {kPosX + 5.0f, posY(pos)}, drag_ == kPositionPart ? 2.5f : 2.0f,
           posDriven ? th.face.valueDriven : th.face.handle);
    if (env.ghost) return;
    // Between keyframes (the edited keyframe follows the position): a hollow marker where the first edit makes one.
    {
      const float y = posY(std::clamp(static_cast<float>(param(meta::kWtPosition)), 0.0f, 1.0f));
      const Rgba gc = virtual_ ? th.face.handle : 0;
      const Vec2 tip{kMarkTipX, y}, a{kMarkBaseX - 1.0f, y - kMarkHalfH - 0.6f}, b{kMarkBaseX - 1.0f, y + kMarkHalfH + 0.6f};
      p.line(tip, a, 0.8f, gc);
      p.line(a, b, 0.8f, gc);
      p.line(b, tip, 0.8f, gc);
    }
    if (reorder_ && drag_ >= kKeyBase && drag_ < kGapBase) paintReorder(p, th);  // WT.6
    for (size_t k = 0; k < d.keyframes.size(); ++k) {
      const float y = posY(d.keyframes[k].position);
      const bool sel = static_cast<int32_t>(k) == selected_ && !virtual_;
      const bool hov = hovered_ == kKeyBase + static_cast<int32_t>(k);
      const float hh = sel ? kMarkHalfH + 0.6f : kMarkHalfH;
      p.triangle({kMarkTipX, y}, {kMarkBaseX - (sel ? 1.0f : 0.0f), y - hh}, {kMarkBaseX - (sel ? 1.0f : 0.0f), y + hh},
                 sel ? th.face.handle : (hov ? th.face.value : th.face.tick));
    }
    for (size_t g = 0; g + 1 < d.keyframes.size(); ++g) {
      if (!gapShown(g)) continue;
      const float y = gapY(g);
      const bool hov = hovered_ == kGapBase + static_cast<int32_t>(g);
      const Rgba col = hov ? th.face.handle : ui::mulAlpha(th.face.tick, 0.9f);
      const bool spectral = g >= d.gaps.size() || d.gaps[g] == dsp::GapMode::Spectral;
      if (spectral) {
        glyphs_.draw(p, Glyph::Sine, {kGapX, y}, 3.6f, 2.0f, 0.9f, col);
      } else {
        // TMM.13-fix2 (MM review "UI and aesthetic" 7): a crossfade -- the equal-power fade-out and fade-in crossing
        // high (the X read as "delete" and clashed with the VCA's multiply).
        std::array<Vec2, 7> out{}, in{};
        for (size_t i = 0; i < out.size(); ++i) {
          const float t = static_cast<float>(i) / static_cast<float>(out.size() - 1);
          const float x = kGapX - 3.0f + 6.0f * t;
          out[i] = {x, y + 2.8f - 5.6f * std::cos(t * 1.5707963f)};
          in[i] = {x, y + 2.8f - 5.6f * std::sin(t * 1.5707963f)};
        }
        p.polyline(out, 0.9f, col);
        p.polyline(in, 0.9f, col);
      }
    }
  }

  // Phase: hover, the value from the left, the handle (the per-voice ticks when the phase input is wired: paintVoices).
  void paintPhase(ui::FacePainter& p, const FaceEnv& env) {
    const ui::Theme& th = *env.theme;
    const bool phDriven = driven(env, "phase");
    const float ph = travel(kPhasePart);
    p.roundedRect({kDisp.x0, kPhaseY - kPhaseHalfH, kDisp.x1, kPhaseY + kPhaseHalfH}, kPhaseHalfH,
                  hovered_ == kPhasePart ? th.face.hover : 0);
    p.roundedRect({kDisp.x0, kPhaseY - kPhaseHalfH + 0.75f, phaseX(ph), kPhaseY + kPhaseHalfH - 0.75f}, 1.0f,
                  phDriven ? th.face.valueDriven : th.face.value);
    p.line({phaseX(ph), kPhaseY - 5.0f}, {phaseX(ph), kPhaseY + 5.0f}, drag_ == kPhasePart ? 2.5f : 2.0f,
           phDriven ? th.face.valueDriven : th.face.handle);
  }

  // WT.6: a reorder's drop line — across the markers and the track between the keyframes the cycle lands between (past
  // the end one at an end) — and a hollow marker at the pointer.
  void paintReorder(ui::FacePainter& p, const ui::Theme& th) const {
    const auto& keys = reorderBase_.keyframes;
    const size_t k = static_cast<size_t>(drag_ - kKeyBase);
    std::vector<float> ys;
    ys.reserve(keys.size());
    for (size_t i = 0; i < keys.size(); ++i)
      if (i != k) ys.push_back(posY(keys[i].position));
    if (ys.empty()) return;
    const size_t j = std::min(reorderTo_, ys.size());
    const float y = j == 0 ? ys.front() + 5.0f : (j == ys.size() ? ys.back() - 5.0f : 0.5f * (ys[j - 1] + ys[j]));
    p.line({kMarkBaseX - 4.0f, y}, {kPosX + 5.0f, y}, 1.6f, th.face.value);
    p.disc({kMarkBaseX - 4.0f, y}, 1.6f, th.face.value);
    const float py = reorderY_;
    const Vec2 tip{kMarkTipX, py}, a{kMarkBaseX, py - kMarkHalfH}, b{kMarkBaseX, py + kMarkHalfH};
    p.line(tip, a, 0.9f, th.face.handle);
    p.line(a, b, 0.9f, th.face.handle);
    p.line(b, tip, 0.9f, th.face.handle);
  }

  void paintKnobs(ui::FacePainter& p, const FaceEnv& env) {
    const ui::Theme& th = *env.theme;
    static constexpr std::string_view kNames[6] = {"fold", "warp", "sync", "pd", "drive", "bias"};
    for (int32_t part = kFoldPart; part <= kBiasPart; ++part) {
      const Vec2 c = knobCentre(part);
      if (!p.meetsClip({c.x - kKnobReach, c.y - kKnobReach, c.x + kKnobReach, c.y + kKnobReach})) continue;
      const float t = travel(part);
      const bool drv = driven(env, kNames[part - kFoldPart]);
      const Rgba col = drv ? th.face.valueDriven : th.face.value;
      p.arc(c, kKnobR, knobAngle(0.0f), knobAngle(1.0f), kKnobTrackW, hovered_ == part ? th.face.hover : 0, ui::LineCap::Round);
      // warp, pd and bias are bipolar: from their centre
      const float from = part == kWarpPart || part == kPdPart || part == kBiasPart ? 0.5f : 0.0f;
      p.arc(c, kKnobR, knobAngle(std::min(from, t)), knobAngle(std::max(from, t)), kKnobTrackW - 1.0f, col);
      const float a = knobAngle(t);
      p.line(polarAt(c, kKnobR * 0.3f, a), polarAt(c, kKnobR + kKnobTrackW * 0.5f + 1.0f, a), drag_ == part ? 2.5f : 2.0f,
             drv ? th.face.valueDriven : th.face.handle);
    }
    // WT.6: the second row's captions (the first row has its glyphs and the warp-mode switch)
    static constexpr std::string_view kCaptions[3] = {"pd", "drive", "bias"};
    if (p.meetsClip({kKnobX[0] - 20.0f, kCaptionY - 5.0f, kKnobX[2] + 20.0f, kCaptionY + 5.0f}))
      for (int32_t i = 0; i < 3; ++i) p.text({kKnobX[i], kCaptionY}, kCaptions[i], 7.0f, th.face.handle);
  }

  void paintOutputLead(ui::FacePainter& p, const FaceEnv& env) {
    // The output: a faint lead from the position slider to the output jack when the jack is level with the display.
    for (const FaceJack& j : env.jacks) {
      if (j.input || !j.visible) continue;
      bool level = j.at.y >= kDisp.y0 && j.at.y <= kDisp.y1;
      // TMM.13-fix2 (MM review "UI and aesthetic" 7): not through a gap glyph on its row (the "~" sat on the lead).
      const meta::WavetableData& d = model_.data();
      for (size_t g = 0; g + 1 < d.keyframes.size() && level; ++g)
        if (gapShown(g) && std::fabs(gapY(g) - j.at.y) < 5.0f) level = false;
      p.line({kPosX + 7.0f, j.at.y}, {kW - 8.0f, j.at.y}, 1.25f, level ? ui::mulAlpha(env.theme->face.signal, 0.5f) : 0);
    }
  }

  void paintDisplay(ui::FacePainter& p, const FaceEnv& env, double now) {
    const ui::Theme& th = *env.theme;
    // The highlighted frame: a fill to its centre line and the curve, in the accent.
    const float u = std::clamp(shownPosition(env), 0.0f, 1.0f);
    // TMM.16: the frame as it sounds there (full resolution), not the σ-smoothed thumbnail.
    soundingAt(u);
    recordShown(u, false);
    const FrameGeom g = geom(u);
    const float scale = p.transform().scale, gk = g.a * dispGain();
    // WF.2: the curve's points are kept until what they are made of changes (the frame shown, the position, the gain,
    // the width in device px): a repaint for the voices' glow (60 a second while notes sound) re-traced 1024 samples.
    if (const float widthPx = g.w * scale; !(soundCurveKey_ == soundKey_ && soundCurveU_ == u && soundCurveW_ == widthPx &&
                                              soundCurveGain_ == gk && soundCurveTilt_ == tilt_ && !soundCurve_.empty())) {
      trace(soundCurve_, wt::kSoundPoints, widthPx, [&](uint32_t i) { return sound_[i]; },
            [&](float x, float v) { return Vec2{g.x0 + g.w * x, g.cy - gk * v}; });
      soundCurveKey_ = soundKey_;
      soundCurveTilt_ = tilt_;
      soundCurveU_ = u;
      soundCurveW_ = widthPx;
      soundCurveGain_ = gk;
    }
    p.fillUnder(soundCurve_, g.cy, ui::mulAlpha(th.face.value, 0.22f), ui::mulAlpha(th.face.value, 0.02f));
    p.polyline(soundCurve_, waveWidth(scale), th.face.value);
    // No voice: a dashed line and a dot where the DSP reads with x unwired (the sketch): Phase mode's read phase
    // frac(phase); Shape mode's table position u = clamp((phase + 1)/2) — the slider is a bias on x, which spans the
    // display as −1 … 1 (BR.wt: the dot sat at u = phase, half the slider's travel off the true read).
    shapeAxis_ = target().setting(meta::kWtMode) >= 0.5;
    const float base = shapeAxis_ ? dsp::shapeTablePosition(static_cast<float>(param(meta::kWtPhase))) : travel(kPhasePart);
    const bool quiet = shown_.empty();
    idleAxis_ = base;
    const Vec2 bp = pointAt(u, base);
    const Vec2 bar[2] = {{bp.x, g.cy - g.a - 2.0f}, {bp.x, g.cy + g.a + 2.0f}};
    p.dashed(bar, 0.9f, 2.5f, 2.0f, quiet ? ui::mulAlpha(th.face.handle, 0.45f) : 0);
    p.disc(bp, 1.8f, quiet ? th.face.handle : 0);
    if (!env.ghost) paintVoices(p, env, now);  // (bug-mod-ghost: a ghost is the controls, not the voices)
  }

  void paintVoices(ui::FacePainter& p, const FaceEnv& env, double now) {
    if (shown_.empty()) return;
    const ui::Theme& th = *env.theme;
    const float hiU = std::clamp(shownPosition(env), 0.0f, 1.0f);
    const float frameStep = dispFrames() > 1 ? 0.5f / static_cast<float>(dispFrames() - 1) : 2.0f;
    const bool wired = driven(env, "x");
    // A voice whose frame is not the highlighted one (the pos input modulated): its own frame, faint.
    for (const Shown& s : shown_) {
      const float a = alphaOf(s, now);
      const float vu = voiceU(s.v);
      if (std::fabs(vu - hiU) <= frameStep) continue;
      dispBlended(vu, blend_);
      place(blend_, vu, p.transform().scale);
      // SW.P4: the points a faint line does not need dropped (ui::PxPolyline: within 0.2 device px of the chord; the
      // traced frame is a point per device px): ~3x fewer ribbon vertices, the biggest share of a face's paint.
      ui::PxPolyline line(faint_, ui::kPathPxTolerance / std::max(p.transform().scale, 1e-3f));
      for (const Vec2& q : curve_) line.add(q);
      line.finish();
      p.polyline(faint_, 1.0f, ui::mulAlpha(th.face.signal, 0.28f * a));
    }
    // AQ.6: the glow ends at the display's live rect (its top: the well's edge), so that is all a moving voice changes.
    const ui::FaceTransform& tf = p.transform();
    p.drawList().pushClip({tf.origin.x + kDispLive.x0 * tf.scale, tf.origin.y + kDispLive.y0 * tf.scale,
                           tf.origin.x + kDispLive.x1 * tf.scale, tf.origin.y + kDispLive.y1 * tf.scale});
    p.beginGlow();
    // The glow density: every phase sampled during the last displayed frame, faint (where the reads landed). Each
    // sprite is fainter the more there are (∝ 1/n over all voices: n reads spread over a cycle overlap about n·7/150
    // sprites deep), so a chord of fast voices reads as a soft glow along the curve instead of a saturated stroke, and
    // a slow voice's few reads still show.
    uint32_t total = 0;
    for (const Shown& s : shown_) total += s.dying ? 0u : s.v.sampleCount;
    const float density = std::clamp(2400.0f / static_cast<float>(std::max(total, 1u)), 3.0f, 40.0f) / 48.0f;
    // BR.AM: a voice on the highlighted frame (within half a frame, as above) is drawn on the highlighted curve: its
    // points read that curve (wt::Heard::soundAt at the shown position), not the table again at its own position
    // with the live controls (hundreds of reads a voice, every paint pass).
    auto onCurve = [&](const Shown& s) {
      const float vu = voiceU(s.v);
      return std::fabs(vu - hiU) <= frameStep ? hiU : vu;
    };
    for (const Shown& s : shown_) {
      if (s.dying) continue;
      const float a = alphaOf(s, now);
      const float vu = onCurve(s);
      const Rgba gc = ui::withAlpha(th.face.glow, static_cast<uint32_t>(48.0f * density * a));
      // (pointAt per sample with the frame's geometry and gain once per voice)
      const FrameGeom g = geom(vu);
      const float k = g.a * dispGain();
      for (uint32_t i = 0; i < s.v.sampleCount; ++i) {
        const float ph = shapeAxis_ ? std::clamp(s.v.samples[i], 0.0f, 1.0f) : s.v.samples[i] - std::floor(s.v.samples[i]);
        p.glow({g.x0 + g.w * ph, g.cy - k * dispSoundAt(vu, ph)}, 3.5f, gc);
      }
    }
    for (const Shown& s : shown_) {
      const float a = alphaOf(s, now);
      const Vec2 d = pointAt(onCurve(s), s.v.phase);
      p.glow(d, 9.0f, ui::withAlpha(th.face.glow, static_cast<uint32_t>(150.0f * a)));
    }
    p.endGlow();
    p.drawList().popClip();
    for (const Shown& s : shown_) {
      const float a = alphaOf(s, now);
      const float vu = onCurve(s);
      const FrameGeom g = geom(vu);
      const Vec2 d = pointAt(vu, s.v.phase);
      const Vec2 bar[2] = {{d.x, g.cy - g.a - 2.0f}, {d.x, g.cy + g.a + 2.0f}};
      p.dashed(bar, 0.8f, 1.2f, 1.6f, ui::mulAlpha(th.face.signal, 0.45f * a));
      p.disc(d, 2.4f, ui::mulAlpha(th.face.signal, a));
      p.disc(d, 1.1f, ui::mulAlpha(ui::rgba(255, 255, 255), a));
      // The phase slider's tick for this voice (its read phase) when the phase input is wired.
      const float x = phaseX(s.v.phase - std::floor(s.v.phase));
      p.line({x, kPhaseY - 4.0f}, {x, kPhaseY + 4.0f}, 1.2f, wired ? ui::mulAlpha(th.face.signal, 0.9f * a) : 0);
    }
  }

  // ---- voices shown (with their fades) ----
  struct Shown {
    FaceVoice v;
    double born = 0.0;  // when it appeared (alpha rises over kFade)
    double died = 0.0;  // when it stopped (alpha falls over kFade), when dying
    bool dying = false;
    bool seen = false;  // in the last read
  };
  static float alphaOf(const Shown& s, double now) noexcept {
    const float in = std::clamp(static_cast<float>((now - s.born) / kFade), 0.0f, 1.0f);
    const float out = s.dying ? std::clamp(1.0f - static_cast<float>((now - s.died) / kFade), 0.0f, 1.0f) : 1.0f;
    return std::min(in, out);
  }

  // ---- gestures ----
  bool down(const FacePointer& e);
  bool move(const FacePointer& e);
  bool hover(const FacePointer& e);
  bool wheel(const FacePointer& e);
  bool harmonicDown(const FacePointer& e, int32_t part);
  void harmonicMove(Vec2 l);
  bool drawDown(const FacePointer& e);
  void publishStroke();  // the stroke's cycle (symmetry applied) -> the edited keyframe
  // bug-wavetable: the node tool
  enum class NodeGrab : uint8_t { None, Point, Bend };
  void ensureNodes() const;
  static Vec2 handleAt(const dsp::Curve& c, uint32_t i) noexcept;
  void nodeGrab(Vec2 l, float ppu, NodeGrab& kind, uint32_t& index) const;
  static double bendSign(const dsp::Curve& c, uint32_t i) noexcept;
  void publishNodes();
  template <class F>
  void nodeOnce(const char* label, F&& edit);
  void removeNode(uint32_t i);
  bool nodeDown(const FacePointer& e);
  void nodeMove(const FacePointer& e);
  void commitData(const char* label, const meta::WavetableData& d) {
    if (!target().editable()) return;
    target().begin(label);
    target().setData(meta::wavetableData(d));
    target().end();
  }
  // A keyframe at u from `cycle` into n (the gap it splits keeps its mode on both sides); returns its index.
  static size_t insertKeyframe(meta::WavetableData& n, float u, std::vector<float> cycle) {
    const size_t before = n.keyframes.size();
    size_t at = 0;
    while (at < n.keyframes.size() && n.keyframes[at].position <= u) ++at;
    const dsp::GapMode mode = at > 0 && at - 1 < n.gaps.size() ? n.gaps[at - 1] : dsp::GapMode::Spectral;
    n.keyframes.insert(n.keyframes.begin() + static_cast<std::ptrdiff_t>(at), {u, std::move(cycle)});
    if (!n.gaps.empty() || mode != dsp::GapMode::Spectral) {
      n.gaps.resize(before - 1, dsp::GapMode::Spectral);
      n.gaps.insert(n.gaps.begin() + static_cast<std::ptrdiff_t>(std::min(at, n.gaps.size())), mode);
      n.gaps.resize(n.keyframes.size() - 1, mode);
    }
    return at;
  }
  // Starts an edit of the edited keyframe's cycle (one undo step until Up): dragData_ holds the data, editK_ the
  // keyframe (made from the blended frame first when the position lies between keyframes), editBase_ its cycle.
  // bug-wavetable: every edit but the node tool's (`keepNodes`) drops the keyframe's nodes (they no longer describe
  // its cycle).
  bool beginEdit(const char* label, bool keepNodes = false) {
    refresh();
    MetaTarget& tg = target();
    if (!model_.ok() || !tg.editable()) return false;
    dragData_ = model_.data();
    if (virtual_) {
      if (dragData_.keyframes.size() >= dsp::kMaxKeyframes) {
        tg.notice("A wavetable holds at most 256 keyframes");
        return false;
      }
      const float u = std::clamp(static_cast<float>(param(meta::kWtPosition)), 0.0f, 1.0f);
      editK_ = insertKeyframe(dragData_, u, targetCycle_);
    } else {
      editK_ = static_cast<size_t>(selected_);
    }
    selected_ = static_cast<int32_t>(editK_);
    editBase_ = dragData_.keyframes[editK_].cycle;
    editBase_.resize(wt::kCycleLen, 0.0f);
    dragData_.keyframes[editK_].cycle = editBase_;
    if (!keepNodes) dragData_.keyframes[editK_].nodes.clear();
    tg.begin(label);
    begun_ = true;
    return true;
  }
  void publishEdit() { target().setData(meta::wavetableData(dragData_)); }

  // WT.2 / WT.4: Print — the shaping baked into the frame the position reads (meta::wavetablePrint: that keyframe's
  // cycle, or a new keyframe there; every other keyframe untouched) and every bakeable control (the shaping) back at
  // its default: one undo step. Built at the rate of the table the audio side plays (the face's own model: 48 kHz).
  // The printed keyframe becomes the selected one.
  void print() {
    MetaTarget& tg = target();
    if (!tg.editable()) return;
    const meta::Type& t = type();
    std::vector<double> params(t.params.size()), settings(t.settings.size());
    for (size_t i = 0; i < params.size(); ++i) params[i] = param(static_cast<uint32_t>(i));
    for (size_t i = 0; i < settings.size(); ++i) settings[i] = tg.setting(i);
    const double rate = heard_.active() ? heard_.table()->layout().sampleRate : 48000.0;
    auto printed = meta::wavetablePrint(tg.data(), params, settings, rate);
    if (!printed) {
      tg.notice(printed.error().message.starts_with("nothing to print") ? "Nothing to print: the shaping knobs are at their defaults"
                                                                        : std::string_view(printed.error().message));
      return;
    }
    tg.begin("Print Wavetable Frame");
    tg.setData(meta::wavetableData(printed->data));
    for (size_t i = 0; i < t.params.size(); ++i)
      if (t.params[i].bakeable && params[i] != t.params[i].def) tg.set(i, t.params[i].def);
    tg.end();
    selected_ = static_cast<int32_t>(printed->keyframe);
  }

  // ---- WT.7: the table selector ----
  void attach(FaceHost* host) override { host_ = host; }
  bool wantsText() const noexcept override { return typing_; }
  bool onText(const ui::TextEvent& e) override {
    if (!typing_) return false;
    typed_.insert(e.text());
    wakeTyping();
    return true;
  }
  void focusLost() override { cancelSave(); }  // (a press elsewhere: the save is not made)
  // The caret's blink while the name is typed: only the name bar repaints (with the live rects).
  bool update(double now) override {
    const bool b = typed_.blink(now, typing_);
    blinked_ = blinked_ || b;
    return b;
  }
  double nextWake() const noexcept override { return typed_.blinkDue(typing_); }
  bool movedRects(std::vector<Rect>& out) override {
    if (!blinked_) return false;
    blinked_ = false;
    liveRects(out);
    out.push_back(kNameCell);
    return true;
  }
  void wakeTyping() {
    if (host_ != nullptr && typing_) host_->faceNeedsUpdate(*this);
  }

  std::string shownName() const {
    refresh();
    return model_.data().name.empty() ? std::string("Init") : model_.data().name;
  }

  // The name in the bar: its size fitted to the bar (never below kNameMinText; a longer name is cut with "…"), measured
  // once per name and scale.
  void paintName(ui::FacePainter& p, const ui::Theme& th) {
    const bool hov = hovered_ == kNamePart;
    const Rect box{kNameCell.x0 + 1.5f, kNameCell.y0, kNameCell.x1 - 1.5f, kNameCell.y1};
    if (typing_) {
      p.roundedRect(kNameCell, 3.0f, ui::mulAlpha(th.face.value, 0.22f));
      typed_.paint(p, th, box, {.px = kNameText, .ink = th.face.ink});
      return;
    }
    if (hov) p.roundedRect(kNameCell, 3.0f, th.face.hover);
    const std::string name = shownName();
    if (name != nameOf_ || p.transform().scale != nameScale_) {
      nameOf_ = name;
      nameScale_ = p.transform().scale;
      const float room = box.x1 - box.x0 - 1.0f;
      const float w = p.textWidth(name, kNameText);
      namePx_ = w > room && w > 0.0f ? kNameText * room / w : kNameText;
      nameFit_ = name;
      if (namePx_ < kNameMinText) {
        namePx_ = kNameMinText;
        std::string cut = name;
        while (!cut.empty()) {
          while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80) cut.pop_back();  // UTF-8 whole
          if (!cut.empty()) cut.pop_back();
          if (p.textWidth(cut + "\xE2\x80\xA6", kNameMinText) <= room) break;
        }
        nameFit_ = cut + "\xE2\x80\xA6";
      }
    }
    p.text(centreOf(box), nameFit_, namePx_, hov ? th.face.value : th.face.ink);
  }

  // The bar's place in the host's device px, from a press on the selector (where the menus open).
  void rememberBar(const FacePointer& e) {
    const float k = e.pxPerUnit;
    barDev_ = {static_cast<int32_t>(std::lround(e.device.x + (kNameCell.x0 - e.local.x) * k)),
               static_cast<int32_t>(std::lround(e.device.y + (kNameCell.y0 - e.local.y) * k)),
               std::max(1, static_cast<int32_t>(std::lround((kNameCell.x1 - kNameCell.x0) * k))),
               std::max(1, static_cast<int32_t>(std::lround((kNameCell.y1 - kNameCell.y0) * k)))};
  }
  // A menu under the bar (false: no host with an overlay layer).
  bool openBarMenu(std::vector<ui::MenuItem> items) {
    ui::Widget* host = host_ != nullptr ? host_->hostWidget() : nullptr;
    ui::OverlayLayer* layer = host != nullptr ? ui::OverlayLayer::of(*host) : nullptr;
    if (layer == nullptr) return false;
    ui::OverlayOptions o;
    o.anchor = ui::OverlayLayer::anchorRect(*host, barDev_);
    o.placement = ui::Placement::Below;
    auto menu = std::make_unique<ui::Menu>(std::move(items), layer->uniqueName("wavetable-tables"));
    menu->setMinWidthPx(barDev_.w);
    (void)layer->open(std::move(menu), std::move(o));
    return true;
  }
  // A menu callback that runs `fn` only while this face lives (a menu may outlive the face that opened it).
  std::function<void()> guarded(std::function<void(WavetableFace&)> fn) {
    return [alive = std::weak_ptr<char>(alive_), self = this, fn = std::move(fn)] {
      if (!alive.expired()) fn(*self);
    };
  }

  // What ◀ ▶ step through: the factory tables in order, then the user's.
  struct Entry {
    bool user = false;
    size_t factory = 0;
    std::string name, path;
  };
  std::vector<Entry> entries() const {
    std::vector<Entry> out;
    const auto f = meta::wavetableFactory();
    for (size_t i = 0; i < f.size(); ++i) out.push_back({false, i, std::string(f[i].name), {}});
    if (Library* lib = target().userLibrary())
      for (Library::UserWavetable& u : lib->userWavetables()) out.push_back({true, 0, std::move(u.name), std::move(u.path)});
    return out;
  }
  // The entry the instance's table is (the last one loaded while its name still matches, else the first of that name);
  // −1: none (Init, or a name no entry has).
  int64_t currentEntry(const std::vector<Entry>& list) const {
    const std::string& name = model_.data().name;
    if (name.empty()) return -1;
    for (size_t i = 0; i < list.size(); ++i)
      if (list[i].name == name && list[i].user == lastUser_) return static_cast<int64_t>(i);
    for (size_t i = 0; i < list.size(); ++i)
      if (list[i].name == name) return static_cast<int64_t>(i);
    return -1;
  }
  void stepTable(int dir) {
    refresh();
    if (!target().editable()) return;
    const std::vector<Entry> list = entries();
    if (list.empty()) return;
    const auto n = static_cast<int64_t>(list.size());
    const int64_t at = currentEntry(list);
    const int64_t next = at < 0 ? (dir > 0 ? 0 : n - 1) : ((at + dir) % n + n) % n;
    loadEntry(list[static_cast<size_t>(next)]);
  }
  void loadEntry(const Entry& e) {
    meta::WavetableData d;
    if (!e.user) {
      d = meta::wavetableFactoryData(e.factory);
    } else {
      Library* lib = target().userLibrary();
      if (lib == nullptr) return;
      auto f = lib->readWavetable(e.path);
      auto parsed = f ? meta::parseWavetableData(*f->table) : Result<meta::WavetableData>(f.error());
      if (!parsed) {
        target().notice("Could not load " + e.name + ": " + parsed.error().message);
        return;
      }
      d = std::move(*parsed);
      d.name = e.name;  // (the file's name: what the User list shows)
    }
    lastUser_ = e.user;
    loadTable(d);
  }
  // Loading replaces the table data in one undo step; the knobs, settings and the position stay.
  void loadTable(const meta::WavetableData& d) {
    if (!target().editable()) return;
    commitData("Load Wavetable", d);
    selected_ = 0;
    atPosition_ = false;
    nodeSel_ = -1;
  }

  // The table menu: Init, the factory categories, User (each saved table: right-click deletes it).
  std::vector<ui::MenuItem> tableMenu() {
    refresh();
    const std::string& cur = model_.data().name;
    std::vector<ui::MenuItem> items;
    ui::MenuItem init = ui::MenuItem::item("Init", guarded([](WavetableFace& f) {
      auto d = meta::parseWavetableData(*meta::wavetableDefaultData());
      if (d) f.loadTable(*d);
    }));
    init.checked = cur.empty();
    items.push_back(std::move(init));
    items.push_back(ui::MenuItem::sep());
    const auto factory = meta::wavetableFactory();
    for (const std::string_view cat : meta::wavetableFactoryCategories()) {
      std::vector<ui::MenuItem> sub;
      for (size_t i = 0; i < factory.size(); ++i) {
        if (factory[i].category != cat) continue;
        ui::MenuItem it = ui::MenuItem::item(std::string(factory[i].name), guarded([i](WavetableFace& f) {
          f.loadEntry({false, i, std::string(meta::wavetableFactory()[i].name), {}});
        }));
        it.checked = !lastUser_ && cur == factory[i].name;
        sub.push_back(std::move(it));
      }
      items.push_back(ui::MenuItem::sub(std::string(cat), std::move(sub)));
    }
    items.push_back(ui::MenuItem::sep());
    std::vector<ui::MenuItem> user;
    Library* lib = target().userLibrary();
    if (lib == nullptr || lib->userLibrary().empty()) {
      ui::MenuItem none = ui::MenuItem::item("No User Library folder");
      none.enabled = false;
      user.push_back(std::move(none));
    } else {
      for (Library::UserWavetable& u : lib->userWavetables()) {
        Entry e{true, 0, u.name, u.path};
        ui::MenuItem it = ui::MenuItem::item(u.name, guarded([e](WavetableFace& f) { f.loadEntry(e); }));
        it.checked = lastUser_ && cur == u.name;
        it.context.push_back(ui::MenuItem::item("Delete \xE2\x80\x9C" + u.name + "\xE2\x80\x9D",
                                                guarded([e](WavetableFace& f) { f.deleteUser(e); })));
        user.push_back(std::move(it));
      }
      if (user.empty()) {
        ui::MenuItem none = ui::MenuItem::item("Nothing saved yet (Save adds the table)");
        none.enabled = false;
        user.push_back(std::move(none));
      }
    }
    items.push_back(ui::MenuItem::sub("User", std::move(user)));
    return items;
  }
  void openTableMenu(const FacePointer& e) {
    rememberBar(e);
    if (!openBarMenu(tableMenu())) target().notice("The table menu needs a window");
  }
  void deleteUser(const Entry& e) {
    Library* lib = target().userLibrary();
    if (lib == nullptr) return;
    if (Status st = lib->deleteWavetable(e.path); !st) target().notice("Could not delete " + e.name + ": " + st.error().message);
    else target().notice("Deleted the user table \xE2\x80\x9C" + e.name + "\xE2\x80\x9D");
  }

  // Save: the bar takes a name (the table's, all selected); Enter saves.
  void startSave() {
    refresh();
    Library* lib = target().userLibrary();
    if (lib == nullptr || lib->userLibrary().empty()) {
      target().notice("No User Library folder to save to: choose one in Preferences, Library");
      return;
    }
    if (!model_.ok()) return;
    typing_ = true;
    typed_.start(model_.data().name.empty() ? std::string("My Table") : model_.data().name);
    typed_.selectAll();
    wakeTyping();
  }
  void cancelSave() {
    typing_ = false;
    typed_.clear();
  }
  void commitSave() {
    std::string name = typed_.text();
    cancelSave();
    while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
    while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.erase(name.begin());
    Library* lib = target().userLibrary();
    if (name.empty() || lib == nullptr) return;
    const std::string path = lib->wavetablePath(name);
    std::error_code ec;
    if (!path.empty() && std::filesystem::exists(std::filesystem::path(std::u8string(path.begin(), path.end())), ec)) {
      // Overwrite asks: a menu under the bar.
      std::vector<ui::MenuItem> ask;
      ui::MenuItem q = ui::MenuItem::item("\xE2\x80\x9C" + name + "\xE2\x80\x9D is already under User");
      q.enabled = false;
      ask.push_back(std::move(q));
      ask.push_back(ui::MenuItem::sep());
      ask.push_back(ui::MenuItem::item("Replace It", guarded([name](WavetableFace& f) { f.saveAs(name); })));
      ask.push_back(ui::MenuItem::item("Cancel"));
      if (!openBarMenu(std::move(ask))) target().notice("A user table of that name exists: not replaced");
      return;
    }
    saveAs(name);
  }
  // Writes the table to User as `name` (replacing a file of that name) and names the instance's table after it.
  void saveAs(const std::string& name) {
    refresh();
    Library* lib = target().userLibrary();
    if (lib == nullptr || !model_.ok()) return;
    const std::string path = lib->wavetablePath(name);
    const std::u8string stemU8 = std::filesystem::path(std::u8string(path.begin(), path.end())).stem().u8string();
    meta::WavetableData d = model_.data();
    d.name.assign(stemU8.begin(), stemU8.end());
    auto r = lib->saveWavetable(d.name, meta::wavetableData(d));
    if (!r) {
      target().notice("Could not save " + d.name + ": " + r.error().message);
      return;
    }
    lastUser_ = true;
    if (d.name != model_.data().name) commitData("Name Wavetable", d);
    target().notice("Saved \xE2\x80\x9C" + d.name + "\xE2\x80\x9D under User");
  }

  // State read from the target (mutable: refreshed from const paths such as the static layers and the tile key).
  mutable wt::Model model_;
  mutable wt::Heard heard_;  // TMM.16: the published table, when the host knows it
  mutable wt::Heard ghostHeard_;  // BR.AM: the same at the modulated values (the ghost pass)
  mutable bool ghostPass_ = false;
  mutable int32_t selected_ = 0;
  mutable bool swept_ = false;       // AQ.11: the voices play a swept table (from the last look at the heard one)
  mutable bool atPosition_ = false;  // the edited keyframe follows the position (set by a position drag)
  mutable bool virtual_ = false;     // ... and none sits there: the blended frame, until the first edit
  mutable uint64_t targetKey_ = 0;
  mutable std::vector<float> targetCycle_;
  mutable wt::Spectrum1 targetSpec_;
  mutable std::vector<Vec2> curve_;
  std::vector<Vec2> faint_;  // SW.P4: a voice's faint frame, simplified (paintVoices)
  std::vector<Vec2> soundCurve_;  // WF.2: the sounding frame's drawn points and what they were traced from
  uint64_t soundCurveKey_ = 0;
  float soundCurveU_ = -1.0f, soundCurveW_ = 0.0f, soundCurveGain_ = 0.0f, soundCurveTilt_ = 0.0f;
  float tilt_ = 0.0f;  // WT.6: the stacked display's tilt above the default view, 0 … kTiltMax degrees (view state)
  // WT.6: a marker drag past its neighbours — the data it began with, the slot its cycle lands in, the pointer's y
  bool reorder_ = false;
  size_t reorderTo_ = 0;
  float reorderY_ = 0.0f;
  meta::WavetableData reorderBase_;
  mutable Glyphs glyphs_;
  std::vector<float> blend_;
  std::vector<float> sound_ = std::vector<float>(wt::kSoundPoints + 1, 0.0f);  // TMM.16: the sounding frame drawn
  bool soundValid_ = false;  // TMM.13-fix2: soundingAt's memo
  float soundU_ = 0.0f;
  uint64_t soundKey_ = 0;
  float shown_u_ = 0.0f;
  bool shownDraw_ = false, shownValid_ = false;
  std::vector<Shown> shown_;
  // the harmonic view and draw mode (view state, not document state)
  mutable uint32_t hFirst_ = 1, hCount_ = kDefaultBars;
  bool alt_ = false;          // Alt held over the face (the amplitude row in dB)
  uint32_t hoverBar_ = 1;     // the bar under the pointer
  Vec2 hoverLocal_{0.0f, 0.0f};
  wt::Tool tool_ = wt::Tool::None;
  uint32_t grid_ = 0;         // snap columns: 0 / 8 / 16 / 32
  // drags
  int32_t drag_ = kNone;
  bool begun_ = false;
  float labelScale_ = -1.0f;                // WT.4: the button labels' widths (world units) at this scale
  std::array<float, kButtonLabels> labelW_{};
  bool keyFocus_ = false;     // the last press was on the face's position slider, markers or draw controls: it takes keys
  bool markerFocus_ = false;  // ... on the position slider or a marker: Delete removes the selected keyframe
  float dragT_ = 0.0f;
  Vec2 last_{0.0f, 0.0f};
  meta::WavetableData dragData_;  // a marker drag (and every cycle edit) edits a copy of the data it began with
  // a cycle edit: the keyframe, its cycle when the edit began, its spectrum, the harmonics wanted and which are edited
  size_t editK_ = 0;
  std::vector<float> editBase_;
  wt::Spectrum1 editSpec_;
  std::vector<std::complex<double>> want_;
  std::vector<uint8_t> edited_;
  bool resetting_ = false;   // a right-button drag: bars go back to 0
  bool lineMode_ = false;    // Shift at the press: a straight line from the press
  uint32_t anchorBar_ = 0, lastBar_ = 0;
  float anchorVal_ = 0.0f, lastVal_ = 0.0f;
  wt::HarmonicWriter writer_;
  wt::Stroke stroke_;
  float strokeFrom_ = 0.0f;                     // bug-wavetable: where the stroke began (symmetry's driving half)
  uint32_t smooth_ = 0;                         // the pencil's smoothing level (wt::kSmoothWidths)
  wt::Symmetry sym_ = wt::Symmetry::Off;
  std::vector<double> smoothScratch_;
  // the node tool: the nodes shown (stored or fitted: nodesStored_), the cycle they render, the key they were made for
  mutable dsp::Curve nodes_ = wt::flatNodes();
  mutable std::vector<float> nodeCycle_ = std::vector<float>(wt::kCycleLen, 0.0f);
  mutable uint64_t nodesKey_ = 0;
  mutable bool nodesStored_ = false;
  dsp::Curve nodeEdit_ = wt::flatNodes();       // a node edit's curve
  NodeGrab nodeDrag_ = NodeGrab::None, nodeHoverKind_ = NodeGrab::None;
  uint32_t nodeIndex_ = 0, nodeHoverIndex_ = 0;
  int32_t nodeSel_ = -1;                        // the selected node (Delete removes it), -1: none
  float startDevY_ = 0.0f;
  double startBend_ = 0.0;
  float scrollGrab_ = 0.0f;  // the scrollbar drag: where on the thumb it was taken (in harmonics)
  // WT.7: the selector
  FaceHost* host_ = nullptr;
  std::shared_ptr<char> alive_ = std::make_shared<char>(0);  // menus' callbacks check it (guarded)
  bool typing_ = false;     // Save: the bar takes the name
  FaceTypeIn typed_{nullptr, 120};
  bool blinked_ = false;    // the caret blinked since the last movedRects
  bool lastUser_ = false;   // the last table loaded (or saved) is a user table (which entry a shared name is)
  ui::IRect barDev_{0, 0, 1, 1};  // the name bar in the host's device px at the last press on the selector
  std::string nameOf_, nameFit_;   // the name shown, as fitted (paintName)
  float nameScale_ = -1.0f, namePx_ = kNameText;
};

bool WavetableFace::voicesPolled(bool changed) {
  const double now = clockNow();
  if (changed) {
    for (Shown& s : shown_) s.seen = false;
    for (uint32_t i = 0; i < voiceCount_; ++i) {
      const FaceVoice& v = voiceBuf_[i];
      Shown* found = nullptr;
      for (Shown& s : shown_)
        if (s.v.slot == v.slot) found = &s;
      if (found == nullptr) {
        shown_.push_back({});
        found = &shown_.back();
        found->born = justBound_ ? now - kFade : now;  // sounding when the face appeared: shown at once
      } else if (found->dying) {
        found->born = now - static_cast<double>(alphaOf(*found, now)) * kFade;  // back before it faded out
      }
      found->v = v;
      found->dying = false;
      found->seen = true;
    }
    for (Shown& s : shown_)
      if (!s.seen && !s.dying) {
        s.dying = true;
        s.died = now;
        s.v.sampleCount = 0;  // its dot fades where it was; its reads are over
      }
  }
  justBound_ = false;
  // Drop the voices that have faded out.
  const size_t before = shown_.size();
  std::erase_if(shown_, [&](const Shown& s) { return s.dying && now - s.died >= kFade; });
  bool fading = shown_.size() != before;
  for (const Shown& s : shown_) fading = fading || s.dying || now - s.born < kFade;
  if (shown_.size() > 2 * kMaxVoices) shown_.erase(shown_.begin(), shown_.end() - 2 * kMaxVoices);
  // TMM.16: a new table published (a preview while a drag runs, the full table after), or another level heard.
  const uint64_t heardBefore = heard_.soundKey();
  followHeard();
  return changed || fading || heard_.soundKey() != heardBefore;
}

bool WavetableFace::down(const FacePointer& e) {
  refresh();
  const int32_t part = hitTest(e.local, e.pxPerUnit);
  const bool right = e.button == ui::PointerButton::Right;
  if (part == kNamePart || part == kSavePart || part == kPrevPart || part == kNextPart) rememberBar(e);  // WT.7
  if (typing_) {  // WT.7: a press in the name being typed edits it; Save again saves; anywhere else cancels
    if (!right && typed_.pointer(e)) {
      wakeTyping();
      return true;
    }
    if (part == kSavePart && !right) {
      commitSave();
      return true;
    }
    cancelSave();
  }
  if (right && part != kHarmAmp && part != kHarmPhase) return false;  // the host's menu
  markerFocus_ = part == kPositionPart || (part >= kKeyBase && part < kGapBase);
  keyFocus_ = markerFocus_ || part == kDrawPart || (part >= kTool0 && part < kTool0 + static_cast<int32_t>(kToolCount)) ||
              (part >= kGridPart && part <= kShiftPart) || (part >= kPdPart && part <= kBiasPart);
  if (part < 0) return false;
  MetaTarget& tg = target();
  const meta::WavetableData& d = model_.data();
  if (part <= kBiasPart) {
    if (e.clicks >= 2) {
      if (part == kPositionPart) {
        // Double-click on the track: a keyframe there, from the frame the table plays there (before the bake).
        if (!model_.ok() || !tg.editable()) return true;
        if (d.keyframes.size() >= dsp::kMaxKeyframes) {
          tg.notice("A wavetable holds at most 256 keyframes");
          return true;
        }
        const float u = std::clamp((kDisp.y1 - e.local.y) / (kDisp.y1 - kDisp.y0), 0.0f, 1.0f);
        meta::WavetableData n = d;
        selected_ = static_cast<int32_t>(insertKeyframe(n, u, model_.sourceCycle(u)));
        atPosition_ = false;
        commitData("Add Keyframe", n);
        drag_ = kNone;
        return true;
      }
      if (tg.editable()) tg.reset(static_cast<size_t>(part));
      drag_ = kNone;
      return true;
    }
    if (part == kPositionPart) atPosition_ = true;  // edits follow the position from now on
    drag_ = part;
    dragT_ = travel(part);
    last_ = e.device;
    begun_ = false;
    return true;
  }
  if (part >= kKeyBase && part < kGapBase) {
    selected_ = part - kKeyBase;
    atPosition_ = false;
    nodeSel_ = -1;  // (another keyframe's nodes)
    if (!model_.ok()) return true;
    if (e.clicks >= 2) {  // WT.6: a double-click deletes it (never the last)
      deleteKeyframe(static_cast<size_t>(part - kKeyBase));
      drag_ = kNone;
      return true;
    }
    drag_ = part;
    dragData_ = d;
    reorderBase_ = d;  // WT.6: what a reorder permutes
    reorder_ = false;
    dragT_ = d.keyframes[static_cast<size_t>(selected_)].position;
    last_ = e.device;
    begun_ = false;
    return true;
  }
  if (part >= kGapBase) {
    if (!model_.ok()) return true;
    meta::WavetableData n = d;
    n.gaps.resize(n.keyframes.size() - 1, dsp::GapMode::Spectral);
    auto& gm = n.gaps[static_cast<size_t>(part - kGapBase)];
    gm = gm == dsp::GapMode::Spectral ? dsp::GapMode::Crossfade : dsp::GapMode::Spectral;
    commitData(gm == dsp::GapMode::Crossfade ? "Crossfade Gap" : "Spectral Gap", n);
    return true;
  }
  if (part == kPrevPart || part == kNextPart) {  // WT.7: step through the tables
    stepTable(part == kNextPart ? 1 : -1);
    return true;
  }
  if (part == kNamePart) {
    openTableMenu(e);
    return true;
  }
  if (part == kSavePart) {
    startSave();
    return true;
  }
  if (part >= kWarpMode0 && part < kWarpMode0 + 3) {
    const double m = part - kWarpMode0;
    if (tg.editable() && tg.setting(meta::kWtWarpMode) != m) {
      tg.begin("Set Warp Mode");
      tg.setSetting(meta::kWtWarpMode, m);
      tg.end();
    }
    return true;
  }
  if (part == kModePhase || part == kModeShape) {  // TMM.8-fix: Shape mode is live
    const double m = part == kModeShape ? 1.0 : 0.0;
    if (tg.editable() && tg.setting(meta::kWtMode) != m) {
      tg.begin(m != 0.0 ? "Shape Mode" : "Phase Mode");
      tg.setSetting(meta::kWtMode, m);
      tg.end();
    }
    return true;
  }
  if (part == kPrintPart) {
    print();
    return true;
  }
  if (part == kOsPart) {  // TMM.8-fix: cycle auto → ×2 → ×4 → ×8 → ×16 → auto (one undo step, one compile)
    if (tg.editable()) {
      const double v = std::fmod(std::round(tg.setting(meta::kWtOversampling)) + 1.0, 5.0);
      tg.begin("Set Oversampling");
      tg.setSetting(meta::kWtOversampling, v);
      tg.end();
    }
    return true;
  }
  if (part >= kTool0 && part < kTool0 + static_cast<int32_t>(kToolCount)) {
    // A tool: draw mode with it (the lit one again: back to the stacked frames). View state: no undo step.
    const auto t = static_cast<wt::Tool>(part - kTool0 + 1);
    tool_ = tool_ == t ? wt::Tool::None : t;
    nodeSel_ = -1;
    nodeHoverKind_ = NodeGrab::None;
    return true;
  }
  if (part == kGridPart) {
    grid_ = grid_ == 0 ? 8u : (grid_ >= 32 ? 0u : grid_ * 2);
    return true;
  }
  if (part == kSmoothAmtPart) {  // bug-wavetable: the pencil's smoothing, off → 1 → 2 → 3 → off (view state)
    smooth_ = (smooth_ + 1) % wt::kSmoothLevels;
    return true;
  }
  if (part == kSymPart) {  // off → mirror → half-wave → off (view state)
    sym_ = static_cast<wt::Symmetry>((static_cast<uint32_t>(sym_) + 1) % wt::kSymmetryCount);
    return true;
  }
  if (part >= kSmoothNowPart && part <= kShiftPart) {  // the cycle's actions: one undo step per click
    static constexpr const char* kLabels[] = {"Smooth Cycle", "Invert Cycle", "Reverse Cycle", "Shift Cycle"};
    if (!beginEdit(kLabels[part - kSmoothNowPart])) return true;
    std::vector<float>& c = dragData_.keyframes[editK_].cycle;
    switch (part) {
      case kSmoothNowPart: wt::smoothCycle(c, wt::kSmoothStep, smoothScratch_); break;
      case kInvertPart: wt::invertCycle(c); break;
      case kReversePart: wt::reverseCycle(c); break;
      default: wt::rotateCycle(c, static_cast<int32_t>(wt::kCycleLen / 16) * ((e.mods & ui::mod::kShift) ? -1 : 1)); break;
    }
    publishEdit();
    tg.end();
    begun_ = false;
    return true;
  }
  if (part == kNormPart || part == kDcPart) {
    if (!model_.ok()) return true;
    meta::WavetableData n = d;
    bool& flag = part == kNormPart ? n.normalise : n.removeDc;
    flag = !flag;
    commitData(part == kNormPart ? (flag ? "Normalise" : "Don't Normalise") : (flag ? "Remove DC" : "Keep DC"), n);
    return true;
  }
  if (part == kHarmAmp || part == kHarmPhase) return harmonicDown(e, part);
  if (part == kHarmScroll) {
    const float span = kHarmX1 - kHarmX0;
    const float at = (e.local.x - kHarmX0) / span * wt::kHarmonicCount;  // in harmonics
    if (at < static_cast<float>(hFirst_) || at > static_cast<float>(hFirst_ + hCount_))  // off the thumb: centre it there
      setView(static_cast<int64_t>(std::lround(at - 0.5f * static_cast<float>(hCount_))), hCount_);
    scrollGrab_ = at - static_cast<float>(hFirst_);
    drag_ = kHarmScroll;
    begun_ = false;
    return true;
  }
  if (part == kDrawPart) return drawDown(e);
  if (part == kTiltPart) {  // WT.6: a vertical drag tilts the stack, a double-click resets (view state)
    if (e.clicks >= 2) {
      tilt_ = 0.0f;
      return true;
    }
    drag_ = kTiltPart;
    last_ = e.device;
    begun_ = false;
    return true;
  }
  return false;  // the frame: the host's (select, move, open)
}

bool WavetableFace::harmonicDown(const FacePointer& e, int32_t part) {
  const bool right = e.button == ui::PointerButton::Right;
  const bool amp = part == kHarmAmp;
  const bool reset = right || e.clicks >= 2;
  const char* label = reset ? "Reset Harmonics" : (amp ? "Edit Harmonics" : "Edit Phases");
  if (!beginEdit(label)) return true;
  wt::cycleSpectrum(editBase_, editSpec_);
  want_ = editSpec_.c;
  edited_.assign(wt::kHarmonicCount, 0);
  resetting_ = reset;
  lineMode_ = !reset && (e.mods & ui::mod::kShift) != 0;
  anchorBar_ = lastBar_ = barAt(e.local.x);
  anchorVal_ = lastVal_ = amp ? ampAt(e.local.y) : phaseAt(e.local.y);
  drag_ = part;
  harmonicMove(e.local);
  if (e.clicks >= 2) {  // a double-click resets one bar: done
    target().end();
    begun_ = false;
    drag_ = kNone;
  }
  return true;
}

// The harmonic edit at local point l: the bars from the last point (or, Shift, the press) to here get their values,
// and the keyframe's cycle is written from the cycle the edit began with.
void WavetableFace::harmonicMove(Vec2 l) {
  const bool amp = drag_ == kHarmAmp;
  const uint32_t bar = barAt(l.x);
  const float val = amp ? ampAt(l.y) : phaseAt(l.y);
  hoverBar_ = bar;
  auto setBar = [&](uint32_t h, float v) {
    const std::complex<double> base = editSpec_.c[h];
    if (resetting_) want_[h] = amp ? wt::withAmp(base, h, 0.0) : wt::withPhase(base, h, 0.0);
    else want_[h] = amp ? wt::withAmp(base, h, v) : wt::withPhase(base, h, v);
    edited_[h] = 1;
  };
  auto span = [&](uint32_t ha, float va, uint32_t hb, float vb) {
    const uint32_t lo = std::min(ha, hb), hi = std::max(ha, hb);
    for (uint32_t h = lo; h <= hi; ++h) {
      const float t = ha == hb ? 1.0f : static_cast<float>(static_cast<int64_t>(h) - ha) / static_cast<float>(static_cast<int64_t>(hb) - ha);
      setBar(h, va + t * (vb - va));
    }
  };
  if (lineMode_) {
    want_ = editSpec_.c;
    std::fill(edited_.begin(), edited_.end(), uint8_t{0});
    span(anchorBar_, anchorVal_, bar, val);
  } else {
    span(lastBar_, lastVal_, bar, val);
  }
  lastBar_ = bar;
  lastVal_ = val;
  writer_.write(editBase_, editSpec_, want_, edited_, dragData_.keyframes[editK_].cycle);
  publishEdit();
}

bool WavetableFace::drawDown(const FacePointer& e) {
  if (tool_ == wt::Tool::Nodes) return nodeDown(e);
  static constexpr const char* kLabels[] = {"Draw", "Draw", "Draw Line", "Draw Curve", "Draw"};
  if (!beginEdit(kLabels[static_cast<size_t>(tool_)])) return true;
  float x = 0.0f, v = 0.0f;
  drawCoords(e.local, x, v);
  strokeFrom_ = std::clamp(x, 0.0f, 1.0f);
  stroke_.begin(editBase_, tool_, grid_, x, v, wt::kSmoothWidths[smooth_]);
  publishStroke();
  drag_ = kDrawPart;
  return true;
}

void WavetableFace::publishStroke() {
  const auto c = stroke_.cycle();
  std::vector<float>& out = dragData_.keyframes[editK_].cycle;
  out.assign(c.begin(), c.end());
  wt::applySymmetry(out, sym_, strokeFrom_);
  publishEdit();
}

// ---- the node tool (bug-wavetable) ----

void WavetableFace::ensureNodes() const {
  refresh();
  if (nodesKey_ == targetKey_) return;
  nodesKey_ = targetKey_;
  nodeCycle_.resize(wt::kCycleLen);
  nodesStored_ = false;
  const auto& keys = model_.data().keyframes;
  if (!virtual_ && selected_ >= 0 && static_cast<size_t>(selected_) < keys.size()) {
    // The stored nodes, while they still render the keyframe's cycle (any other edit drops them; this also refuses
    // nodes another writer left behind).
    if (const std::optional<dsp::Curve> c = meta::wavetableNodeCurve(keys[static_cast<size_t>(selected_)].nodes)) {
      wt::renderNodes(*c, nodeCycle_);
      bool same = targetCycle_.size() == nodeCycle_.size();
      for (size_t i = 0; same && i < nodeCycle_.size(); ++i) same = nodeCycle_[i] == targetCycle_[i];
      if (same) {
        nodes_ = *c;
        nodesStored_ = true;
        return;
      }
    }
  }
  // Fitted to the drawing, rounded as the data stores it (the curve shown is the one the first edit applies).
  nodes_ = wt::fitNodes(targetCycle_);
  if (const std::optional<dsp::Curve> r = meta::wavetableNodeCurve(meta::wavetableNodeData(nodes_))) nodes_ = *r;
  wt::renderNodes(nodes_, nodeCycle_);
}

Vec2 WavetableFace::handleAt(const dsp::Curve& c, uint32_t i) noexcept {
  const double tm = 0.5 * (c.points[i].t + c.points[i + 1].t);
  return drawPoint(static_cast<float>(tm), static_cast<float>(wt::nodeValue(c, tm)));
}

// The node or handle under local point l (about 7 device px of reach; nodes first). The two ends are one node (0).
void WavetableFace::nodeGrab(Vec2 l, float ppu, NodeGrab& kind, uint32_t& index) const {
  const dsp::Curve& c = nodes_;
  const float lim = std::clamp(7.0f / std::max(ppu, 1e-3f), 2.0f, 8.0f);
  float best = lim;
  kind = NodeGrab::None;
  index = 0;
  for (uint32_t i = 0; i <= c.segments; ++i) {
    const Vec2 q = drawPoint(static_cast<float>(c.points[i].t), static_cast<float>(2.0 * c.points[i].y - 1.0));
    const float d = std::hypot(q.x - l.x, q.y - l.y);
    if (d <= best) best = d, kind = NodeGrab::Point, index = i == c.segments ? 0u : i;
  }
  if (kind == NodeGrab::Point) return;
  for (uint32_t i = 0; i < c.segments; ++i) {
    const Vec2 h = handleAt(c, i);
    const float d = std::hypot(h.x - l.x, h.y - l.y);
    if (d <= best) best = d, kind = NodeGrab::Bend, index = i;
  }
}

// +1 when a larger bend raises segment i's middle, -1 when it lowers it (the knob-curve editor's rule).
double WavetableFace::bendSign(const dsp::Curve& c, uint32_t i) noexcept {
  dsp::Curve a = c, b = c;
  a.shapes[i].bend -= 0.05;
  b.shapes[i].bend += 0.05;
  const double tm = 0.5 * (c.points[i].t + c.points[i + 1].t);
  return wt::nodeValue(b, tm) >= wt::nodeValue(a, tm) ? 1.0 : -1.0;
}

// nodeEdit_ -> the edited keyframe: its nodes (rounded as stored) and the cycle they render.
void WavetableFace::publishNodes() {
  meta::WavetableKeyframe& k = dragData_.keyframes[editK_];
  k.nodes = meta::wavetableNodeData(nodeEdit_);
  const std::optional<dsp::Curve> c = meta::wavetableNodeCurve(k.nodes);
  if (!c) {  // (every edit keeps the curve valid; never store nodes that do not read back)
    k.nodes.clear();
    return;
  }
  k.cycle.resize(wt::kCycleLen);
  wt::renderNodes(*c, k.cycle);
  publishEdit();
}

// A one-step node edit (remove, shape): `edit` changes nodeEdit_ (false: nothing to do).
template <class F>
void WavetableFace::nodeOnce(const char* label, F&& edit) {
  ensureNodes();
  nodeEdit_ = nodes_;
  if (!edit(nodeEdit_) || !wt::validNodes(nodeEdit_)) return;
  if (!beginEdit(label, true)) return;
  publishNodes();
  target().end();
  begun_ = false;
}

void WavetableFace::removeNode(uint32_t i) {
  nodeOnce("Remove Node", [&](dsp::Curve& n) {
    if (i == 0 || i >= n.segments) return false;  // the ends stay (they tie the cycle's start to its end)
    const dsp::Curve c = n;
    for (uint32_t k = i; k < c.segments; ++k) n.points[k] = c.points[k + 1];
    for (uint32_t k = i; k + 1 < c.segments; ++k) n.shapes[k] = c.shapes[k + 1];
    n.points[c.segments] = {};
    n.shapes[c.segments - 1] = {};
    n.segments = static_cast<uint8_t>(c.segments - 1);
    return true;
  });
  nodeSel_ = -1;
  nodeHoverKind_ = NodeGrab::None;
}

bool WavetableFace::nodeDown(const FacePointer& e) {
  ensureNodes();
  NodeGrab kind = NodeGrab::None;
  uint32_t i = 0;
  nodeGrab(e.local, e.pxPerUnit, kind, i);
  if (e.clicks >= 2) {
    // (On empty space the double-click's first click has already added a node there: this one removes it again.)
    if (kind == NodeGrab::Point) {
      if (i == 0) target().notice("The cycle's ends are one node: it stays");
      else removeNode(i);
    } else if (kind == NodeGrab::Bend) {
      nodeOnce("Segment Shape", [&](dsp::Curve& n) {
        dsp::CurveSegment& sg = n.shapes[i];
        const bool straight = sg.shape == dsp::CurveShape::Linear || sg.bend == 0.0;
        sg = straight ? dsp::CurveSegment{dsp::CurveShape::SCurve, 3.0} : dsp::CurveSegment{dsp::CurveShape::Linear, 0.0};
        return true;
      });
    }
    return true;
  }
  nodeEdit_ = nodes_;
  startDevY_ = e.device.y;
  if (kind == NodeGrab::None) {
    // A click on the line adds a node at the pointer, splitting the segment it lands in (both halves keep its shape),
    // and drags it.
    float x = 0.0f, v = 0.0f;
    drawCoords(e.local, x, v);
    wt::Stroke::snap(wt::Tool::Line, grid_, x, v);
    dsp::Curve& n = nodeEdit_;
    if (n.segments >= dsp::kMaxCurveSegments) {
      target().notice("A node cycle has at most 16 segments");
      return true;
    }
    uint32_t seg = 0;
    while (seg + 1 < n.segments && x > n.points[seg + 1].t) ++seg;
    const double t = x;
    if (t - n.points[seg].t < wt::kNodeGap || n.points[seg + 1].t - t < wt::kNodeGap) return true;  // on a node's phase
    if (!beginEdit("Add Node", true)) return true;
    for (uint32_t k = n.segments; k > seg; --k) n.points[k + 1] = n.points[k];
    for (uint32_t k = n.segments; k > seg; --k) n.shapes[k] = n.shapes[k - 1];
    n.points[seg + 1] = {t, std::clamp((static_cast<double>(v) + 1.0) * 0.5, 0.0, 1.0)};
    n.segments = static_cast<uint8_t>(n.segments + 1);
    publishNodes();
    nodeDrag_ = NodeGrab::Point;
    nodeIndex_ = seg + 1;
    nodeSel_ = static_cast<int32_t>(seg + 1);
    drag_ = kDrawPart;
    return true;
  }
  // A node or a handle: its drag begins (the undo step) with the first move.
  nodeDrag_ = kind;
  nodeIndex_ = i;
  if (kind == NodeGrab::Point) nodeSel_ = static_cast<int32_t>(i);
  startBend_ = kind == NodeGrab::Bend && nodeEdit_.shapes[i].shape != dsp::CurveShape::Linear ? nodeEdit_.shapes[i].bend : 0.0;
  drag_ = kDrawPart;
  begun_ = false;
  return true;
}

void WavetableFace::nodeMove(const FacePointer& e) {
  if (nodeDrag_ == NodeGrab::None) return;
  if (!begun_ && !beginEdit(nodeDrag_ == NodeGrab::Point ? "Move Node" : "Bend Segment", true)) {
    nodeDrag_ = NodeGrab::None;
    drag_ = kNone;
    return;
  }
  dsp::Curve& n = nodeEdit_;
  const uint32_t i = nodeIndex_;
  if (nodeDrag_ == NodeGrab::Point) {
    float x = 0.0f, v = 0.0f;
    drawCoords(e.local, x, v);
    wt::Stroke::snap(wt::Tool::Line, grid_, x, v);
    const double y = std::clamp((static_cast<double>(v) + 1.0) * 0.5, 0.0, 1.0);
    if (i == 0) {  // the ends: one node (its value; its phase stays at the cycle's start)
      n.points[0].y = n.points[n.segments].y = y;
    } else {
      n.points[i].t = std::clamp(static_cast<double>(x), n.points[i - 1].t + wt::kNodeGap, n.points[i + 1].t - wt::kNodeGap);
      n.points[i].y = y;
    }
  } else {
    // The knob-curve editor's bend: a straight segment becomes a power curve; the middle follows the pointer.
    dsp::CurveSegment& sg = n.shapes[i];
    if (sg.shape == dsp::CurveShape::Linear) sg.shape = dsp::CurveShape::Power;
    const double up = -(static_cast<double>(e.device.y) - startDevY_) / (30.0 * std::max(e.uiScale, 1e-3f));
    const double gain = sg.shape == dsp::CurveShape::Power ? 0.5 : 1.5;
    sg.bend = startBend_;
    sg.bend = std::clamp(startBend_ + bendSign(n, i) * up * gain, -24.0, 24.0);
  }
  if (wt::validNodes(n)) publishNodes();
}

bool WavetableFace::hover(const FacePointer& e) {
  // The pointer over the face without a drag: Alt (the dB view), the bar under it, where a stroke would land.
  const bool alt = (e.mods & ui::mod::kAlt) != 0;
  const uint32_t bar = barAt(e.local.x);
  const bool overRows = hovered_ == kHarmAmp || hovered_ == kHarmPhase;
  bool changed = alt != alt_ || (overRows && bar != hoverBar_);
  if (tool_ != wt::Tool::None && (hovered_ == kDrawPart || e.local.x != hoverLocal_.x || e.local.y != hoverLocal_.y))
    changed = changed || hovered_ == kDrawPart;
  // bug-wavetable: the node or handle under the pointer (highlighted; the cursor and the info follow it).
  NodeGrab nk = NodeGrab::None;
  uint32_t ni = 0;
  if (tool_ == wt::Tool::Nodes && hovered_ == kDrawPart) {
    ensureNodes();
    nodeGrab(e.local, e.pxPerUnit, nk, ni);
  }
  changed = changed || nk != nodeHoverKind_ || ni != nodeHoverIndex_;
  nodeHoverKind_ = nk;
  nodeHoverIndex_ = ni;
  alt_ = alt;
  if (overRows) hoverBar_ = bar;
  hoverLocal_ = e.local;
  return changed;
}

bool WavetableFace::wheel(const FacePointer& e) {
  const bool over = e.local.x >= kHarmX0 - 1.0f && e.local.x <= kHarmX1 + 1.0f && e.local.y >= kAmpY0 - 1.5f &&
                    e.local.y <= kScrollY + 1.8f;
  if (!over) return false;  // the canvas pans or zooms
  const float notches = std::fabs(e.wheel.y) >= std::fabs(e.wheel.x) ? e.wheel.y : -e.wheel.x;
  if (notches == 0.0f) return true;
  if (e.mods & ui::mod::kCtrl) {
    // Zoom about the bar under the pointer: wheel up = fewer, wider bars (√2 per notch).
    const float u = std::clamp((e.local.x - kHarmX0) / (kHarmX1 - kHarmX0), 0.0f, 1.0f);
    const float pivot = static_cast<float>(hFirst_) + u * static_cast<float>(hCount_);
    // On the √2 ladder (8, 11, 16, 23, 32, 45, 64, … 724, 1024), so the powers of two come back exactly.
    double steps = std::round(static_cast<double>(notches));
    if (steps == 0.0) steps = notches > 0.0f ? 1.0 : -1.0;  // a fine (trackpad) notch still moves one rung
    const double level = std::round(2.0 * std::log2(static_cast<double>(hCount_))) - steps;
    const double count = std::round(std::pow(2.0, 0.5 * level));
    const auto n = std::clamp<int64_t>(static_cast<int64_t>(count), kMinBars, wt::kHarmonicCount);
    setView(static_cast<int64_t>(std::lround(pivot - u * static_cast<float>(n))), n);
  } else {
    // Scroll: an eighth of the view per notch (at least one bar); wheel up = towards the low harmonics.
    const int64_t step = std::max<int64_t>(1, hCount_ / 8);
    setView(static_cast<int64_t>(hFirst_) - static_cast<int64_t>(std::lround(notches * static_cast<float>(step))), hCount_);
  }
  hoverBar_ = barAt(e.local.x);
  return true;
}

bool WavetableFace::move(const FacePointer& e) {
  if (drag_ == kNone) return hover(e);
  MetaTarget& tg = target();
  if (drag_ == kHarmAmp || drag_ == kHarmPhase) {
    if (begun_) harmonicMove(e.local);
    return true;
  }
  if (drag_ == kDrawPart) {
    hoverLocal_ = e.local;
    if (tool_ == wt::Tool::Nodes) {
      nodeMove(e);
      return true;
    }
    if (!begun_) return true;
    float x = 0.0f, v = 0.0f;
    drawCoords(e.local, x, v);
    stroke_.to(x, v);
    publishStroke();
    return true;
  }
  if (drag_ == kHarmScroll) {
    const float at = (e.local.x - kHarmX0) / (kHarmX1 - kHarmX0) * wt::kHarmonicCount;
    setView(static_cast<int64_t>(std::lround(at - scrollGrab_)), hCount_);
    return true;
  }
  if (drag_ == kTiltPart) {  // WT.6: down tilts the view up (the full 45° over the display's height, ≥ 150 px)
    const float dy = e.device.y - last_.y;
    last_ = e.device;
    const float span = std::max((kDisp.y1 - kDisp.y0) * e.pxPerUnit, 150.0f * e.uiScale);
    tilt_ = std::clamp(tilt_ + dy / span * kTiltMax, 0.0f, kTiltMax);
    return true;
  }
  if (drag_ >= kKeyBase && drag_ < kGapBase) {
    // WT.6: the pointer past a neighbour's marker (by 4 units): a reorder — the keyframes as they were, a drop line
    // where the cycle lands (on release, one undo step); back between them: a move again.
    const size_t k = static_cast<size_t>(drag_ - kKeyBase);
    const auto& keys = reorderBase_.keyframes;
    const float u = (kDisp.y1 - e.local.y) / (kDisp.y1 - kDisp.y0);
    constexpr float kPast = 4.0f / (kDisp.y1 - kDisp.y0);
    const bool past = (k + 1 < keys.size() && u > keys[k + 1].position + kPast) || (k > 0 && u < keys[k - 1].position - kPast);
    if (past && tg.editable()) {
      if (!reorder_ && begun_) {  // the move so far is undone: the reorder is its own step
        tg.cancel();
        begun_ = false;
        dragData_ = reorderBase_;
      }
      reorder_ = true;
      reorderTo_ = reorderSlot(reorderBase_, k, u);
      reorderY_ = std::clamp(e.local.y, kDisp.y0 - 6.0f, kDisp.y1 + 6.0f);
      last_ = e.device;
      return true;
    }
    reorder_ = false;
  }
  const bool horizontal = drag_ == kPhasePart;
  const float dpx = horizontal ? e.device.x - last_.x : -(e.device.y - last_.y);
  last_ = e.device;
  if (dpx == 0.0f || !tg.editable()) return true;
  const float fine = (e.mods & ui::mod::kShift) ? 0.1f : 1.0f;
  // Travel per device px: the control's extent on screen, never less than 150 logical px for the whole range.
  const float extent = horizontal ? kDisp.x1 - kDisp.x0 : (isKnobPart(drag_) ? 60.0f : kDisp.y1 - kDisp.y0);
  const float span = std::max(extent * e.pxPerUnit, 150.0f * e.uiScale);
  dragT_ += dpx / span * fine;
  if (drag_ >= kKeyBase) {
    // A keyframe marker: its position between its neighbours (Ctrl: on the dense frames).
    const size_t k = static_cast<size_t>(drag_ - kKeyBase);
    auto& keys = dragData_.keyframes;
    const float lo = k > 0 ? keys[k - 1].position : 0.0f, hi = k + 1 < keys.size() ? keys[k + 1].position : 1.0f;
    dragT_ = std::clamp(dragT_, 0.0f, 1.0f);
    float u = dragT_;
    if (e.mods & ui::mod::kCtrl) {
      const float f = static_cast<float>(std::max<uint32_t>(dragData_.frames, 2) - 1);
      u = std::round(u * f) / f;
    }
    u = std::clamp(u, lo, hi);
    if (u == keys[k].position) return true;
    keys[k].position = u;
    if (!begun_) {
      tg.begin("Move Keyframe");
      begun_ = true;
    }
    tg.setData(meta::wavetableData(dragData_));
    return true;
  }
  const meta::ParamSpec& spec = type().params[static_cast<size_t>(drag_)];
  if (spec.wraps) dragT_ -= std::floor(dragT_);
  else dragT_ = std::clamp(dragT_, 0.0f, 1.0f);
  if (!begun_) {
    static constexpr const char* kLabels[] = {"Set Phase", "Set Position", "Set Fold", "Set Warp", "Set Sync",
                                              "Set Phase Distortion", "Set Drive", "Set Bias"};
    tg.begin(kLabels[drag_]);
    begun_ = true;
  }
  tg.set(static_cast<size_t>(drag_), spec.wraps ? meta::travelToValue(spec, dragT_)
                                                : faceTravelToValue(tg, type(), static_cast<size_t>(drag_), dragT_));
  return true;
}

void WavetableFace::describe(int32_t part, std::string& title, std::string& body) const {
  if (isDepthPart(part)) return MetaFace::describe(part, title, body);  // MD.2
  char buf[360];
  auto value = [&](uint32_t i) { return param(i); };
  if (part == kPhasePart) {
    title = "Phase";
    std::snprintf(buf, sizeof buf, "Read phase %.3f, added to the phase input. Drag left / right (Shift: fine); double-click resets.",
                  value(meta::kWtPhase));
  } else if (part == kPositionPart) {
    title = "Position";
    std::snprintf(buf, sizeof buf,
                  "%.3f between the first and the last keyframe. Drag up / down (Shift: fine); double-click adds a keyframe here.",
                  value(meta::kWtPosition));
  } else if (part == kFoldPart) {
    title = "Fold";
    std::snprintf(buf, sizeof buf,
                  "%.3f: a sine wavefolder, theta %.1f pi (up to 24 folds at 1; half the knob is 1/3, 8 folds). Baked into "
                  "the table (live when modulated). Drag up / down; double-click resets.",
                  value(meta::kWtFold), dsp::foldShape(value(meta::kWtFold)).theta / kPi);
  } else if (part == kWarpPart) {
    title = "Warp";
    std::snprintf(buf, sizeof buf, "%+.3f, baked into the table, live when modulated (the switch below picks bend / mirror / pulse width). Double-click resets.",
                  value(meta::kWtWarp));
  } else if (part == kSyncPart) {
    title = "Sync";
    std::snprintf(buf, sizeof buf, "%.3f: the cycle read %.2fx per period (hard sync), baked into the table (live when modulated). Double-click resets.",
                  value(meta::kWtSync), 1.0 + 15.0 * value(meta::kWtSync));
  } else if (part >= kWarpMode0 && part < kWarpMode0 + 3) {
    static constexpr const char* kNames[] = {"Bend", "Mirror", "Pulse width"};
    title = std::string("Warp mode: ") + kNames[part - kWarpMode0];
    std::snprintf(buf, sizeof buf, "How warp reshapes the read. Click to choose.");
  } else if (part == kModePhase) {
    title = "Phase mode";
    std::snprintf(buf, sizeof buf, "The input is a phase: the table is read through one cycle per period.");
  } else if (part == kModeShape) {
    title = "Shape mode";
    std::snprintf(buf, sizeof buf, "The input as a signal through the table (a waveshaper, anti-aliased): x from -1 to 1 "
                                   "reads the curve left to right.");
  } else if (part == kPdPart) {
    title = "Phase distortion";
    std::snprintf(buf, sizeof buf, "%+.3f: bends the read phase smoothly (a + pd sin(2 pi a) / 2 pi): + hurries the "
                                   "cycle's ends, - its middle. Baked (live when modulated). Double-click resets.",
                  value(meta::kWtPd));
  } else if (part == kDrivePart) {
    title = "Drive";
    std::snprintf(buf, sizeof buf, "%.3f: tanh saturation after the fold, gain %.1f, level-compensated (a sine keeps "
                                   "its loudness: the knob changes the colour). Baked (live when modulated). "
                                   "Double-click resets.",
                  value(meta::kWtDrive), dsp::kDriveMaxGain * value(meta::kWtDrive));
  } else if (part == kBiasPart) {
    title = "Bias";
    std::snprintf(buf, sizeof buf, "%+.3f: bends the wave asymmetrically (even harmonics: a sine gains its 2nd) and "
                                   "offsets it into the fold and the drive. Baked (live when modulated). Double-click resets.",
                  value(meta::kWtBias));
  } else if (part == kTiltPart) {
    title = "Table view";
    std::snprintf(buf, sizeof buf, "Drag down to tilt the view (up to 45 degrees, now %.0f), up to lower it; "
                                   "double-click resets.", static_cast<double>(tilt_));
  } else if (part == kPrintPart) {
    title = "Print";
    std::snprintf(buf, sizeof buf, "Bakes the shaping (fold, warp, sync, phase distortion, drive, bias) into this frame "
                                   "(the one the position reads: its keyframe, or a new keyframe there) and resets those "
                                   "knobs; every other keyframe stays as it was. One undo step.");
  } else if (part == kOsPart) {
    title = "Oversampling";
    std::snprintf(buf, sizeof buf, "%s. Modulated fold / warp / sync and Shape mode run oversampled. Click to change.",
                  std::round(target().setting(meta::kWtOversampling)) == 0.0
                      ? "auto (x8 when fold is modulated, x16 with warp or sync, x2 in Shape mode)"
                      : "fixed");
  } else if (part == kNamePart) {  // WT.7
    title = "Wavetable: " + shownName();
    std::snprintf(buf, sizeof buf, "Click for the tables: Init, the factory tables by category, your saved ones under User "
                                   "(right-click one to delete it). Loading keeps every knob.");
  } else if (part == kPrevPart || part == kNextPart) {
    title = part == kPrevPart ? "Previous table" : "Next table";
    std::snprintf(buf, sizeof buf, "Loads the %s table (the factory tables, then yours), keeping every knob.",
                  part == kPrevPart ? "previous" : "next");
  } else if (part == kSavePart) {
    title = "Save table";
    std::snprintf(buf, sizeof buf, "Type a name and press Enter: saved to the User Library's Wavetables folder, listed "
                                   "under User. Esc cancels.");
  } else if (part == kHarmAmp || part == kHarmPhase || part == kHarmScroll) {
    const uint32_t h = hoverBar_;
    const float a = wt::harmonicAmp(targetSpec_, h);
    const float ph = wt::harmonicPhase(targetSpec_, h) / kPi;
    title = part == kHarmScroll ? std::string("Harmonic view") : (h == 0 ? std::string("DC") : "Harmonic " + std::to_string(h));
    char amp[48];
    if (a > 1e-6f) std::snprintf(amp, sizeof amp, "%.3f (%.1f dB)", a, 20.0 * std::log10(a));
    else std::snprintf(amp, sizeof amp, "0 (absent)");
    std::snprintf(buf, sizeof buf,
                  "%s %s, phase %+.2fpi. Drag paints (Shift: a line); right-click or double-click resets. Wheel scrolls, "
                  "Ctrl+wheel zooms; showing %u-%u of 0-1023.",
                  virtual_ ? "Blended frame:" : (std::string("Keyframe ") + std::to_string(selected_ + 1) + ":").c_str(), amp,
                  ph, hFirst_, hFirst_ + hCount_ - 1);
  } else if (part >= kTool0 && part < kTool0 + static_cast<int32_t>(kToolCount)) {
    static constexpr const char* kNames[] = {"Pencil", "Line", "Smooth curve", "Nodes"};
    title = std::string("Draw: ") + kNames[part - kTool0];
    if (part - kTool0 == 3)
      std::snprintf(buf, sizeof buf, "Edits the edited keyframe's cycle as nodes with bendable segments (fitted to the "
                                     "drawing). Click again (or Esc) for the frames.");
    else
      std::snprintf(buf, sizeof buf, "Draws the edited keyframe's cycle in the display. Click again (or Esc) for the frames.");
  } else if (part == kDrawPart) {
    // bug-wavetable: the readout at the pointer — the phase, the drawing's value and the sounding value there.
    float x = 0.0f, v = 0.0f;
    drawCoords(hoverLocal_, x, v);
    x = std::clamp(x, 0.0f, 1.0f);
    const float drawn = targetCycle_.empty() ? 0.0f : targetCycle_[std::min<size_t>(static_cast<size_t>(x * wt::kCycleLen), wt::kCycleLen - 1)];
    const float heard = sound_[std::min<size_t>(static_cast<size_t>(std::lround(x * wt::kSoundPoints)), wt::kSoundPoints)];
    char at[96];
    std::snprintf(at, sizeof at, "Phase %.3f: drawn %+.3f, heard %+.3f. ", x, drawn, heard);
    const std::string where = virtual_ ? std::string(" The first edit makes a keyframe here from the blended frame.") : std::string();
    if (tool_ == wt::Tool::Nodes) {
      ensureNodes();
      const dsp::Curve& c = nodes_;
      title = virtual_ ? "Nodes (a new keyframe)" : "Nodes of keyframe " + std::to_string(selected_ + 1);
      if (nodeHoverKind_ == NodeGrab::Point && nodeHoverIndex_ <= c.segments) {
        const dsp::CurvePoint& q = c.points[nodeHoverIndex_];
        std::snprintf(buf, sizeof buf, "%sNode %u at phase %.3f, %+.3f. Drag moves it%s; double-click or Delete removes it.",
                      at, nodeHoverIndex_ + 1, q.t, 2.0 * q.y - 1.0,
                      nodeHoverIndex_ == 0 ? " (the cycle's ends: one node, its value only)" : "");
      } else if (nodeHoverKind_ == NodeGrab::Bend && nodeHoverIndex_ < c.segments) {
        static constexpr const char* kShapes[] = {"straight", "exponential", "logarithmic", "power", "S-curve", "joined"};
        const dsp::CurveSegment& sg = c.shapes[nodeHoverIndex_];
        std::snprintf(buf, sizeof buf, "%sSegment %u: %s, bend %+.2f. Drag up / down bends it; double-click %s.", at,
                      nodeHoverIndex_ + 1, kShapes[std::min<size_t>(static_cast<size_t>(sg.shape), 5)], sg.bend,
                      sg.shape == dsp::CurveShape::Linear || sg.bend == 0.0 ? "makes it an S-curve" : "straightens it");
      } else {
        std::snprintf(buf, sizeof buf, "%s%u node%s%s. A click on the display adds a node (drag to place it); each edit is "
                                       "one undo step.%s",
                      at, static_cast<uint32_t>(c.segments), c.segments == 1 ? "" : "s", nodesStored_ ? "" : ", fitted to the drawing (dashed: the first edit applies them)",
                      where.c_str());
      }
    } else {
      title = virtual_ ? "Draw (a new keyframe)" : "Draw keyframe " + std::to_string(selected_ + 1);
      std::snprintf(buf, sizeof buf, "%sDrag to draw; each stroke is one undo step.%s", at,
                    virtual_ ? " The first stroke makes a keyframe here from the blended frame." : "");
    }
  } else if (part == kSmoothAmtPart) {
    title = "Pencil smoothing";
    static constexpr const char* kLevels[] = {"Off: the raw pencil", "Light", "Medium", "Strong"};
    std::snprintf(buf, sizeof buf, "%s. Click for the next (off, light, medium, strong): a freehand stroke is smoothed as "
                                   "you draw (off the snap grid).", kLevels[std::min<uint32_t>(smooth_, 3)]);
  } else if (part == kSymPart) {
    title = "Symmetry";
    static constexpr const char* kModes[] = {"Off", "Mirror: the cycle reads the same backwards",
                                             "Half-wave: the second half is the first upside down (odd harmonics only)"};
    std::snprintf(buf, sizeof buf, "%s. Click for the next. A stroke's half drives the other.",
                  kModes[std::min<uint32_t>(static_cast<uint32_t>(sym_), 2)]);
  } else if (part == kSmoothNowPart) {
    title = "Smooth";
    std::snprintf(buf, sizeof buf, "Smooths the whole cycle a step (periodic: the wrap stays seamless). One undo step per click.");
  } else if (part == kInvertPart) {
    title = "Invert";
    std::snprintf(buf, sizeof buf, "Turns the cycle upside down. One undo step.");
  } else if (part == kReversePart) {
    title = "Reverse";
    std::snprintf(buf, sizeof buf, "Reads the cycle backwards. One undo step.");
  } else if (part == kShiftPart) {
    title = "Shift";
    std::snprintf(buf, sizeof buf, "Moves the cycle a sixteenth later (Shift-click: earlier). One undo step per click.");
  } else if (part == kGridPart) {
    title = "Snap grid";
    if (grid_ == 0) std::snprintf(buf, sizeof buf, "Off. Click: 8, 16, 32 columns (values in steps of 2/n), off.");
    else std::snprintf(buf, sizeof buf, "%u columns, values in steps of 2/%u. Click for the next.", grid_, grid_);
  } else if (part == kNormPart) {
    title = "Normalise";
    std::snprintf(buf, sizeof buf, "%s: every keyframe scaled to a peak of 1 in the table (the drawing is kept).",
                  model_.data().normalise ? "On" : "Off");
  } else if (part == kDcPart) {
    title = "Remove DC";
    std::snprintf(buf, sizeof buf, "%s: the table's frames centred on 0 (the drawing is kept).", model_.data().removeDc ? "On" : "Off");
  } else if (part >= kKeyBase && part < kGapBase) {
    const size_t k = static_cast<size_t>(part - kKeyBase);
    title = "Keyframe " + std::to_string(k + 1);
    const float p = k < model_.data().keyframes.size() ? model_.data().keyframes[k].position : 0.0f;
    std::snprintf(buf, sizeof buf, "At %.3f. Click selects, drag moves (Ctrl: snap to frames), Delete removes.", p);
  } else if (part >= kGapBase) {
    const size_t g = static_cast<size_t>(part - kGapBase);
    const auto& gaps = model_.data().gaps;
    const bool spectral = g >= gaps.size() || gaps[g] == dsp::GapMode::Spectral;
    title = spectral ? "Spectral morph" : "Crossfade";
    std::snprintf(buf, sizeof buf, "Between keyframes %zu and %zu. Click to switch to %s.", g + 1, g + 2,
                  spectral ? "a crossfade" : "a spectral morph");
  } else {
    title = "Wavetable";
    std::snprintf(buf, sizeof buf, "%zu keyframe%s, %u frames. Its menu's Open Group opens it to its atoms.",
                  model_.data().keyframes.size(), model_.data().keyframes.size() == 1 ? "" : "s", model_.frames());
  }
  body = buf;
}

}  // namespace

std::unique_ptr<MetaFace> makeWavetableFace(const meta::Type& t) { return std::make_unique<WavetableFace>(t); }

}  // namespace pq::views

namespace pq::views {

bool wavetableShown(const MetaFace& f, WavetableShown& out) {
  const auto* w = dynamic_cast<const WavetableFace*>(&f);
  if (w == nullptr || !w->shownValid()) return false;
  out.values.assign(w->shownCurve().begin(), w->shownCurve().end());
  out.position = w->shownU();
  out.drawMode = w->shownDrawMode();
  out.level = w->shownLevel();
  out.heard = w->shownHeard();
  out.table = w->shownTable();
  out.idleAxis = w->shownIdleAxis();
  out.tilt = w->shownTilt();
  out.reordering = w->shownReordering();
  out.stack.clear();
  for (uint32_t d = 0; d < w->stackFrames(); ++d) {
    const auto fr = w->stackFrame(d);
    out.stack.emplace_back(fr.begin(), fr.end());
  }
  return true;
}

}  // namespace pq::views
