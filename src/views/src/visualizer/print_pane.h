#pragma once

// VS.2: the Visualizer's spectrogram: every shown source's print on the song's time (PrintPicture), under the arrangement's
// own ruler (numbers, loop brace, locators, start marker, playhead), beside a frequency axis.
//
//   ┌──────┬ ruler ────────────────────────┐
//   │  10k ├───────────────────────────────┤   time: its own zoom and scroll, with the arrangement's gestures (Ctrl+wheel
//   │   1k │ the picture                   │   about the pointer, Shift+wheel, the ruler's drag, middle drag, = - Z X);
//   │  100 │                               │   frequency: wheel, Ctrl+Alt+wheel, the axis' drag (as the piano roll's rows)
//   └──────┴───────────────────────────────┘
// Pointed at: the strongest source there with its level, the runner-up if it is within kRunnerDb, frequency, note and place in
// the song (pointer_box.h). Painted again only when one of these is another one.
// A click moves the start marker, never what plays. Brighter: louder; colour: whose; faded, and under a yellow
// line at the top: printed before its track's last edit; hatched: never printed.
//
// Tools (plot_tool.h; VS.3 – VS.5) get the picture's pointer events before the pane does and paint over the picture, under
// the start marker and the playhead. Three places: what is at the picture's own edges (setEdges, VS.35: edge_filter.h), there whatever
// is in hand, but only flat; the tool in hand (setTool: an EQ line, a brush); and under it the highlight (setHighlight), which gets
// what the tool leaves and stays to be seen while the tool works.
//
// VS.12: what a chain added, shown alone, is turned up to be seen (print_lift.h); a line at the top says by how much.
//
// VS.10: turn() is the same picture seen from anywhere else, over all of this pane; flat, it is not there.
//
// The stretch of the song that is seen (VS.48) is one, however it is turned: this pane's. While the song plays:
//   in place          it stands, and the playhead goes through it. When it leaves, a page is turned as the arrangement does it
//                     (ViewContext::follow); a loop that has room is then in view as a whole, and nothing moves any more.
//   Follow Playhead   (a switch) the playhead stays where it is and the song runs under it. While it is in a loop that has room, the
//                     stretch stands round that loop instead: nothing moves where the song goes back.
// From one state into the other it slides; it neither slides nor turns a page while a button is held, but after that. A user who
// moves it has it, until the playhead is in view again. Ahead (a switch): what lies after the playhead is seen while it plays.
//
// UI thread. Frames: none while nothing moves; while playing one per pixel the playhead moves, of the columns that changed.
// Not on the screen (on_screen.h) it follows nothing, and asks four times a second, while playing, whether it is back.

#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "../arrangement/internal.h"
#include "pq/ui/controls.h"
#include "pq/views/view_context.h"
#include "pq/views/visualizer_port.h"
#include "freq_axis.h"
#include "on_screen.h"
#include "plot_tool.h"
#include "pointer_box.h"
#include "print_lift.h"
#include "print_picture.h"

namespace pq::views::visualizer {

class TurnView;  // turn_view.h

class PrintPane final : public ui::Widget {
public:
  static constexpr float kAxisW = kFreqAxisW, kMinH = 130.0f;  // logical px (its ruler, and 90 of the picture)
  static constexpr double kMinRows = 24.0;                // the least of the frequency axis in view: 0.6 octaves
  static constexpr double kFullLook = 0.25;               // seconds between looks at everything in view while playing
  static constexpr double kAway = 0.25;                   // seconds between asking whether it is on the screen again
  static constexpr float kPointedPx = 1.5f;               // logical px around the pointer that count as under it
  static constexpr float kRunnerDb = 12.0f;
  static constexpr float kOldLine = 3.0f;                 // logical px: the line over what is outdated
  static constexpr double kPlace = 2.0 / 3.0;             // Follow Playhead: so far through the stretch it stays, with Ahead (else at its end)
  static constexpr double kSlide = 0.35;                  // seconds from where the stretch is to where it belongs,
  static constexpr double kAside = 0.6;                   // … after the user has moved it last
  static constexpr double kLaterSeconds = 0.3;            // what lies after the playhead comes or goes
  static constexpr float kSwitchY = 2.0f, kSwitchH = 16.0f, kSwitchGap = 3.0f, kSwitchEdge = 8.0f;  // logical px: the switches, in the ruler's row of numbers …
  static constexpr float kRunsW = 94.0f, kAheadW = 44.0f;                                          // … from the right

  PrintPane(ViewContext& ctx, VisualizerPort& port);
  ~PrintPane() override;

