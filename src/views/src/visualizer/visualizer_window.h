#pragma once

// VS.2: the Visualizer window (pq/views/visualizer.h).
//
//   ┌ Visualizer ───────────────────────────────────────── × ┐
//   │ [Follow] ◂ All  [Mixer] [which sound it is] (the views)  │   the way back
//   │ (Find|EQ Line|EQ Brush) [■ Drums EQ ▾]                  │   ToolStrip: what the pointer does in the spectrogram, to which EQ;
//   │ (its controls)         [EQ Marks] (Flat|3D|Front)       │   what the EQ's lines and strokes leave in it (eq_marks.h, VS.13);
//   │                                                         │   from where it is seen (turn_view.h, VS.10)
//   │ ┌ StereoPane: every source between left and right ────┐ │
//   │ ├ splitter ───────────────────────────────────────────┤ │
//   │ │ PrintPane: the spectrogram on the song's time       │ │   either view can be hidden, not both
//   │ Drums │ ■ Kick │ ■ Snare │ ■ Hats ▸ │ …        │ Master │   SourceBar (VS.34): every shown source by name and colour, each a
//   │ ┃▌ -3 │ ┃▌ -2  │ ┃▌ -6   │ ┃▌ -9   │          │ ┃▌ -1  │   strip of the mixer; [Mixer] off: the names alone (Legend)
//   └─────────────────────────────────────────────────────────┘
// Over both views: HighlightReadout (VS.3), who sounds in what is drawn around in one of them.
// The big window of the ordinary EQ (VS.4b): the EQ tools draw on the chain of what is shown, a track's, a group's or the
// master's (paintedOn), on the EQ the window was opened from or that was picked in the strip, else on the one at that chain's
// end (pq/document/paint_eq.h). Both pictures' sources, and the highlight's numbers, go through the EQs as they are now.
// Which sound (VS.12): each source's own, or their sum in a blend of their colours; before the chain of the group they are in (the
// master's at the top level), or after it, where one more name is in the list, what the chain adds. Both switches are for all three
// ways to see the spectrogram; the stereo image always shows each source by itself, before the chain. What is not there now (the sum
// of a few soloed tracks, which nobody hears) switches the button off and says why; the switch itself stays as the user left it.
// Undo (VS.32): while the window has the focus Ctrl+Z takes back what was done last here, a turn or a switch as well as an edit (visualizer_undo.cpp).
// Which sources: source_set.h; their colours: source_colours.h. It looks at the sources (VisualizerPort::look) while one
// of its views has its place in it, also while the application is minimised (on_screen.h).
// UI thread.

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/views/view_context.h"
#include "pq/views/view_steps.h"
#include "pq/views/visualizer_port.h"
#include "added_sign.h"
#include "band_history.h"
#include "band_level.h"
#include "cut_here.h"
#include "highlight_readout.h"
#include "legend.h"
#include "print_pane.h"
#include "source_bar.h"
#include "source_colours.h"
#include "source_set.h"
#include "stereo_pane.h"
#include "source_eq.h"
#include "tool_strip.h"
#include "turn_view.h"

namespace pq::views::panel {
struct PickedSource;  // panel/cable_source.h
}

namespace pq::views::visualizer {

class EqLines;      // eq_lines.h
class EdgeFilter;   // edge_filter.h
class EqBrushTool;  // eq_brush_tool.h

class VisualizerWindow final : public ui::FloatingWindow, private ui::TreeObserver, private SteppingView {
public:
  static constexpr float kMinW = 380.0f, kMinH = 280.0f;
  // Under this width [Cancelled] [Summed] [After …], [EQ Marks] and [EQ Plane] are the menu of one button, [View]: the picture needs the rows.
  static constexpr float kViewBelow = 600.0f;
  enum class View : uint8_t { Stereo, Spectrogram };

  VisualizerWindow(ViewContext& ctx, VisualizerPort& port);
  ~VisualizerWindow() override;
  void setShown(View v, bool on);
  bool shown(View v) const noexcept;
  void closed();  // (the layer destroys it a frame later)

