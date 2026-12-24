#pragma once

// VS.5: the EQ brush: the EQ of what is shown (doc::PaintTarget: a track's, a group's, the master's), painted where and when it is
// wanted (docs/plans/VS.md "EQ: brush mode", "VS.4b"; pq/document/eq_brush.h how paint becomes bands, edit_eq_brush.h the strokes in
// their lanes, and whose bands are whose: the user's own on that EQ are neither shown nor touched here).
//
//   drag             paints with the strip's strength (Cut | Boost), size and softness; going over the same place twice in one
//                    stroke does nothing more. One undo step per stroke, written after the button is let go
//   wheel            the brush's size; Alt + drag: size (sideways) and softness (upwards)
//   Ctrl held        the strokes that are there (or setSelecting): click selects one, drag moves it (Shift: only along one
//                    axis); the strip's strength and Cut | Boost then change that one
//   Static | Dynamic (VS.11)  what the next stroke is, and turns the selected one. A dynamic stroke's bands act while the sound
//                    there is over their Threshold: it is set from what is printed under the stroke (thresholdsFor), then in the
//                    strip. No picture of it before it is played: the paint is a tint alone, its line is dashed
//   Delete           the selected stroke goes; right click: the one under the pointer
//   while it plays   (VS.23) the picture runs on under the hand: a stroke is painted over what passes there, also while the pointer is
//                    still. Where the song jumps under it the brush is lifted: nothing is painted between the two places
//   Esc              the stroke or the move in progress: as if it had not begun; else nothing is selected any more
//
// Drawn: a ring as large as the brush and, inside, where it is half as strong; the paint as a tint (also where no sound was
// printed yet), blue where it takes away and amber where it adds. Of the strokes that are there only the one that is pointed at,
// selected or moved has its tint and a line along its middle (or an edge: held()); with `middles` every one has that line.
// VS.15: behind a Track Delay the picture has the sound later than the lanes that act on it. Here every tick is a lane's; the map
// the pane hands over is told about it (inLanes()), so a stroke acts on the sound it was painted over, and is drawn, found and
// moved where that is.
// While painting, the picture itself shows the result (preview()): the sound follows with the edit, when the button is let go
// — a compile per pointer move, for bands that are not known before the stroke is whole, would be of no use.
//
// Finding a stroke's bands (doc::BrushFitJob) takes less than a millisecond for a dab and up to some hundred for a scribble over
// a whole song. So a stroke that was let go waits: a little is done at once and in every frame after it (turn()), most often it
// is through within the first. Its tint and the picture stay as they were until its lanes are there; after kPatience the tint
// breathes: not heard yet (a stroke that is there has no tint). Playback that reaches it before plays the song
// without it, as before the stroke; it comes in, whole, with the edit. Meanwhile:
//   the next stroke         can be painted; strokes enter the document in the order they were painted, each its own undo step,
//                           each on the track it was painted on, whatever is shown by then
//   undo                    takes back the newest one, as if it were there, and nothing else
//   every other command and edit, a press anywhere but on this picture, saving, exporting, closing the window
//                           finds them done: they are finished first, however long that takes (a scribble: some 0.2 s)
//   another gesture         (a knob held, in the store) begins after them; one that was there before is not mixed with them:
//                           they wait for its end
// Undo and edits are the document store's doing, wherever they come from (doc::LateEdits).
//
// UI thread.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "eq_brush_gain.h"
#include "plot_tool.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/paint_eq.h"
#include "pq/views/view_context.h"
#include "tool_strip.h"

namespace pq::views::visualizer {

class EqBrushTool final : public PlotTool, private doc::LateEdits {
public:
  static constexpr float kSlop = 4.0f;             // logical px a press on a stroke moves before it is a drag
  static constexpr double kSizePerNotch = 0.25;    // octaves of the size itself: four notches double it
  static constexpr double kSoftPerPx = 1.0 / 120.0;  // Alt + drag