  std::function<void()> onAway;  // while playing: it left the screen, or is back
  std::function<void(ui::Vec2 at, const PointedAt&)> onMenu;  // a right click while no tool is in hand
  std::function<void(std::optional<uint32_t>)> onPointed;  // another source (its number) is the strongest under the pointer

  // `all`: what is done to all of them together (PrintPicture::setAll).
  // `chain`: what they go into (setChain).
  void setSources(std::span<const PrintPicture::Source> sources, RowGainPtr all = nullptr, PrintPicture::Chain chain = {});
  std::string_view nameOf(uint32_t source) const;  // one of these
  // Everything in view is looked at again at the next frame: something was printed while nothing plays
  // (VisualizerPort::changed).
  void printsChanged();

  // ---- time (the arrangement's axis, own values) ----
  double originTick() const noexcept { return origin_; }
  double pxPerTick() const noexcept { return pxPerTick_; }  // logical
  double devicePxPerTick() const noexcept;
  void setTimeView(double origin, double pxPerTick);  // clamped
  void zoomAt(float deviceX, double factor);
  void scrollByPx(double devicePx);
  void fitSong();  // Z
  bool zoomBack();  // X
  float xOfTick(double tick) const noexcept;
  double tickAtX(float deviceX) const noexcept;
  Ticks snapped(double tick, ui::Mods mods) const;
  // ---- frequency, in PrintStore rows ----
  double row0() const noexcept { return row0_; }
  double row1() const noexcept { return row1_; }
  void setRows(double row0, double row1);  // clamped
  void zoomRowsAt(float deviceY, double factor);
  void scrollRowsByPx(double devicePx);
  float yOfRow(double row) const noexcept;
  double rowAtY(float deviceY) const noexcept;
  // ---- the way back (VS.32) ----
  struct Saved {
    double origin, pxPerTick;
    friend bool operator==(const Saved&, const Saved&) = default;
  };
  // What it shows, or what it is on its way to; `back`: where X goes.
  struct Place {
    double origin = 0.0, pxPerTick = 0.0, row0 = 0.0, row1 = 0.0;
    std::vector<Saved> back;
    friend bool operator==(const Place&, const Place&) = default;
  };
  static constexpr double kGlide = 0.3;  // seconds
  Place place() const;
  void goTo(const Place& to);  // in a glide; who moves the view meanwhile has it
  // ---- with the playhead (VS.48) ----
  bool runs() const noexcept { return runs_->on(); }    // Follow Playhead
  void setRuns(bool on);
  bool ahead() const noexcept { return ahead_->on(); }  // what lies after the playhead is seen while it plays
  void setAhead(bool on);
  // Without Ahead: what was played since it plays, or since it was put elsewhere, stands also when a loop has gone back before it, up to stands(). Of
  // what lies after that later() is seen (0 … 1), and nothing from goes() on.
  float later() const noexcept { return later_; }
  double stands() const noexcept { return stands_; }
  double goes() const noexcept { return goes_; }
  double seenTo() const noexcept;  // stands() while it hides something, else no end. (Flat the outlines of the EQ's marks go on over the dark: what was drawn there can be taken again.)
  // While it plays: the stretch goes where it belongs when the playhead is told to be there. Any number of times, by whoever comes first: the
  // timer flat, the frames turned. Returns where it is: one that is told a little after the loop's end has not gone back yet.
  Ticks goAlong(Ticks told);
  bool stepLater();  // … and later(); true: it is another one, or still on its way
  void showSwitches(bool on);                           // (from the front there is no time to be seen)
  float numbersEnd() const noexcept;                    // … they lie over the ruler: its numbers end before them
  // How often its time was moved by the user, and by itself, after the playhead.
  uint32_t moves() const noexcept { return moved_; }
  uint32_t pages() const noexcept { return paged_; }

  // The picture's rect (device px).
  ui::IRect plotRect() const noexcept;
  ui::IRect axisRect() const noexcept;
  std::optional<Ticks> playhead() const noexcept { return playhead_; }
  const PrintPicture& picture() const noexcept { return picture_; }
  std::span<const PrintPicture::Source> sources() const noexcept { return sources_; }
  TurnView& turn() const noexcept { return *turn_; }
  const PrintLift& lift() const noexcept { return lift_; }
  int liftDb() const noexcept { return lift_.db(); }  // how much louder it is drawn than it is
  // What the empty picture says, two lines: nothing was printed yet, or never the sum that is asked for (null: nothing to say).
  std::pair<const char*, const char*> hint() const;
  // Esc: ends what the pointer is in the middle of here, a tool's gesture or the ruler's drag, without an edit.
  bool cancelDrag();

