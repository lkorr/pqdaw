#pragma once

// VS.5: the EQ brush: the EQ of what is shown (doc::PaintTarget: a track's, a group's, the master's), painted where and when it is
// wanted (docs/plans/VS.md "EQ: brush mode", "VS.4b"; pq/document/eq_brush.h how paint becomes bands, edit_eq_brush.h the strokes in
// their lanes, and whose bands are whose: the user's own on that EQ are neither shown nor touched here).
//
//   the shape        (VS.42) a Bell is painted, as below; with another one in hand a drag draws a line: where the filter's cutoff, the shelf's corner or
//                    the middle of the Band Pass is at each moment (eq_path.h, pq/document/edit_eq_path.h). Before and after it the filter does
//                    nothing. Drawn over the same time once more the movement is another one there. The wheel is its slope, a Band Pass' width,
//                    a shelf's strength. The picture shows what it does as it is drawn, and it is in the document as soon as the button is up
//   drag             paints with the strip's strength (Cut | Boost), size and softness. Each pass over a place adds that strength, within
//                    a stroke and over strokes that are there (VS.16, eq_brush.h "the mask", edit_eq_brush.h OVER OTHERS). One undo step per
//                    stroke, written after the button is let go
//   Erase            (VS.41) beside Cut | Boost: the same brush takes away what was painted, whatever bands it is spread over (pq/document/
//                    eq_eraser.h), with each pass the strip's strength of what is there; static and dynamic strokes, those with a sidechain or set
//                    by hand too. Not the EQ's lines, nor its filters, however often it goes over them. A click takes what is lit under the
//                    pointer as a whole: a line that is marked (kGrab), else the stroke; the box there says so. Where the picture has gone on
//                    since, under a pointer that stands still, nothing is lit, and a click erases what is under the brush, as any press.
//                    A stroke is selected (Ctrl) with the eraser in hand: it is still in hand after it
//   wheel            the brush's size; Alt + drag: size (sideways) and softness (upwards)
//   Ctrl held        the strokes that are there (or setSelecting): click selects one, drag moves it (Shift: only along one
//                    axis); the strip's strength is then all of that one's dB, and it and Cut | Boost change it. With none selected
//                    it is one pass's
//   Static | Dynamic (VS.11)  what the next stroke is, and turns the selected one. A dynamic stroke's bands act while the sound
//                    there is over their Threshold: it is set from what is printed under the stroke (thresholdsFor), then in the
//                    strip. No picture of it before it is played: the paint is a tint alone, its line is dashed
//   Delete           the selected stroke goes; right click: the one under the pointer
//   while it plays   (VS.23) the picture runs on under the hand: a stroke is painted over what passes there, also while the pointer is
//                    still. Where the song jumps under it the brush is lifted: nothing is painted between the two places
//   Esc              the stroke or the move in progress: as if it had not begun; else nothing is selected any more
//   in vain          (VS.49) where nothing comes of a press or a stroke (no band is free, nothing to erase, too weak) the box at
//                    the pointer says why in a few words, the status line at length
//
// Drawn: a ring as large as the brush (blue, amber, the eraser's white) and, inside, where it is half as strong; the paint as a tint (also where no sound was
// printed yet), blue where it takes away and amber where it adds. Of the strokes that are there only the one that is pointed at,
// selected or moved has its tint and a line along its middle (or an edge: held()); with `middles` every one has that line.
// VS.15: behind a Track Delay the picture has the sound later than the lanes that act on it. Here every tick is a lane's; the map
// the pane hands over is told about it (inLanes()), so a stroke acts on the sound it was painted over, and is drawn, found and
// moved where that is.
// While painting, the picture itself shows the result (preview()).
//
// VS.49: IT IS HEARD WHILE IT IS PAINTED, too. With the first paint the store's gesture is this tool's, and what the stroke takes is made: bands at rest, one
// compile, and none where the EQ has free ones with lanes (doc::ops::readyStroke). From then on the stroke as far as it goes, one bell for each pass (doc::LiveBells), is laid into them some thirty times
// a second (hear(): makeStroke with StrokeHeard, on the other thread; DocumentStore::dispatchReplacing): points of lanes and no more, so nothing is compiled. A step begins
// when the one before is in, and not sooner than twice the time that took: a long scribble is heard a little later, and no frame waits for it. When the button is up
// the gesture is left to the stroke (DocumentStore::leaveGesture), which is found as well as any and takes the last step's place, without what was made in vain: one undo
// step. Esc: the document of the press.
//   the picture     is of the document at the press (under()), with the paint on it: the steps are not in it, or they would be there twice
//   the prints      do not say what a stroke was that was still growing (LateEdits::growing; app/visualizer_service.h land)
//   not heard before the button is up: what is drawn as a line (VS.42), the eraser, a stroke while the one before it is still looked for (it is some ms), or another
//                   gesture is open
//
// Finding a stroke's bands (doc::StrokeFitJob) takes less than a millisecond for a dab and up to some hundred for a scribble over
// a whole song (over others as long as over none: it is only fitted anew from its beginning to its end). So a stroke that was let go
// waits: a little is done at once and in every frame after it (turn()), most often it is through within the first. Its tint and the
// picture stay as they were until its lanes are there; after kPatience the tint breathes: not heard yet (a stroke that is there has
// no tint). Playback that reaches it before plays the song without it, as before the stroke; it comes in, whole, with
// the edit. Meanwhile:
//   the next stroke         can be painted; strokes enter the document in the order they were painted, each its own undo step,
//                           each on the track it was painted on, whatever is shown by then. One is fitted at a time, to what the EQ is
//                           once those before it are in it (Waiting::on: when that changed on the way, it begins again)
//   undo                    takes back the newest one, as if it were there, and nothing else
//   every other command and edit, a press anywhere but on this picture, saving, exporting, closing the window
//                           finds them done: they are finished first. It never waits long for that: what is not through within
//                           kFinishMs is found quickly instead (doc::BrushFitOptions::quick: a scribble's bells some dB further off)
//   another gesture         (a knob held, in the store) begins after them; one that was there before is not mixed with them:
//                           they wait for its end
//   the eraser              what waits when it is put down is finished first, as it erases what is there; so is what it left when the next
//                           stroke is begun (doc::EraseJob: some ms, at the most as long as a stroke)
// Undo and edits are the document store's doing, wherever they come from (doc::LateEdits).
//
// VS.27: in the app all of that work is done on another thread (ViewContext::backgroundEdits; stroke_edit.h), one stroke at a time, and
// turn() only looks whether the first of them is through; what comes out goes in if the document is still the one it was made
// from. If it is not (nearly always it is: who edits finds the strokes done) it is asked for again, and after kMisses of those the
// stroke is brought in here, so that it always lands. Whoever wants them done now waits for what is running, for kFinishMs; longer only
// when its bells are found by then (the rest of it would take as long here).
//
// UI thread.

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "eq_brush_gain.h"
#include "eq_path.h"
#include "plot_tool.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/eq_eraser.h"
#include "pq/document/paint_eq.h"
#include "pq/views/view_context.h"
#include "stroke_edit.h"
#include "tool_strip.h"