  // `strip` outlives this.
  EqBrushTool(ViewContext& ctx, ToolStrip& strip) : ctx_(ctx), strip_(strip) { ctx_.store().setLateEdits(this); }
  ~EqBrushTool() override {
    if (ctx_.store().lateEdits() == this) ctx_.store().setLateEdits(nullptr);  // (what still waits is gone: finish() first)
  }
  EqBrushTool(const EqBrushTool&) = delete;
  EqBrushTool& operator=(const EqBrushTool&) = delete;

  // What is painted on (an invalid track: nothing, the tool is not in hand). A gesture that is going on ends. The strip shows the
  // brush's own settings while there is one, and then again what it showed before.
  void setTarget(const doc::PaintTarget& t);
  const doc::PaintTarget& target() const noexcept { return target_; }
  // Where what its lanes do is in the picture (preview() is in their ticks).
  void setTime(const LaneTime& t);
  // A stroke made or took this EQ: from now on it is the one of that track, whatever comes after it in the chain later. (Not
  // always target(): something else may be shown by the time a stroke lands.)
  std::function<void(const doc::PaintTarget&)> onEq;
  // After every edit of the document.
  void documentChanged();
  // The strip's controls were turned (ToolStrip::onSettings, while this tool is in hand).
  void settingsTurned(ToolStrip::Phase p);
  // As if Ctrl were held.
  void setSelecting(bool on);
  bool selecting() const noexcept { return selecting_ || ctrl_; }

  const std::vector<doc::PaintedStroke>& strokes() const noexcept { return strokes_; }
  const doc::PaintedStroke* selected() const noexcept { return selected_ ? &*selected_ : nullptr; }
  bool painting() const noexcept { return state_ == State::Painting; }
  bool holding() const noexcept { return state_ != State::Idle || open_; }  // a gesture is going on

  // Set by the window: the Threshold for each track of a dynamic stroke, from the sound that is printed under it on `t` (something
  // else may be shown by the time it lands).
  std::function<std::vector<double>(const doc::PaintTarget& t, const doc::BrushFit& fit)> thresholdsFor;

  // Strokes that were let go and are not in the document yet.
  size_t waiting() const noexcept { return waiting_.size(); }
  // Set by the window: turn() is wanted in the next frame.
  std::function<void()> turnWanted;
  // Some of the work on them, about `turnMs`; the edit of one that is found.
  void turn(double now = 0.0);  // seconds, the frame's
  static constexpr double kTurnMs = 5.0;
  static constexpr double kPatience = 0.3, kBreath = 1.2;  // seconds: until the tint of a stroke that waits breathes; one breath
  double turnMs = kTurnMs;
  // All of it.
  void finish();

