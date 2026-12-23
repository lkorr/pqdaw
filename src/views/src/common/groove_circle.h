#pragma once

// GL.2 (docs/plans/BR13.md "GL.2", ticket 2026-12-13_18-31-25): the GROOVE CIRCLE — a track groove section drawn as a
// rhythm circle in the tuning MOS circle's look (pq/views/mos_wheel/mos_circle.h: the same ring, strokes, palette, type,
// dots and control placement, through the shared helpers in mos_wheel/circle_paint.h). It differs only where rhythm
// needs it:
//
//          3L 5s  2:1  over 1 bar                         title: the edited layer's figure, its L : s, its span
//                     LsLssLss                             the edited layer's word as it sounds
//                     ╭──── ● ────╮                        12 o'clock = the cycle's start (the downbeat dot, red)
//                   ╱ L ╲      ╱ s  ╲                      onsets at their PLAYED angle (the warped times), the ring
//                  │  ╭── ● ──╮      │                     between them as L / s coloured slices, a faint polygon
//                  │  │  ╱    │      │                     through the onsets, faint ticks outside the rim at the
//                   ╲ ╰───────╯     ╱                      straight divisions (where the steps are written)
//                     ╰───────────╯                        both layers: two rings, the BAR layer outside, the beat
//                                                          layer inside; the one not edited dimmer
// GL.6 (the layers nest: doc groove.h "Layers"): the title is the section's meter ("7 × 3 · 2+2+3  over 1 bar", then
// the edited layer's MOS or swing); with the bar layer on, the inner ring is the beat layer NESTED in the bar — its n
// sub-beats inside each of the N beats as they play (both layers), all the way round (one turn = the bar), each beat's first sub-beat ticked
// strong; the outer ring marks the starts of the N beats' conventional grouping (pq/core/meter_grouping.h) with a long
// tick (where the Drum Sequencer anchors kick and snare).
//
// Playhead: a hand from the centre sweeping CLOCKWISE (one turn per cycle of its ring), the downbeat at 12 o'clock; each
// onset's dot glows as the hand passes it and fades (the TU.2 glow look). It reads the transport (`playhead`) at the
// display rate — frames only while the transport plays (and once more after it stops) — and damages only itself; stopped,
// nothing runs (SW.P5: no poll): its host calls transportChanged on view_change::kTransport (play, locate), which starts
// the frames or repaints the dim hands where the transport now rests.
//
// Modes (GL.2: doc::GrooveMos::rotation = the mode, brightest first in generator order): a drag on the edited ring
// turns through them — one mode per 1 / (mode count) of a turn, clockwise darker, wrapping — as one gesture (onMode
// Live per step, Commit on release, Cancel on Esc / capture loss). (GC.1: the ◀ ▶ buttons went; the groove panel's
// mode slider under the circle steps them: groove_controls.h ModeSlider.)
//
// Markers (BR22.L): with `onMarker` set (the groove window), a dot of the edited ring is dragged round the circle: it says
// which node and where the pointer is in that layer's cycle; the owner edits (the window: its curve's node drag). The
// downbeat stays at 12 o'clock and a drag past it goes no further. A press on the ring between the dots is the mode drag.
//
// Input: setGroove(layers, edited layer, section start, signature beat / bar ticks); no document dependency (the groove
// block turns onMode into edits). UI thread only.

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "pq/core/time.h"
#include "pq/document/groove.h"
#include "pq/ui/widget.h"

namespace pq::views::groove {

class GrooveCircle : public ui::Widget {
public:
  enum class Gesture : uint8_t { Live, Commit, Cancel };

  explicit GrooveCircle(std::string name = "groove-circle");

  // What is shown: the section's layers, the edited one, where its cycles start (song ticks), the beat and bar of the
  // signature there (the title's span words). `present` false: no section (an empty ring and a hint).
  void setGroove(const doc::GrooveLayers& layers, doc::GrooveLayer edited, Ticks start, Ticks beat, Ticks bar, bool present = true);
  // GU3: a small one (a row of the groove window): the rings and hands alone, filling the widget; no title or letters.
  void setCompact(bool on) noexcept { compact_ = on; }
  // The song tick playing now (nullopt: stopped) — read each frame while playing; and the stopped position (the hand is
  // drawn there, dim, while stopped).
  std::function<std::optional<Ticks>()> playhead;
  std::function<Ticks()> stoppedAt;
  // A mode change (a ring drag: Live per step, then Commit or Cancel).
  std::function<void(int32_t mode, Gesture)> onMode;

  enum class MarkerPhase : uint8_t { Begin, Move, End, Cancel };
  struct MarkerAt {
    int node = -1;           // index into doc::grooveNodes(edited layer)
    double tick = 0.0;       // where the marker would sit for the pointer, as a node's dst (ticks into the layer's cycle)
    double pxPerTick = 0.0;  // device px along the ring there
  };
  // A marker's drag; Begin returns whether one starts. Unset: the markers are not draggable.
  std::function<bool(MarkerPhase, const MarkerAt&, const ui::PointerEvent&)> onMarker;
  // The step whose marker is under `p` (on the edited ring, one that can move); -1: none.
  int markerHit(ui::Vec2 p) const;
  int hoveredMarker() const noexcept { return marker_ >= 0 ? marker_ : hover_; }