  // ---- tools (plot_tool.h) ----
  // After what the sound is shown, by its name ("Drums", "Master"), while it is; empty: it is not. For what the picture has to say about it.
  void setAfter(std::string of);
  std::string note() const;  // … that (tests)
  // The tool in hand; null: none. Not owned: whoever takes it away or destroys it sets another one (or null) first.
  // One in the middle of a gesture is cancelled, and nothing more of that press reaches anybody.
  void setTool(PlotTool* tool) { hold(tool_, tool); }
  PlotTool* tool() const noexcept { return tool_; }
  void setHighlight(PlotTool* tool) { hold(highlight_, tool); }
  // Before the tool in hand, while the picture is flat. A Move that it takes is over nothing else.
  void setEdges(PlotTool* tool) { hold(edges_, tool); }
  PlotMap plotMap() const noexcept;
  // VS.13: the marks of what is painted, in this picture however it is turned (eq_marks.h). `lines`: the EQ whose lines have one.
  // What is only being painted has a mark too while it is turned, also with them off: it says where the brush is at work, which the
  // land alone does not where nothing sounds. setMarked(): the EQs whose they are, of every source that is seen and of what they go into.
  // `middles` (VS.37): the tools draw a line along each too; never with the marks off.
  void setMarks(MarkLook look, doc::DeviceId lines, bool middles);
  // VS.23: a point is dragged, and the display wants a frame sooner than all that it changes can be drawn again (PrintPicture::hurry).
  bool hurries() const;
  void setMarked(std::vector<EqMarks::Layer> eqs) { picture_.setMarked(std::move(eqs)); }
  // What the box beside the pointer says (empty: there is none), and where it is.
  std::span<const PointerLine> pointerLines() const noexcept { return pointed_; }
  ui::IRect pointerRect() const noexcept { return pointedBox_; }
  // plotMap() is another one: scrolled, zoomed, placed anew (also while it is laid out). Not for a song that runs under the playhead.
  std::function<void()> onMapped;
  // On: it does not go after the playhead (what is highlighted stays in view). Off: it does so again at once.
  void holdView(bool on) noexcept { heldView_ = on; }

  void arrange(ui::LayoutPass& pass) override;
  bool onKey(const ui::KeyEvent& e) override;
  void onFrame(double now) override;
  void onTimer(uint32_t id) override;
  bool panBegin(ui::Vec2 pos) override;
  // The wheel's zoom and scroll; also for what lies over the picture and leaves the wheel to it (the highlight's card).
  void wheel(const ui::PointerEvent& e);
  void panBy(ui::Vec2 delta) override;
  void panEnd() override;

private:
  class Plot;
  class Axis;
  friend class Plot;
  friend class Axis;
  friend class TurnView;
  PrintPicture::Span span() const noexcept;
  void paintPlot(ui::PaintContext& ctx);
  void paintMarks(ui::PaintContext& ctx);  // everything but the picture itself, over it
  void turned(bool on);                   // turn() takes over, or gives back
  // Composes what changed (PrintPicture::sync) and damages just that.
  void follow(PrintPicture::Look look, double from = 0.0, double to = 0.0);

  void damageTicks(double from, double to);
  void damageLine(Ticks t);
  void refreshTransport();
  void readPlayhead();
  void catchUp();  // shown (again), laid out or only painted: what it missed, and it follows playback at once
  void schedulePlayhead(double jumpsIn);
  bool gestureInView() const noexcept;
  void markTimeDirty(bool step);
  // goAlong(), its two ways; the ticks in view; a loop that has room in them and the playhead in it.
  void page(Ticks now);
  void run(Ticks now);
  double shown() const noexcept;
  std::optional<TickSpan> roomFor(Ticks now) const;
  bool inView(double tick) const noexcept;
  double placeOfPlayhead() const noexcept;  // Follow Playhead: so many ticks after the first one in view it stays
  void moveTo(double origin);               // by itself
  void glide(double now);
  void readPointer();
  // A run of the wheel that moves the view goes on with that: a line or a band that comes by under the pointer is not what it means.
  bool wheelsOn(const ui::PointerEvent& e) const noexcept;
  bool lookLift();                                            // true: lift_ is another one
  void lifted();                                              // lift_ is another one
  void paintLift(ui::PaintContext& ctx, const ui::IRect& in);  // its line, and note()
  std::string after_, noted_;                                  // setAfter; note() at the last follow()
  void paintHint(ui::PaintContext& ctx, const ui::IRect& in);  // hint()
  const char* said_ = nullptr;  // hint()'s first line at the last follow()
  bool look();                       // at everything in view, if that is due; true: it was
  void stream(Ticks now);            // … the page, under a hand that holds a tool
  void carry();                      // it moved under that
  void lastMove(bool frame);         // what was kept of the pointer's moves
  // What is heard at a place of `map`, as the pointer's lines: the source's number, if there is one to see.
  std::optional<uint32_t> tell(ui::Vec2 at, const PlotMap& map, std::vector<PointerLine>& lines);
  static void said(const PlotTool& t, ui::Vec2 at, const PlotMap& map, std::vector<PointerLine>& lines);  // PlotTool::told
  PointedAt pointedAt(ui::Vec2 at, const PlotMap& map);
  void hold(PlotTool*& place, PlotTool* tool);
  // `turned`: from the turned view, with its own map; only the tool in hand has it then, not the highlight.
  bool toolPointer(const ui::PointerEvent& e, const PlotMap& map, bool turned = false);
  void mark();
  void toolsLeave();
  bool cancelGesture();
  void damagePlot(const ui::IRect& part);
  PlotTool* toolAt() const noexcept { return holder_ != nullptr ? holder_ : tool_ != nullptr ? tool_ : highlight_; }
  ui::Cursor toolCursor(ui::Vec2 at, ui::Cursor none) const;