  bool pointer(const ui::PointerEvent& e, const PlotMap& map) override;
  void leave() override;
  bool cancel() override;
  bool key(const ui::KeyEvent& e) override;
  void paint(ui::PaintContext& ctx, const PlotMap& map) override;
  void lines(const PlotMap& map, const std::function<void(const Line&)>& draw) const override;
  void held(const std::function<void(const Held&)>& f) const override;
  bool sizing() const override { return state_ == State::Sizing; }
  bool leaps() const override { return state_ == State::Painting; }
  bool timing() const override { return state_ == State::Painting || state_ == State::Pressed || state_ == State::Moving; }
  ui::Cursor cursorAt(ui::Vec2 p, const PlotMap& map) const override;
  std::shared_ptr<const RowGain> preview() const override { return preview_; }

private:
  static PaintSettings first() noexcept {
    PaintSettings s;
    s.strength = -doc::brushDb(0.3, false);  // an eraser of 30 %: a line's 12 dB would be a hole
    return s;
  }
  enum class State : uint8_t { Idle, Painting, Sizing, Pressed, Moving };
  struct Waiting {
    std::shared_ptr<GrowingStroke> stroke;
    double cell = 8.0;
    doc::PaintTarget target;
    std::optional<doc::BrushFitJob> job;   // none yet: those before it are not in the document, and take bands too
    bool found = false;
    uint64_t place = 0;                    // VS.32: DocumentStore::nextPlace, when it was let go
  };
  PlotMap inLanes(const PlotMap& map) const {
    PlotMap out = map;
    out.time = time_;
    return out;
  }
  doc::EqBrush brushAt(const PlotMap& map) const noexcept;
  const doc::PaintedStroke* strokeUnder(ui::Vec2 p, const PlotMap& map) const noexcept;
  void paintTo(const ui::PointerEvent& e, const PlotMap& map);
  void finishPaint();
  bool start(Waiting& w);
  void showPaint();
  void land();
  // This EQ was made: the strokes that wait for a new one on that track go into it, so that one is made.
  void made(const doc::PaintTarget& t);
  void moveTo(const ui::PointerEvent& e, const PlotMap& map);
  void showMove();
  void finishMove();
  void resize(double size, double softness, const PlotMap& map);
  void ringTo(std::optional<ui::Vec2> p, const PlotMap& map);
  ui::IRect ringRect(ui::Vec2 p, const PlotMap& map) const noexcept;
  void hoverStroke(const doc::PaintedStroke* s);
  void select(const doc::PaintedStroke* s);
  void answer();
  void selectNear(const doc::PaintedStroke& was, Ticks by, double octaves, bool dynamic);
  std::vector<double> thresholdsOf(const doc::PaintTarget& t, const doc::BrushFit& fit) const;
  void show(RowGainPtr p);
  bool dispatch(const doc::ops::EditResult& r, const char* label, uint64_t late = 0);  // `late`: a stroke's place
  void remove(doc::PaintedStroke s);
  // doc::LateEdits: the strokes that wait
  static constexpr const char* kLabel = "EQ Brush";
  size_t late() const noexcept override { return waiting_.size(); }
  std::string_view lateLabel() const noexcept override { return kLabel; }
  uint64_t latePlace() const noexcept override { return waiting_.back().place; }
  void finishLate() override { finish(); }
  void dropLate() override;
  void letStrokesOn(const doc::PaintTarget& t);
  void end(bool keep);
  void redraw() { if (damage) damage({}); }
  void paintDisc(ui::PaintContext& ctx, const PlotMap& map) const;
  // The picture has its strokes as clouds: the views draw an edge round the one that is pointed at or selected (held()), else it is tinted here.
  bool soft() const noexcept { return marks == MarkLook::Cloud || marks == MarkLook::Contours; }
  bool lined(bool lit) const noexcept { return middles || (lit && !soft()); }  // a line along a stroke's middle
  template <class Db>
  void tint(ui::PaintContext& ctx, const PlotMap& map, double from, double to, double cellPx, double fullDb, float strength, Db&& column) const;

  ViewContext& ctx_;
  ToolStrip& strip_;
  doc::PaintTarget target_;
  LaneTime time_;
  std::optional<doc::PaintEq> eq_;
  std::vector<doc::PaintedStroke> strokes_;
  std::optional<doc::PaintedStroke> selected_, hover_;
  PaintSettings mine_ = first(), lines_;  // the strip's, while the tool is in hand and while it is not
  bool selecting_ = false, ctrl_ = false;

  State state_ = State::Idle;
  std::optional<ui::Vec2> ring_;           // where the ring is drawn
  ui::PointerEvent press_;
  std::shared_ptr<GrowingStroke> stroke_;  // Painting
  uint32_t run_ = 0;                       // … PlotMap::run
  int64_t turn_ = 0;                       // … PlotMap::turn
  std::optional<double> heard_;            // … the tick it was painted to last, as heard
  double heardHz_ = 0.0;
  bool down_ = false;                      // … the mask's pen is there
  double cell_ = 8.0;                      // … its tint's cells, device px
  std::vector<Waiting> waiting_;           // in the order they were painted
  double now_ = 0.0, waitsSince_ = 0.0;    // of turn(): the last one, and when the first of waiting_ was begun (0: not since a frame)
  float breath_ = 1.0f;                    // how strong the tint of what waits is
  PaintSettings before_;                   // Sizing: at the press
  double pressTick_ = 0.0, pressRow_ = 0.0;
  Ticks movedBy_ = 0;                      // Moving
  double movedOct_ = 0.0;
  RowGainPtr is_;                          // … the EQ as it is
  std::optional<doc::PaintEq> will_;       // … and as it would be
  RowGainPtr preview_;
  bool open_ = false;                      // the store's gesture is this tool's (the strip's strength)
};

}  // namespace pq::views::visualizer
