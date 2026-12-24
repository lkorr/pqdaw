#pragma once

// VS.2: the Visualizer window (pq/views/visualizer.h).
//
//   ┌ Visualizer ───────────────────────────────────────── × ┐
//   │ ◂ Drums   ■ Kick  ■ Snare  ■ Hats ▸  …                 │   Legend: every shown source by name and colour
//   │ [Find][EQ Line][EQ Brush] [EQ · Drums ▾]                │   ToolStrip: what the pointer does in the spectrogram, to which EQ;
//   │ (its controls)            [Marks] [Flat][3D][Front]     │   what the EQ's lines and strokes leave in it (eq_marks.h, VS.13);
//   │                                                         │   from where it is seen (turn_view.h, VS.10)
//   │ ┌ StereoPane: every source between left and right ────┐ │
//   │ ├ splitter ───────────────────────────────────────────┤ │
//   │ │ PrintPane: the spectrogram on the song's time       │ │   either view can be hidden, not both
//   └─────────────────────────────────────────────────────────┘
// Over both views: HighlightReadout (VS.3), who sounds in what is drawn around in one of them.
// The big window of the ordinary EQ (VS.4b): the EQ tools draw on the chain of what is shown, a track's, a group's or the
// master's (paintedOn), on the EQ the window was opened from or that was picked in the strip, else on the one at that chain's
// end (pq/document/paint_eq.h). Both pictures' sources, and the highlight's numbers, go through the EQs as they are now.
// Which sound (VS.12): each source's own, or their sum in a blend of their colours; before the chain of the group they are in (the
// master's at the top level), or after it, where one more name is in the list, what the chain adds. Both switches are for all three
// ways to see the spectrogram; the stereo image always shows each source by itself, before the chain. What is not there now (the sum
// of a few soloed tracks, which nobody hears) switches the button off and says why; the switch itself stays as the user left it.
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
#include "pq/views/visualizer_port.h"
#include "band_history.h"
#include "band_level.h"
#include "highlight_readout.h"
#include "print_pane.h"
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
class EqBrushTool;  // eq_brush_tool.h

// The names: a click shows one alone (again: all), a double-click or its arrow opens a group, hovering lights one.
class Legend final : public ui::Control {
public:
  static constexpr float kRowH = 22.0f;  // logical px
  static constexpr int kMaxLines = 3;    // more names than fit are cut shorter
  struct Item {
    doc::TrackId track;
    std::string name;
    Oklch colour;
    bool group = false, sounds = true;
    friend bool operator==(const Item&, const Item&) = default;
  };
  Legend();
  // `back`: the group whose members these are (empty: none); `only`: the one shown alone (invalid: all are).
  void set(std::vector<Item> items, std::string back, doc::TrackId only);
  std::function<void(doc::TrackId)> onHover;               // invalid: none
  std::function<void(doc::TrackId, bool open)> onPick;     // open: its members
  std::function<void()> onBack;
  // The one the pointer is on in a picture: its name is lit, nothing else happens. Invalid: none.
  void setLit(doc::TrackId t);
  doc::TrackId lit() const noexcept { return lit_; }

  int32_t heightFor(int32_t width) const;  // device px
  void setIndent(int32_t px);              // where the first line begins, device px: something else is there
  const std::vector<Item>& items() const noexcept { return items_; }
  ui::IRect itemRect(size_t i) const noexcept;
  ui::IRect backRect() const noexcept;

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onHoverChanged(bool hovered) override;
  ui::Cursor cursorAt(ui::Vec2 p) const override;
  ui::InfoText info() const override;

private:
  struct Place {
    int32_t x = 0, y = 0, w = 0;  // from the legend's corner; h: a row
  };
  int32_t place(int32_t width, std::vector<Place>& out) const;  // the back chip, then the items; returns the lines
  void ensurePlaced() const;
  int hit(ui::Vec2 p) const;  // −2 nothing, −1 back, else the item
  void hover(int i);
  std::vector<Item> items_;
  std::string back_;
  doc::TrackId only_, lit_;
  doc::TrackId pressed_;      // the last click was on; invalid: on none of them
  bool pressedBack_ = false;
  int hover_ = -2;
  mutable std::vector<Place> places_;
  mutable int32_t placedW_ = -1;
  int32_t indent_ = 0;
};

// What a chain adds, as one more track in the lists.
inline constexpr doc::TrackId kAddedTrack{UINT32_MAX};
inline constexpr Oklch kAddedColour{0.70f, 0.0f, 0.0f};

class VisualizerWindow final : public ui::FloatingWindow, private ui::TreeObserver {
public:
  static constexpr float kMinW = 380.0f, kMinH = 252.0f;
  static constexpr float kSoundsBeside = 600.0f;  // VS.12: from this width on [Ø] [Summed] [After] are in the top row
  enum class View : uint8_t { Stereo, Spectrogram };