  ViewContext& ctx_;
  VisualizerPort& port_;
  arrangement::Ruler* ruler_ = nullptr;
  Plot* plot_ = nullptr;
  Axis* axis_ = nullptr;
  TurnView* turn_ = nullptr;
  PrintPicture picture_;
  double origin_ = 0.0, pxPerTick_ = arrangement_metrics::kDefaultPxPerTick;
  double openSpan_ = 0.0;  // the ticks to show once the first layout gives a width (0: done)
  double row0_ = 0.0, row1_ = kRows;
  std::vector<Saved> zoomStack_;
  struct Glide {
    Place from, to;
    double since = -1.0;  // … the frame it began with
  };
  std::optional<Glide> glide_;
  bool gliding_ = false;  // … moves it right now
  uint32_t moved_ = 0, paged_ = 0;
  // Playing (as ArrangementView's: BR.E).
  std::optional<Ticks> playhead_;
  std::optional<Ticks> marker_;  // the start marker as drawn
  bool followStart_ = false, followHeld_ = false, paging_ = false;
  ui::Toggle* runs_ = nullptr;   // "Follow Playhead"
  ui::Toggle* ahead_ = nullptr;  // "Ahead"
  double slip_ = 0.0, slid_ = 0.0, slides_ = 0.0;  // it began to slide so far from where it belongs, is so far from there, since
  double aside_ = -1.0;          // when the user moved it from there last (below 0: not since)
  bool ran_ = false;             // the last step was the song's, under the playhead
  float later_ = 1.0f, laterFrom_ = 1.0f, laterTo_ = 1.0f;
  double laterSince_ = 0.0;
  double stands_ = 0.0, goes_ = std::numeric_limits<double>::infinity();
  void putPlayhead(Ticks told);
  double jumpTicks(Ticks at) const noexcept;  // … it moves between two looks at most, unless it was put elsewhere
  uint32_t playTimer_ = 0;
  double lookedAt_ = 0.0, sinceFull_ = 0.0;
  bool pending_ = false;  // a look at everything is due
  bool away_ = false;     // it was not on the screen when it last looked
  PlotTool* tool_ = nullptr;
  PlotTool* highlight_ = nullptr;
  PlotTool* edges_ = nullptr;
  PlotTool* holder_ = nullptr;  // whose press it is (edges_, tool_, highlight_)
  ui::PointerButton held_ = ui::PointerButton::None;  // and with which button
  ui::PointerEvent heldAt_;     // … where it is
  FrameMoves moves_;            // … PlotTool::placing
  PlotMap movesMap_;
  bool over_ = false;           // its gesture was cancelled: the rest of the press is nobody's
  std::optional<ui::Vec2> wheeledAt_;  // the wheel moved the view there last, with these keys
  ui::Mods wheeledBy_ = ui::mod::kNone;
  bool heldView_ = false;
  MarkLook marks_ = MarkLook::Off;  // setMarks
  bool middles_ = false;
  std::vector<ui::Vec2> outline_;
  doc::DeviceId markedLines_;
  std::vector<PrintPicture::Source> sources_;
  RowGainPtr all_;  // setSources'
  PrintLift lift_;
  double liftedAt_ = 0.0;
  std::optional<ui::Vec2> pointer_;      // over the picture, and no tool's
  std::vector<PointerLine> pointed_;
  ui::IRect pointedBox_;
  std::optional<uint32_t> pointedAt_;    // the strongest one there
  bool panOn_ = false;
  ui::Vec2 panWay_{};
  double panOrigin_ = 0.0, panRow0_ = 0.0, panSetOrigin_ = 0.0, panSetRow0_ = 0.0;
  ViewContext::Subscription viewSub_, docSub_;
};

}  // namespace pq::views::visualizer
