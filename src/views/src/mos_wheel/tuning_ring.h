#pragma once

// TW.2b (docs/plans/TW.md 4): any tuning on a ring, which the MOS wheel's window shows in the circle's place for a scale: 1/1 at
// the top, then clockwise by pitch to the equave; a dot and a spoke per note, a slice per step coloured by its size, the
// ratio (else the cents) of each note outside, and the notes that sound glow as on the MOS circle (NoteLights).
//
//   - A label stands clear of the others (it moves out by a line or two) or is left out; above kMaxLabels notes only the
//     ones pointed at and sounding have one. What is pointed at is always written in the middle.
//   - A click on a note sounds it (onAudition). "Play scale" goes up one equave on a timer and takes over whatever the tuning
//     has become meanwhile.
//   - Nothing is painted while nothing changes; a hover repaints the two dots, their labels and the middle.
//
// No document dependency. UI thread only.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "pq/tuning/rational.h"
#include "pq/tuning/tuning.h"
#include "pq/ui/controls.h"
#include "pq/ui/widget.h"
#include "pq/views/mos_wheel/note_lights.h"

namespace pq::views {

// "perfect fifth" (3/2): the first common name of a just interval, else its colour name; empty: it has none.
std::string justIntervalName(const tuning::Rational& r);
// "5/4"; and with the powers written out when that is long and only 2 and 3 are in it: "3^12/2^19".
std::string ratioText(const tuning::Rational& r);
std::string shortRatio(const tuning::Rational& r);
// "386.3 ¢".
std::string centsText(double cents);

class TuningRing : public ui::Widget, public NoteLights {
public:
  static constexpr int32_t kMaxLabels = 24;
  static constexpr double kStepSeconds = 0.25;  // Play scale: from note to note
  static constexpr float kClickMs = 400.0f;

  explicit TuningRing(std::string name = "ring");

  // `centre`: what stands in the middle ("/17"). The same again changes nothing.
  void setTuning(const tuning::Tuning& t, std::string centre);
  int32_t degreeCount() const noexcept { return static_cast<int32_t>(notes_.size()); }
  double centsOf(int32_t degree) const noexcept;  // degreeCount(): the equave
  const std::string& labelOf(int32_t degree) const;  // its ratio, else its cents
  const std::string& centreText() const noexcept { return centre_; }

  std::function<void(double hz, float ms)> onAudition;  // to be heard
  std::function<void(int32_t degree)> onHover;          // the note under the pointer (−1: none)

  void setHighlight(int32_t degree);  // lit from outside (the pane's overtone under the pointer); −1: none
  int32_t highlight() const noexcept { return highlight_; }
  int32_t hoveredNote() const noexcept { return hover_; }
  void sound(int32_t degree, float ms = kClickMs);  // heard and lit

  void playScale();  // from 1/1 up to the equave; while it runs: stops it
  void stopScale();
  bool scalePlaying() const noexcept { return playStep_ >= 0; }

  void noteOn(uint64_t id, int64_t degree, double hz, double holdSeconds = 0.0) override;
  void noteOff(uint64_t id) override;
  float glowOf(int32_t degree) const noexcept { return glows_.level(degree); }

  // --- geometry (device px, from the last layout) ---
  ui::Vec2 dotPos(int32_t degree) const;
  int32_t noteAt(ui::Vec2 p) const;
  // The labels that stand round the ring (empty rects: left out), and how often it was painted (tests).
  const std::vector<ui::Rect>& labelRects() const noexcept { return labels_; }
  uint64_t paints() const noexcept { return paints_; }

  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onHoverChanged(bool hovered) override;
  void onFrame(double now) override;
  void onTimer(uint32_t id) override;
  ui::InfoText info() const override;
  ui::Cursor cursorAt(ui::Vec2 pos) const override;

private:
  struct Note {
    double cents = 0.0;
    std::optional<tuning::Rational> ratio;
    std::string label;  // round the ring
    bool inCents = false;  // the label is `size`
    std::string size;   // "386.3 ¢"
    bool operator==(const Note&) const = default;
  };
  struct Slice {
    double from = 0.0, to = 0.0;  // turns from the top, clockwise
    ui::Rgba colour = 0;
  };
  struct Geometry {
    ui::Vec2 centre{};
    float radius = 0.0f, hub = 0.0f;
  };

  Geometry geometry() const;
  double angleOf(int32_t degree) const noexcept;
  bool place(const ui::PaintContext& ctx, const Geometry& g, int32_t degree, ui::Rect& out) const;
  void placeLabels(const ui::PaintContext& ctx, const Geometry& g);
  void setHover(int32_t degree);
  void damageNote(int32_t degree);
  void kick();
  void stepScale();

  std::vector<Note> notes_;
  std::vector<Slice> slices_;
  std::string centre_;
  double equave_ = 1200.0;
  double span_ = 1200.0;  // cents of one turn: the equave, or an octave for a scale whose equave is not above 1/1
  double referenceHz_ = tuning::kDefaultReferenceHz;

  std::vector<ui::Rect> labels_;  // per note; placed when the scale, the size or the fonts changed
  bool labelsDirty_ = true;
  ui::IRect labelsFor_{};
  ui::FontId labelFont_ = ui::kNoFont;
  std::vector<ui::Rect> taken_;    // paint scratch
  std::vector<ui::Vec2> points_;

  ui::Button* play_ = nullptr;
  ui::Label* hint_ = nullptr;
  int32_t hover_ = -1, highlight_ = -1;
  int32_t playStep_ = -1;  // the next note of the running scale
  uint32_t playTimer_ = 0;

  NoteGlows glows_;
  bool animating_ = false;
  uint64_t paints_ = 0;
};

}  // namespace pq::views