namespace pq::views::visualizer {

class EqBrushTool final : public PlotTool, private doc::LateEdits {
public:
  static constexpr float kSlop = 4.0f;             // logical px a press on a stroke, or the eraser's, moves before it is a drag
  static constexpr float kWordReach = 60.0f;       // … the pointer goes from where it was told why nothing was painted, and that is there no more
  static constexpr float kGrab = 6.0f;             // … around a line within which the eraser's click means it
  static constexpr double kSizePerNotch = 0.25;    // octaves of the size itself: four notches double it
  static constexpr double kSoftPerPx = 1.0 / 120.0;  // Alt + drag
  static constexpr double kLeap = 0.25;            // paintTo: on by this much of the picture (back: by EqBrush::back)
  static constexpr double kPass = 6.0;             // logical px: at least this far a hand has to go back to paint a place once more, however
                                                   // thin the brush: one that is held still, or follows a line, goes to and fro by one or two

  // `strip` outlives this.
  EqBrushTool(ViewContext& ctx, ToolStrip& strip);
  ~EqBrushTool() override;  // (what still waits is gone: finish() first)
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
  // After every edit of the document. lost(): the EQ with the stroke that the strip is changing is gone (as EqLines::lost).
  void documentChanged();
  std::function<void()> lost;
  // The strip's controls were turned (ToolStrip::onSettings, while this tool is in hand).
  void settingsTurned(ToolStrip::Phase p);
  // … another shape was picked (ToolStrip::onShape): what is drawn next, so nothing is selected any more.
  void shapePicked();
  // The strokes of that EQ play again, where a control of theirs was moved by hand (whoever paints one is to hear it: from the press on, and Esc does
  // not switch them off again).
  void letStrokesOn(const doc::PaintTarget& t);
  // As if Ctrl were held.
  void setSelecting(bool on);
  bool selecting() const noexcept { return selecting_ || ctrl_; }