  // --- what is shown (tests) ---
  struct Ring {
    bool on = false;
    doc::GrooveLayer layer = doc::GrooveLayer::Beat;
    Ticks period = 0;
    std::vector<double> onset;    // played phase 0 … 1 of each step's start (onset[0] = 0)
    std::vector<double> written;  // written phase of each step's start
    std::vector<uint8_t> cls;     // 0 long / only class, 1 short
    std::vector<uint8_t> mark;    // GL.6: per step, 1 where a long tick goes (bar ring: a group start; nested beat
                                  // ring: a beat's first sub-beat); empty: none
    float radius = 0.0f;          // device px (last layout)
  };
  const Ring& ring(doc::GrooveLayer l) const noexcept { return l == doc::GrooveLayer::Bar ? bar_ : beat_; }
  std::string word() const;        // the edited layer's word ("LsLssLss"; "8 steps" without a MOS)
  std::string titleText() const;   // "8  3L 5s  2:1  over 1 bar", "7 × 3 · 2+2+3  over 1 bar"
  int32_t mode() const noexcept;   // the edited layer's (0 = brightest); 0 without a MOS
  int32_t modeCount() const noexcept;
  // The hand's angle on ring `l` (radians clockwise from 12 o'clock, 0 … 2π) at the last frame; nullopt: no hand.
  std::optional<double> handAngle(doc::GrooveLayer l) const noexcept;
  float glowOf(doc::GrooveLayer l, size_t step) const noexcept;
  bool animating() const noexcept { return animating_; }
  // Geometry (device px, last layout): the centre, a point on the edited ring at angle `a`.
  ui::Vec2 centre() const;
  ui::Vec2 ringPoint(doc::GrooveLayer l, double angle) const;

  // --- widget ---
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  bool holdsMoves() const noexcept override { return dragging_ || marker_ >= 0; }
  bool onKey(const ui::KeyEvent& e) override;
  void onCaptureLost() override;
  void onHoverChanged(bool hovered) override;
  void onInteractionCancelled() override;
  void onFrame(double now) override;
  ui::InfoText info() const override;
  // Starts its clock (frames while the transport plays): once it is in a tree.
  void start() { kick(); }
  // The transport was started, stopped or located (view_change::kTransport): frames while it plays, else the dim hands
  // repaint where it rests if that moved.
  void transportChanged();
  // Reads the playhead now (what a frame does: the hands and glows), and repaints (tests, scenes).
  void samplePlayhead() {
    sample(0.0);
    markDirty();
  }
  ui::Cursor cursorAt(ui::Vec2 pos) const override;

private:
  struct Geometry {
    ui::Vec2 centre{};
    float outer = 0.0f, inner = 0.0f;
  };
  void layout() const;
  void rebuild(Ring& r, const doc::Groove& g, doc::GrooveLayer l);
  void rebuildNested(Ring& r);  // GL.6: the beat ring nested in the bar layer's beats
  const doc::Groove& edited() const noexcept;
  const Ring& editedRing() const noexcept { return ring(edited_); }
  bool onRing(ui::Vec2 p) const;
  float ringRadius(doc::GrooveLayer l) const noexcept { return l == doc::GrooveLayer::Bar || !bar_.on ? geo_.outer : geo_.inner; }
  bool nested() const noexcept { return edited_ == doc::GrooveLayer::Beat && !beat_.mark.empty(); }
  int nodeOf(size_t step) const;  // the edited layer's node a step of its ring is; -1: a pinned one
  MarkerAt markerAt(size_t step, double turns) const;
  void setHover(int step);
  void kick();
  void showStopped();
  void sample(double now);  // the playhead now: hand angles and glows

  doc::GrooveLayers layers_;
  doc::GrooveLayer edited_ = doc::GrooveLayer::Beat;
  Ticks start_ = 0, beat_t_ = 0, bar_t_ = 0;
  bool present_ = false;
  bool compact_ = false;
  Ring bar_, beat_;
  mutable Geometry geo_;
  mutable ui::IRect geoRect_{};
  mutable float geoScale_ = 0.0f;
  mutable std::vector<ui::Vec2> scratch_;

  // the playhead
  std::optional<Ticks> tick_;      // the last frame's (playing)
  bool playing_ = false;
  bool animating_ = false;
  std::optional<Ticks> shownStop_;  // DQ.1b: the stopped position the dim hands were last drawn at
  std::vector<float> glowBar_, glowBeat_;

  // a ring drag
  bool dragging_ = false;
  double dragAngle_ = 0.0;  // the pointer's unwrapped angle since the press (radians, clockwise positive)
  double lastAngle_ = 0.0;
  int32_t dragBase_ = 0, dragMode_ = 0;

  // a marker drag (dragAngle_ / lastAngle_ too)
  int marker_ = -1, hover_ = -1;  // steps of the edited ring
  double markerTurns_ = 0.0;      // the marker's place at the press (0 … 1)
};

}  // namespace pq::views::groove