  VisualizerWindow(ViewContext& ctx, VisualizerPort& port);
  ~VisualizerWindow() override;
  void setShown(View v, bool on);
  bool shown(View v) const noexcept;
  void closed();  // (the layer destroys it a frame later)

  Legend& legend() const noexcept { return *legend_; }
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
  const BandHistory& bands() const noexcept { return bands_; }
  TurnView& turn() const noexcept { return print_->turn(); }
  // VS.12: what the user wants, and whether that is what is there (else why()).
  enum class Sound : uint8_t { Summed, After, Marks };
  void setSound(Sound s, bool on);
  void setMarks(MarkLook look);  // VS.17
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

protected:
  void arrangeBody(ui::LayoutPass& pass, const ui::IRect& body) override;

private:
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
  void applyTool();  // VS.4: what the strip says, and the document, into the pane's hand
  void applyTurn();  // VS.10: the buttons and the tools, as the picture is seen
  void addSounds();
  uint32_t numberOf(doc::TrackId track) const noexcept;  // its source's (BandMotion::kMaster: it has none)
  void readChain();  // VS.12: summing_, after_ and chain_ for what is shown
  // Whether source `i` of the port is in the sound that is shown: all are, but in a sum and after a chain those that do not go into it.
  bool goesIn(const VisualizerSource& s) const noexcept;
  void onPointerDown(ui::Vec2 at) override;  // TreeObserver, from the first stroke that waited on
  void choose(const doc::PaintTarget& t);
  std::optional<EqChip::Text> eqText(const doc::PaintTarget& t, const std::string& refusal) const;
  void openEqMenu(ui::Vec2 at);
  void openMarksMenu(ui::Vec2 at);
  // VS.11
  void followBands();                    // the dynamic bands of the EQ that is painted on, while the window is on the screen
  void openSourceMenu(ui::Vec2 at);      // what the selected line listens to
  void listenTo(const doc::PaintBand& b, const std::optional<panel::PickedSource>& source);
  std::optional<Loudness> loudAt(const doc::PaintTarget& t, const LevelBand& band, double from, double to) const;
  // VS.33
  void addFollow();
  void select(doc::TrackId t);              // in the arrangement, and so here; invalid: the master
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
  // While the pictures follow it: the card, about what they showed before; its list, and what the EQs do to that.
  bool showBeside(doc::TrackId t);  // a row of somebody they do not show: him alone. False: they do
  void tellCard();
  void weighCard();
  bool eqsMoved() const;  // of what is drawn, or of what the card is about
  struct Kept {                       // all of that is as it was before
    SourcePick pick;
    std::vector<doc::TrackId> solo;
    bool addedOnly = false, master = false;
    PlotMode tool = PlotMode::Find, put = PlotMode::Find;
    PlotMode left = PlotMode::Find;   // what was in hand when the pictures had followed: else the user took something else
    int32_t namesH = 0, toolsH = 0;   // their room stays, so that nothing moves under the pointer that goes from S to S
    // The card's:
    std::string within;
    bool after = false, summing = false;
    doc::TrackId container;
    VisualizerChain chain;            // (nothing is printed of it meanwhile)
    std::vector<uint32_t> shown;
    SourceEqs eqs;
    bool goesIn(const VisualizerSource& s) const noexcept;  // VisualizerWindow::goesIn
  };
  ViewContext& ctx_;
  VisualizerPort& port_;
  Legend* legend_ = nullptr;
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
  ui::Toggle* turns_[3] = {};
  ui::Toggle* plane_ = nullptr;      // VS.25
  ui::Toggle* marks_ = nullptr;
  EqChip* marksMenu_ = nullptr;      // … and how they look
  MarkLook look_ = MarkLook::Cloud;  // while they are on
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
  bool addedOnly_ = false;                 // its name was clicked
  std::unique_ptr<Kept> kept_;             // VS.19; null: the pictures are the user's own, or follow somebody else's solo
  std::vector<uint32_t> silenced_;
  ViewContext::Subscription eqSub_, handSub_, selectionSub_;
  ui::Toggle* follow_ = nullptr;           // VS.33
  std::vector<doc::TrackId> taken_;        // the selection that is shown
  bool waits_ = false;                     // there is a newer one, and a hand at work
  bool whole_ = false;                     // everything was asked for in spite of a solo (drawOn on the master); until the next selection
  PlotMode refused_ = PlotMode::Find;      // the tool that was in hand until something was selected that cannot be drawn on
  bool unsoloed_ = false;                  // soloed(): without the card's
  bool keepTool_ = false;                  // refresh(): what is drawn on may reach further now, the tool stays
};

VisualizerWindow* findVisualizer(const ui::Widget& from) noexcept;

}  // namespace pq::views::visualizer