  const std::vector<doc::PaintedStroke>& strokes() const noexcept { return strokes_; }
  const doc::PaintedStroke* selected() const noexcept { return selected_ ? &*selected_ : nullptr; }
  // What one pass gives, dB, whatever the strip shows now: remembered by the window.
  double perPass() const noexcept { return says_ != Says::Pass ? pass_ : target_.track.valid() ? strip_.settings().strength : mine_.strength; }
  void setPerPass(double db) noexcept { mine_.strength = pass_ = db; }  // (before the tool is in hand)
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
  static constexpr double kFinishMs = 10.0;                  // for finding strokes as usual when somebody needs them done (finish())
  static constexpr double kNoLimit = 1e6;
  double turnMs = kTurnMs, finishMs = kFinishMs;  // (turnMs from kNoLimit on: all of it at once and here, whatever ViewContext::backgroundEdits says)
  static constexpr int kMisses = 2;  // VS.27: so often a stroke is asked for again before it is brought in here
  // All of it.
  void finish();
  // VS.49: the document the picture is to be of while a stroke is heard that is not whole; null: as it is.
  doc::Snapshot under() const noexcept { return live_ ? live_->under : nullptr; }
  const doc::PaintEq* eq() const noexcept { return eq_ ? &*eq_ : nullptr; }  // … its target's EQ there; null: none
  static constexpr double kStep = 0.03;    // seconds between the beginnings of two steps, at least
  // The bands they have: this many that are free as far as kReach from the press, on either side. They are made with the first paint, on another thread
  // with all that such an edit costs; that is the one compile; no step makes any. Only when they were too few for this long (seconds: a scribble over one
  // place) there are as many again, once.
  static constexpr uint32_t kReserve = 8;
  static constexpr Ticks kReach = 32 * kPpq;
  static constexpr double kTightFor = 0.5;
  double tightFor = kTightFor;             // (tests)
  int steps() const noexcept { return stepped_; }  // (tests: laid so far, of all strokes)