  Legend& legend() const noexcept { return *legend_; }  // the names
  Legend& back() const noexcept { return *back_; }      // the way back, at the top
  SourceBar& bar() const noexcept { return *bar_; }
  BarEdge& barEdge() const noexcept { return *barEdge_; }
  ui::Toggle& mixerToggle() const noexcept { return *mixer_; }
  const std::string& whereAfter() const noexcept { return whereAfter_; }  // what [After …] has in its name
  StereoPane& stereo() const noexcept { return *stereo_; }
  PrintPane& print() const noexcept { return *print_; }
  ui::Splitter& splitter() const noexcept { return *split_; }
  HighlightReadout& readout() const noexcept { return *readout_; }
  // The settings of the stereo image (response_card.h), beside the window: right of it, else left, else over the right end
  // of the image, never over its middle; false: they are open already.
  bool openResponse();
  bool closeResponse();  // false: they are not open
  // What is drawn, as indices into VisualizerPort::sources(), and the colours in that order.
  const std::vector<uint32_t>& drawn() const noexcept { return drawn_; }
  // What is shown now. An EQ tool in hand is put away when what it draws on becomes wider: a track to its group or the master, a group to the master.
  void refresh();
  ToolStrip& tools() const noexcept { return *tools_; }
  EqLines& lines() const noexcept { return *lines_; }
  EqBrushTool& brush() const noexcept { return *brush_; }
  EdgeFilter& edges() const noexcept { return *edges_; }
  const BandHistory& bands() const noexcept { return bands_; }
  TurnView& turn() const noexcept { return print_->turn(); }
  // VS.12: what the user wants, and whether that is what is there (else why()).
  enum class Sound : uint8_t { Summed, After, Marks };
  void setSound(Sound s, bool on);
  void setMarks(MarkLook look);  // VS.17
  void setMarkLines(bool on);    // VS.37: … and a line along each; on: the marks are on too
  ui::Toggle& soundToggle(Sound s) const noexcept { return *sounds_[static_cast<size_t>(s)]; }
  // Shows `track` alone, or everything when it is the master's, with the EQ Line tool in hand and `eq` as the one it draws on
  // (invalid: the track's own choice). A highlight stays. A track that is not in the list yet: as soon as it is.
  void drawOn(doc::TrackId track, doc::DeviceId eq);
  // The EQ that is drawn on (an invalid track: what is shown has no chain of its own).
  doc::PaintTarget target() const;