  bool pointer(const ui::PointerEvent& e, const PlotMap& map) override;
  void leave() override;
  bool cancel() override;
  bool key(const ui::KeyEvent& e) override;
  void paint(ui::PaintContext& ctx, const PlotMap& map) override;
  void lines(const PlotMap& map, const std::function<void(const Line&)>& draw) const override;
  void told(ui::Vec2 p, const PlotMap& map, std::vector<std::string>& lines) const override;
  Word says(ui::Vec2 p, const PlotMap& map) const override;
  std::optional<float> tells(const PlotMap& map) const override {
    if (!word_.empty() && (vain_ || state_ == State::Moving)) return 18.0f * map.scale;
    if (state_ == State::Drawing) return 18.0f * map.scale;
    return state_ == State::Painting ? std::optional(static_cast<float>(strip_.settings().size) * map.scale) : std::nullopt;
  }
  void held(const std::function<void(const Held&)>& f) const override;
  bool sizing() const override { return state_ == State::Sizing; }
  bool leaps() const override { return state_ == State::Painting || state_ == State::Drawing; }
  bool foremost() const override { return erasing(); }
  bool timing() const override { return state_ == State::Painting || state_ == State::Drawing || state_ == State::Pressed || state_ == State::Moving; }
  ui::Cursor cursorAt(ui::Vec2 p, const PlotMap& map) const override;
  std::shared_ptr<const RowGain> preview() const override { return preview_; }

private:
  static PaintSettings first() noexcept {
    PaintSettings s;
    s.strength = PaintSettings::kPerPassDb;
    return s;
  }
  enum class State : uint8_t { Idle, Painting, Drawing, Sizing, Pressed, Moving };
  // VS.42: whose strength the strip shows: one pass's, a shelf's that is drawn next, the selected stroke's.
  enum class Says : uint8_t { Pass, Shelf, Stroke };
  // What strokes left over (doc::BrushFit::rest), of the static ones and of the dynamic ones: neither kind makes good what the other lacks.
  using Rests = std::array<doc::BrushRest, 2>;
  struct Waiting {
    std::shared_ptr<GrowingStroke> stroke;
    double cell = 8.0;
    doc::PaintTarget target;
    std::optional<doc::StrokeFitJob> job;  // none yet: those before it are not in the document, or it is made on another thread
    std::optional<doc::EraseJob> erase;    // VS.41: … or that, of an eraser
    bool found = false;                    // … it is done
    uint64_t place = 0;                    // VS.32: DocumentStore::nextPlace, when it was let go
    doc::Snapshot in;                      // the document that the rest of this is for (upToDate)
    std::optional<doc::PaintEq> on;        // … the EQ there
    Rests rest;                            // … what the strokes in it left over
    std::shared_ptr<const StrokeFound> fit;  // found for that EQ, here or on another thread
    std::optional<std::vector<double>> thresholds;  // … a dynamic one's
    // VS.27, on another thread:
    std::future<StrokeMade> made;          // valid: it was asked for
    std::shared_ptr<StrokeWork> work;
    int misses = 0;
  };
  PlotMap inLanes(const PlotMap& map) const {
    PlotMap out = map;
    out.time = time_;
    return out;
  }
  doc::EqBrush brushAt(const PlotMap& map) const noexcept;
  bool erasing() const noexcept { return target_.track.valid() && (strip_.settings().erase || rubs_) && !selecting(); }
  // The line a click of the eraser means: none, unless they are marked.
  const doc::PaintBand* lineUnder(ui::Vec2 p, const PlotMap& map) const noexcept;
  // What a click of the eraser there would take as a whole, one of the two or none: only what is lit already.
  struct Lit {
    const doc::PaintBand* line = nullptr;
    const doc::PaintedStroke* stroke = nullptr;
  };
  Lit litAt(ui::Vec2 p, const PlotMap& map) const noexcept;
  bool clicked();
  // The eraser that is in hand or waits on this track.
  const GrowingStroke* eraser() const noexcept;
  ui::Rgba ringColour() const noexcept;
  // Where it is half as strong, of its radius. (An eraser's edge is half as wide: doc::eraserBrush.)
  float innerRing() const noexcept { return 1.0f - (erasing() ? 0.25f : 0.5f) * static_cast<float>(strip_.settings().softness); }
  std::optional<float> overLineAt(const PlotMap& map) const noexcept {
    if (overLine_.valid() && eq_)
      for (const doc::PaintBand& b : eq_->bands)
        if (b.id == overLine_) return map.yOfHz(static_cast<float>(b.frequency.at(0.0)));
    return std::nullopt;
  }
  const doc::PaintedStroke* strokeUnder(ui::Vec2 p, const PlotMap& map) const noexcept;
  void paintTo(const ui::PointerEvent& e, const PlotMap& map);
  void finishPaint();
  void upToDate(Waiting& w);
  // VS.49:
  void hear();
  bool readied(StrokeMade made);
  void begun();
  bool laid(StrokeMade made);
  void silence();  // the gesture is over, and the document is that of the press
  bool isLive(const Waiting& w) const noexcept { return live_ && live_->stroke == w.stroke; }
  const doc::Snapshot& documentOf(const Waiting& w) const noexcept { return isLive(w) ? ctx_.store().stepBase() : ctx_.doc(); }
  const doc::PaintTarget& targetOf(const Waiting& w) const noexcept { return isLive(w) ? live_->target : w.target; }
  std::optional<StrokeHeard> heardOf(const std::shared_ptr<GrowingStroke>& s);
  bool start(Waiting& w, int quick = 0);
  Rests restOf(const std::optional<doc::PaintEq>& eq) const;
  void noRoom(const std::string& why);
  void showPaint();
  void land();
  void landed(Waiting w, const doc::ops::EditResult& r, StrokeMade* made);
  void ask(Waiting& w);
  bool take();
  void freeAway(std::shared_ptr<const doc::CablePlan> plan);  // VS.27: lets go of it on another thread
  void letGo(Waiting& w);
  void recall();
  // This EQ was made: the strokes that wait for a new one on that track go into it, so that one is made.
  void madeEq(const doc::PaintTarget& t);
  // An edit on `t` is done by `eq`: a new one is the one that is painted on from now on.
  void took(doc::DeviceId eq, doc::PaintTarget& t);
  // VS.42: with another shape than a Bell, and not the eraser.
  bool draws() const noexcept { return strip_.settings().shape != kBell && !strip_.settings().erase && !rubs_; }
  bool beginPath(const ui::PointerEvent& e, const PlotMap& map);
  void showPath();
  void finishPath();
  void turnFilter(uint32_t type);
  uint32_t stagesOf(const doc::PaintedStroke& s) const noexcept;
  bool opened(const char* label);  // the store's gesture for the strip's
  void moveTo(const ui::PointerEvent& e, const PlotMap& map);
  void showMove();
  void finishMove();
  void resize(double size, double softness, const PlotMap& map);
  void ringTo(std::optional<ui::Vec2> p, const PlotMap& map);
  ui::IRect ringRect(ui::Vec2 p, const PlotMap& map) const noexcept;
  void hoverStroke(const doc::PaintedStroke* s);
  void select(const doc::PaintedStroke* s);
  void answer();
  std::optional<doc::PaintEq> eqOf(const doc::PaintTarget& t) const {
    const doc::PaintEq* const e = ctx_.paintEq(t);
    return e != nullptr ? std::optional(*e) : std::nullopt;
  }
  void selectNear(const doc::PaintedStroke& was, Ticks by, double octaves, bool dynamic);
  std::vector<double> thresholdsOf(const doc::PaintTarget& t, const doc::BrushFit& fit) const;
  std::vector<double> thresholdsAt(const doc::PaintTarget& t, const doc::BrushFit& fit) const;
  void show(RowGainPtr p);
  bool dispatch(const doc::ops::EditResult& r, const char* label, const Waiting* waited = nullptr, StrokeMade* made = nullptr);  // `waited`: that stroke's
  // Nothing comes of it: why, in the status line and in short at the pointer, until that goes elsewhere or presses again.
  // `waited`: it is about that stroke. Where the pointer has been at something else since (another stroke, a press in vain, another track) the
  // status line alone says it: at the pointer it would be taken for that.
  void refuse(std::string_view label, const std::string& why, std::string_view word = {}, const Waiting* waited = nullptr);
  void hush();
  const doc::Project& settled();  // the document with all strokes that waited, for an edit of its own
  void remove(doc::PaintedStroke s);
  // doc::LateEdits: the strokes that wait
  static constexpr const char *kLabel = "EQ Brush", *kEraser = "EQ Eraser";
  const char* labelOf(const Waiting& w) const noexcept { return w.stroke->erases > 0.0 ? kEraser : kLabel; }
  size_t late() const noexcept override { return waiting_.size(); }
  std::string_view lateLabel() const noexcept override { return waiting_.empty() ? kLabel : labelOf(waiting_.back()); }
  uint64_t latePlace() const noexcept override { return waiting_.back().place; }
  void finishLate() override { finish(); }
  void dropLate() override;
  bool growing() const noexcept override { return live_.has_value(); }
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
  Says says_ = Says::Pass;                // what the strip's strength is, and what the others were when it was theirs
  double pass_ = PaintSettings::kPerPassDb, shelf_ = PaintSettings{}.strength;
  bool rubs_ = false;                     // while a stroke is selected: the eraser is what is in hand (the strip is the stroke's)
  bool selecting_ = false, ctrl_ = false;

  State state_ = State::Idle;
  std::optional<ui::Vec2> ring_;           // where the ring is drawn
  std::optional<ui::Vec2> pointer_, wordAt_;  // where the pointer is, over the picture; where it was at refuse()
  std::string word_;
  bool vain_ = false;                      // the button is down and nothing comes of it
  ui::PointerEvent press_;
  std::shared_ptr<GrowingStroke> stroke_;  // Painting
  uint32_t run_ = 0;                       // … PlotMap::run
  int64_t turn_ = 0;                       // … PlotMap::turn
  std::array<int64_t, doc::BrushMask::kPens> penTurn_{};  // … and which round each of the mask's pens is for
  double cell_ = 8.0;                      // … its tint's cells, device px
  float heldX_ = 0.0f;                     // … where the pointer was at the last event …
  double heldTick_ = 0.0, heldHz_ = 0.0;   // … over what, the tick as heard …
  bool came_ = false;                      // … and it is painting from there on
  bool gone_ = false;                      // … the pointer has been where there is nothing to paint since (leave)
  bool swept_ = false;                     // … it went further than a click
  double wentBack_ = 0.0;                  // … how far the picture has gone back under it since it last went on
  PathPen pen_;                            // Drawing (is_: the EQ without it, will_: with it)
  bool due_ = false;                       // … the line has gone on since it was shown
  double notches_ = 0.0;                   // of the wheel, less than one yet
  std::vector<Waiting> waiting_;           // in the order they were painted
  // VS.49: the stroke that is heard: stroke_, and then the first of waiting_. The store's gesture is its.
  struct Live {
    explicit Live(const doc::EqBrush& brush) : bells(brush) {}
    std::shared_ptr<GrowingStroke> stroke;
    doc::PaintTarget target;               // the EQ it goes into, which may have been made for it
    doc::Snapshot under;                   // the document at the press (or with what somebody else did since) …
    doc::Snapshot base;                    // … as the steps start from it: with the bands that were made for them
    std::optional<doc::PaintEq> eq;        // … target_'s there
    doc::ops::StrokeNeed need;             // what is to be made for it before it goes on
    doc::ops::StrokeReady made;            // … and what was
    std::optional<double> thresholdDb;     // a dynamic one's
    std::future<StrokeMade> step;          // valid: one is being made (while there is a `need`: that) …
    std::shared_ptr<StrokeWork> work;
    doc::LiveBells bells;                  // … of these, as far as it goes
    doc::ChangeSet touched;                // … and touched: a step takes the place of all of them
    std::optional<std::chrono::steady_clock::time_point> tight;  // since when they have had too few bands …
    bool full = false;                     // … and there will be no more than were asked for by now
    Ticks at = 0;                          // where it was begun
    size_t asked = 0, laid = 0;            // GrowingStroke::painted.size() of that one, and of the last that is in
    std::chrono::steady_clock::time_point begun{};
    double ms = 0.0;                       // the last one took
  };
  std::optional<Live> live_;
  bool deaf_ = false;                      // … no (more) steps of this one: what it takes cannot be made
  int stepped_ = 0;
  std::shared_ptr<const EqShape> erased_;  // VS.41: the EQ an eraser is over
  doc::DeviceId overLine_;                 // … the line that is lit: its click would take it
  doc::DeviceId clickLine_;                // … what was lit under it when it was put down: that line …
  std::optional<doc::PaintedStroke> clickStroke_;  // … or that stroke
  struct Left {
    doc::PaintEq eq;
    Rests rest;
  };
  std::vector<Left> lefts_;                // what the last strokes left over, by what the EQ was after each (an undo goes back to one)
  std::vector<std::future<StrokeMade>> dropped_;  // VS.27: not wanted any more while they were being made: told to stop, not waited for (and freeAway's)
  ViewContext::Subscription devices_;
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
  bool own_ = false;                       // dispatch() is at it (as EqLines has it)
};

}  // namespace pq::views::visualizer