  void onFrame(double now) override;
  void onTimer(uint32_t id) override;
  bool onKey(const ui::KeyEvent& e) override;
  ui::InfoText info() const override;
  // VS.33 (visualizer_follow.cpp): shows what is selected in the arrangement, while the button Follow is on. `own`: it was selected with this
  // window's own list; else it waits while a hand is at work in here.
  void follow(bool own = false);
  ui::Toggle& followToggle() const noexcept { return *follow_; }
  // VS.19: the pictures follow a solo that was made in the highlight's card.
  bool following() const noexcept { return kept_ != nullptr; }
  // VS.52: only what the effects add is heard: the sign of it (visible: it is on).
  AddedSign& addedSign() const noexcept { return *sign_; }
  void paint(ui::PaintContext& ctx) override;
  // VS.32: what was done here, to take back. watch(): it is in its layer now, the inputs of that tree are looked at.
  const ViewSteps& steps() const noexcept { return *steps_; }
  void watch() { steps_->watch(*tree()); }

protected:
  void arrangeBody(ui::LayoutPass& pass, const ui::IRect& body) override;

private:
  // VS.32 (visualizer_undo.cpp). What a step may change:
  struct Seen;
  ViewStatePtr viewState() const override;
  std::string stepName(const ViewState& from, const ViewState& to, const ui::PointerEvent* by) const override;
  void goTo(const ViewState& from, const ViewState& to) override;
  std::string shownName(const Seen& from, const Seen& to) const;  // empty: the same is shown
  void showAgain(const Seen& from, const Seen& to);
  bool hasFocus() const override;
  bool held() const override;
  std::vector<doc::TrackId> soloed() const;  // … as far as the pictures go by it
  void applySources();
  // VS.15: in its own print, and of a group behind its fader; the master's: as it is. `through`: in what a group makes of it.
  LaneTime timeOf(doc::TrackId track, doc::TrackId through = {}) const;
  LaneTime drawnTime() const;  // … of the EQ that is painted on, in what is drawn
  void applyViews();
  // VS.13: what is painted in is never lower than PrintPane::kMinH, whatever is above it. `left`: the height there is under the tools. Where both
  // pictures do not fit the stereo image makes way (its button stays as it was set, and it comes back with the room); a window that is too
  // low for the one gets higher until it has the room, and lower again after it. (Moved or resized meanwhile it keeps the height it was seen
  // with: FloatingWindow::geometry.)
  void fitViews(ui::LayoutPass& pass, int32_t left);
  void addTools();
  void takeBack();   // the edit that is being made here, in whatever hand
  void applyTool();  // VS.4: what the strip says, and the document, into the pane's hand
  void applyTurn();  // VS.10: the buttons and the tools, as the picture is seen
  void addSounds();
  void addBar();  // VS.34
  std::vector<uint32_t> inBar() const;  // whose names are there: what is shown, and who is not only because of a solo
  uint32_t numberOf(doc::TrackId track) const noexcept;  // its source's (BandMotion::kMaster: it has none)
  void readChain();  // VS.12: summing_, after_ and chain_ for what is shown
  // Whether source `i` of the port is in the sound that is shown: all are, but in a sum and after a chain those that do not go into it.
  bool goesIn(const VisualizerSource& s) const noexcept;
  void onPointerDown(ui::Vec2 at) override;  // TreeObserver, from the first stroke that waited on
  void choose(const doc::PaintTarget& t);
  doc::PaintTarget chosenOn(doc::TrackId track) const;
  std::optional<EqChip::Text> eqText(const doc::PaintTarget& t, const std::string& refusal) const;
  void openEqMenu(ui::Vec2 at);
  void openMarksMenu(ui::Vec2 at);
  void openViewMenu(ui::Vec2 at);  // kViewBelow
  // cut_here.h: the sound of `track` at `place` (its section in ticks of the track's print; `sound`, `section`: as they are called), a menu of what can
  // be done about it. `noSection`: why it has none. From the card: EQ Line too, but not what a click on its name does.
  void openCutMenu(ui::Vec2 at, const VisualizerSource& of, CutPlace place, bool card, const std::string& sound, const std::string& section, const std::string& noSection);
  void pointedMenu(ui::Vec2 at, const PointedAt& what);
  void cardMenu(ui::Vec2 at, doc::TrackId track);
  void cut(doc::TrackId track, const CutPlace& place, Cut how, const std::string& said);
  doc::PaintTarget cutTarget(doc::TrackId track) const;
  void selectTrack(doc::TrackId t);
  std::vector<ui::MenuItem> markLooks();
  // VS.11
  void followBands();                    // the dynamic bands of the EQ that is painted on, while the window is on the screen
  void openSourceMenu(ui::Vec2 at);      // what the selected line listens to
  void listenTo(const doc::PaintBand& b, const std::optional<panel::PickedSource>& source);
  std::optional<Loudness> loudAt(const doc::PaintTarget& t, const LevelBand& band, double from, double to) const;
  LaneTime measuredAt(doc::TrackId track) const;  // where in what loudAt() reads the lanes of `track` are heard
  CutLoudness loudFor(const doc::PaintTarget& t, const std::optional<doc::PaintEq>& eq, const CutPlace& place, Cut how) const;
  // VS.33
  void addFollow();
  void select(doc::TrackId t);              // in the arrangement, and so here; invalid: the master
  bool choose(doc::TrackId t, ui::Mods mods);  // BR25.B: there, with Shift or Ctrl: several tracks. False: none can be here
  doc::TrackId above() const;               // what the names that are shown are of: a group, else the master (invalid)
  bool handAtWork() const;                  // in this window
  doc::TrackId masterTrack() const;
  void take();                              // what is selected now is what is shown
  void takeInSolo();                        // … while the pictures follow a solo of the card
  void takeSelection();                     // the pick, of what was selected when follow() last took it
  void settle();     // drawOn's track, once it is in the list
  void picked();     // the legend: something else is to be shown
  bool reachesFurther(doc::TrackId was) const;
  bool listed() const;
  void updateLooking();
  void remember();
  doc::TrackId chainOf(const PaintedOn& on) const;  // the group's or the master's; invalid: that is none
  // What the chain `c` does, as the pictures and the numbers take it; `added`: what it adds, as one more source.
  static PrintPicture::Chain through(const VisualizerChain& c, const SourceEqs& eqs, LaneTime late, PrintPicture::Source& added);
  // VS.19 (visualizer_solo.cpp). What is soloed may be another one. False: by somebody else, the pictures are to follow as ever.
  bool followSolo();
  std::vector<uint32_t> silenced() const;  // the sources that are not heard because of a solo that was made in the card
  // VS.52 (visualizer_added.cpp)
  void addAdded();
  void hearAdded(bool on);
  void tellAdded();
  void followAdded();
  void settleAdded();
  bool leaveAdded(doc::TrackId into);
  // While the pictures follow it: the card, about what they showed before; its list, and what the EQs do to that.
  bool showBeside(doc::TrackId t);  // a row of somebody they do not show: him alone. False: they do
  std::vector<Oklch> colourAll(std::span<const uint32_t> named);  // shownColours_, and the card's; returns those of `named` (inBar)
  void tellCard();
  void weighCard();
  doc::Snapshot pictured() const;  // the document the picture is of: VS.49: while a stroke is heard that is still painted, the one under it
  bool eqsMoved() const;  // of what is drawn, or of what the card is about
  struct Kept {                       // all of that is as it was before
    SourcePick pick;
    std::vector<doc::TrackId> solo;
    bool addedOnly = false, master = false;
    PlotMode tool = PlotMode::Find, put = PlotMode::Find;
    PlotMode left = PlotMode::Find;   // what was in hand when the pictures had followed: else the user took something else
    int32_t barH = 0, toolsH = 0;   // their room stays, so that nothing moves under the pointer that goes from S to S
    // The card's:
    std::string within;
    bool after = false, summing = false;
    doc::TrackId container;
    VisualizerChain chain;            // (nothing is printed of it meanwhile)
    std::vector<uint32_t> shown;
    std::vector<Oklch> colours;       // of `shown`
    bool cut = false;                 // there are more
    SourceEqs eqs;
    bool goesIn(const VisualizerSource& s) const noexcept;  // VisualizerWindow::goesIn
  };
  ViewContext& ctx_;
  VisualizerPort& port_;
  SourceBar* bar_ = nullptr;
  BarEdge* barEdge_ = nullptr;
  Legend *legend_ = nullptr, *back_ = nullptr;  // the bar's names; the way back
  ui::Toggle* mixer_ = nullptr;
  ui::Toggle* stereoToggle_ = nullptr;
  ui::Toggle* printToggle_ = nullptr;
  ui::Splitter* split_ = nullptr;
  StereoPane* stereo_ = nullptr;
  PrintPane* print_ = nullptr;
  HighlightReadout* readout_ = nullptr;
  bool open_ = true, looking_ = false;
  SourcePick pick_;
  SourceColours colours_;
  doc::TrackId hovered_;
  std::vector<doc::TrackId> solo_;
  std::vector<uint32_t> shown_, drawn_;
  std::vector<Oklch> shownColours_;
  ViewContext::Subscription docSub_;
  ToolStrip* tools_ = nullptr;
  BandHistory bands_{ctx_};                    // VS.11: what the dynamic ones do and did
  uint32_t bandTimer_ = 0;
  std::vector<LevelSource> levels_;        // … and what is heard of the sources that are drawn
  std::unique_ptr<EqLines> lines_;
  std::unique_ptr<EqBrushTool> brush_;
  std::unique_ptr<EdgeFilter> edges_;
  ui::Toggle* turns_[3] = {};
  ui::Toggle* plane_ = nullptr;      // VS.25
  ui::Toggle* marks_ = nullptr;
  EqChip* marksMenu_ = nullptr;      // … and how they look
  EqChip* view_ = nullptr;           // kViewBelow
  MarkLook look_ = MarkLook::Cloud;  // while they are on
  bool markLines_ = false;
  PlotMode put_ = PlotMode::Find;  // the brush, put away while the picture is seen from the front
  doc::TrackId roomOf_;            // whose EQ the strip has room for (ToolStrip::setDynamicThere)
  ui::UiTree* observing_ = nullptr;
  SourceEqs eqs_;
  PaintedOn on_;                           // whose chain what is drawn goes through
  bool master_ = false;                    // the master's is meant, also when a single track is all there is (drawOn)
  std::vector<doc::PaintTarget> chosen_;   // the EQ that was picked, one a track
  doc::TrackId wanted_;                    // drawOn's, while the port does not list it
  std::vector<doc::TrackId> shownTracks_;  // of shown_
  ui::Toggle* sounds_[3] = {};
  VisualizerChain chain_;                  // of what is shown, while the sum or what is after it is wanted
  doc::TrackId container_;                 // whose that is; invalid: none
  bool summing_ = false, after_ = false;   // what is drawn
  std::string whereAfter_;                 // the group, or the master, that After is after; empty: there is none for what is shown
  bool addedOnly_ = false;                 // its name was clicked
  std::unique_ptr<Kept> kept_;             // VS.19; null: the pictures are the user's own, or follow somebody else's solo
  std::vector<uint32_t> silenced_;
  AddedSign* sign_ = nullptr;              // VS.52
  CardSolo::Tracks addedAmong_;            // who was soloed when it was asked for
  std::optional<std::pair<SourcePick, bool>> addedShown_;  // the pictures show it alone: pick_ and addedOnly_ from before
  ViewContext::Subscription eqSub_, handSub_, selectionSub_;
  static constexpr const char *kFollowText = "Follow Selection", *kFollowShort = "Selection";  // (in a narrow window)
  ui::Toggle* follow_ = nullptr;           // VS.33
  std::vector<doc::TrackId> taken_;        // the selection that is shown
  bool waits_ = false;                     // there is a newer one, and a hand at work
  bool whole_ = false;                     // all of the song or of a group was asked for in spite of a solo (drawOn); until the next selection
  PlotMode refused_ = PlotMode::Find;      // the tool that was in hand until something was selected that cannot be drawn on
  uint32_t applied_ = 0;                   // how often applyTool() was called
  bool unsoloed_ = false;                  // soloed(): without the card's
  bool keepTool_ = false;                  // refresh(): what is drawn on may reach further now, the tool stays
  uint32_t picks_ = 0;                     // VS.32: what is shown was picked in this window so many times
  std::unique_ptr<ViewSteps> steps_;       // until it is closed
};

VisualizerWindow* findVisualizer(const ui::Widget& from) noexcept;

}  // namespace pq::views::visualizer
