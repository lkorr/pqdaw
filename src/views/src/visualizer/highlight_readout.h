#pragma once

// VS.3: who sounds in what somebody drew around in the Visualizer: the two highlights' owner and the card beside them.
//
//   ┌ 180 – 640 Hz ────────── F#3 – D#5 ┐
//   │ Bars 13.2 – 17                     │   the song's time, or: at the start marker, the last second
//   │ ■ Pad  ▇▇▇▇▇▇▇  61 %   0 dB  S  EQ │   power shares of every shown source, the loudest first
//   │ ■ Keys ▇▇▇      31 %  −3 dB  S  EQ │   pointed at: it alone is lit; clicked: selected and shown alone; EQ: cut it (cut_here.h)
//   │ ■ 3 others       8 %  −9 dB        │   S: soloed (VS.19); of Added: only that is heard (VS.52)
//   │ ☐ Show only soloed                 │
//   │ ▲ Older than the last edit: Keys   │   what the numbers do not know
//   └────────────────────────────────────┘
// A highlight in the spectrogram is time × frequency; its time is also what the stereo image shows while the song does not
// play, and the start marker goes to its left edge. One in the stereo image is pan × frequency at the time that image shows,
// so both together are "left, at 300 Hz, in these two bars". The card is about the one touched last. It never moves what
// plays. Gone with Esc (the last one first) or with a click beside it in its own picture.
//
// Not misleading:
//   whom        the shown sources: never a group and its members both (source_set.h); returns are sources of their own. Showing
//               one alone (SourcePick::only) changes the pictures, not the numbers.
//   what        power, before the master's own devices (docs/plans/VS.md), but through the EQs as they are now (VS.4b), those of the
//               group whose members are shown, or of the master, too
//   unknown     a remark says what part was never printed, who was missing when it was, whose print is older than its edit
//   nothing     no rows where nothing sounds, and "very quiet" where 100 % is next to nothing
//
// Solo (VS.19, card_solo.h): only listened to, for as long as the highlight is there: with it, or with one around something its
// track is not in, or with the card's view hidden, or once the card is about others, what was soloed before is again. Nothing in the window changes with it but what
// is heard; "Show only soloed" (ViewPrefs::visualizerSoloShows) has the pictures follow it, as any other solo
// (VisualizerWindow::followSolo). The card stays about everything there was either way, and a track that is soloed keeps
// its row, however quiet: its lit S is there to end it.
//
// Where: beside the highlight, never over it while there is room anywhere else. Turned (VS.39), beside the box on the screen of what is seen of it on
// the land (TurnView::placeOf). It has its side from the beginning of a drag to the end, and then another one if it is in the way there. A song
// that plays carries the highlight off, or under it, and it stays where it is: one reads it, and clicks in it, meanwhile.
//
// Measured at most once a frame, and only when something changed; while playing again kLive times a second if something was
// printed in it. UI thread.

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "card_solo.h"
#include "highlight_measure.h"
#include "highlight_tool.h"
#include "legend.h"
#include "pq/ui/controls.h"
#include "pq/views/view_context.h"
#include "print_pane.h"
#include "source_colours.h"
#include "stereo_pane.h"

namespace pq::views::visualizer {

// "9 – 11", "6.3.2 – 7.4.2 and 5.1.1 – 5.1.3": these stretches of the song, of more than two the first two and how many more.
std::string barsOf(const TimeSigMap& sigs, std::span<const HighlightShape::Time> times);

// Where a card of w × h goes beside `region` in `area`: to its right, left, below, above; the side it had if it still
// fits there. No room on any side: the corner of the area where it covers least of the region.
enum class CardSide : uint8_t { None, Right, Left, Below, Above };
ui::IRect placeCard(const ui::IRect& region, int32_t w, int32_t h, const ui::IRect& area, int32_t gap, CardSide& side) noexcept;
// … beside what lies on the land (VS.39), where a region moves and grows in leaps of a peak's height: on the side with the most room, for as long as
// it has room there, and in a drag (`drags`) whatever comes. From where it is (`card`; empty: nowhere yet) it goes no further than it must.
ui::IRect placeBeside(const ui::IRect& region, int32_t w, int32_t h, const ui::IRect& area, int32_t gap, const ui::IRect& card, bool drags, CardSide& side) noexcept;

class HighlightReadout final : public ui::Control {
public:
  static constexpr double kLive = 8.0;       // a second
  static constexpr size_t kMostRows = 10;    // with the one for the others
  static constexpr float kFold = 0.01f;      // shares below this are folded into it
  static constexpr float kTold = 0.02f;      // a part of the time that is worth a remark
  static constexpr float kNothingDb = -103.0f;  // of power: the least that is seen at 20 kHz (kLeastBright), where that is the quietest
  static constexpr float kQuietDb = -62.0f;
  struct Source {
    uint32_t source = 0, revision = 0;
    doc::TrackId track;
    std::string name;
    Oklch colour;
    std::shared_ptr<const StillRights> still;
    bool silenced = false;  // VS.19: he is not heard because of a solo that was made here: what is printed of him counts
    friend bool operator==(const Source&, const Source&) = default;
  };
  enum class On : uint8_t { None, Song, Stereo };

  HighlightReadout(ViewContext& ctx, VisualizerPort& port, StereoPane& stereo, PrintPane& print);

  std::function<void(doc::TrackId)> onHover;  // a row is pointed at; invalid: none
  std::function<void(doc::TrackId)> onPick;   // clicked
  std::function<void(doc::TrackId, ui::Vec2 at)> onEq;  // its EQ button (VS.4b); at: beside it, for a menu
  // Where the highlight of the card is: all of it, and each stretch of the song (as heard: over a loop's end what is before it comes first) with
  // what is highlighted there. ticks: as the picture has them. In the stereo image it is in the stretches of the song's highlight too that the image
  // shows, if there is one, also while the song plays; no stretches: there is none.
  struct Place {
    struct Part {
      double from = 0.0, to = 0.0, lowHz = 0.0, highHz = 0.0;
    };
    double lowHz = 0.0, highHz = 0.0;
    std::vector<Part> parts;
  };
  std::optional<Place> place() const;
  double inPrint(double tick) const noexcept { return measure_.inPrint(tick); }  // where the numbers are read of what is drawn there
  std::function<void()> onSolo;               // VS.19: others are listened to, or "Show only soloed" was switched

  // Everything that is shown, also what `only` leaves out of the pictures. `within`: of what they are the parts ("in Drums"; empty: of all).
  // `cut`: there are more than are counted.
  void setSources(std::vector<Source> sources, doc::TrackId only, std::string within, bool cut);
  // After it: what the EQs do to each of them (PrintPicture::Source::now, then) and to `all` together, as the picture shows it.
  // VS.12: `chain` too; then the numbers are about the sound after it.
  void setGains(std::span<const PrintPicture::Source> sources, RowGainPtr all, const PrintPicture::Chain& chain = {});
  // VS.39: how both are drawn. onFind: the brush's size was turned in a picture (`done`: let go of).
  void setFind(const FindSettings& f);
  std::function<void(const FindSettings&, bool done)> onFind;
  void printsChanged();  // while nothing plays (VisualizerPort::changed)
  // Esc: takes the last highlight away; false: there is none.
  bool clear();
  // VS.32: these again (empty: none), and which of them the card is about.
  void put(const HighlightShape& song, const HighlightShape& stereo, On on);
  // A view was hidden or shown: the card is about a highlight that can be seen, if there is one.
  void viewsChanged();

  // VS.52: the S of what the effects add was pressed, or what it was pressed for is over. setAdded: whether that alone is heard now.
  std::function<void(bool)> onAdded;
  void setAdded(bool heard);

  const CardSolo& solo() const noexcept { return solo_; }
  void endSolo() { solo_.end(); }  // the window closes
  bool soloLeft() const { return solo_.on() && soloElsewhere(); }  // nobody in the card is heard any more: it is about to end
  const std::string& within() const noexcept { return within_; }
  const std::vector<Source>& sources() const noexcept { return sources_; }

  On on() const noexcept { return on_; }
  const HighlightTool& tool(On which) const noexcept { return which == On::Stereo ? stereoTool_ : songTool_; }
  const HighlightShares& shares() const noexcept { return measure_.shares(); }  // by place in the sources
  uint32_t slicesRead() const noexcept { return measure_.slicesRead(); }

  // ---- the card ----
  struct Row {
    int32_t source = -1;  // place in the sources; −1: the others
    std::string name, percent, below;
    float share = 0.0f;
    bool outdated = false;
  };
  const std::vector<Row>& rows() const noexcept { return rows_; }
  const std::string& range() const noexcept { return range_; }
  const std::string& notes() const noexcept { return notes_; }
  const std::string& when() const noexcept { return when_; }
  const std::vector<std::string>& remarks() const noexcept { return remarks_; }
  ui::IRect card() const noexcept { return card_; }  // empty: not to be seen
  ui::IRect rowRect(size_t i) const noexcept;
  ui::IRect eqRect(size_t i) const noexcept;    // its EQ button; empty: it is no track
  ui::IRect soloRect(size_t i) const noexcept;  // its S; empty: it is no track
  ui::IRect showsRect() const noexcept;         // "Show only soloed"; empty: there is nothing to solo

  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  bool hitsAt(ui::Vec2 p) const noexcept override { return card_.contains(p); }
  bool onPointer(const ui::PointerEvent& e) override;
  // The card is in nobody's way: the wheel and a middle drag over it move the spectrogram under it.
  bool panBegin(ui::Vec2 pos) override;
  void panBy(ui::Vec2 delta) override { print_.panBy(delta); }
  void panEnd() override { print_.panEnd(); }
  void onFrame(double now) override;
  void onTimer(uint32_t id) override;
  ui::Cursor cursorAt(ui::Vec2 p) const override;
  ui::InfoText info() const override;

protected:
  void onHoverChanged(bool hovered) override;
  void onFocusChanged(bool) override {}

private:
  const HighlightTool& active() const noexcept { return tool(on_); }
  const ui::Widget& paneOf(On which) const noexcept { return which == On::Stereo ? static_cast<const ui::Widget&>(stereo_) : print_; }
  void touch(On which);
  bool isTrack(size_t row) const noexcept;             // not: the others, what the effects add
  ui::IRect lastButton(size_t row) const noexcept;     // where a track has its EQ button
  std::vector<HighlightShape::Time> measured() const;  // the stretches of the song the numbers are about (barsKnown)
  void rangeOfSong();  // the stereo image shows the time the highlight in the song is about
  void wantNumbers(bool sound);
  void shapeChanged(On which);
  void live();
  void write();  // the numbers → the card's texts
  void writeRows(const HighlightShares& s);
  void writeRemarks(const HighlightShares& s);
  void reposition(bool numbers = false);  // `numbers`: only what the card says is another thing
  void damageCard();
  int hit(ui::Vec2 p) const noexcept;
  bool barsKnown() const noexcept { return on_ == On::Song || (songTool_.has() && !stereo_.playing()); }  // it is about those of the song's highlight
  enum class Part : uint8_t { Row, Solo, Eq, Shows };  // of the card
  Part partAt(int row, ui::Vec2 p) const noexcept;
  void hover(int row, Part part = Part::Row);
  void checkSolo();
  bool soloElsewhere() const;
  // Of a solo that was made in here, a track's or Added's: there is one; it keeps the row of `t`; it is over.
  bool holdsSolo() const noexcept { return solo_.on() || addedMine_; }
  bool holdsSolo(doc::TrackId t) const noexcept { return solo_.made(t) || (addedMine_ && t == kAddedTrack); }
  bool staysRow(doc::TrackId t) const noexcept { return holdsSolo(t) || (added_ && t == kAddedTrack); }  // however few there is room for
  void letSolo();
  int32_t px(float v) const noexcept;

  ViewContext& ctx_;
  StereoPane& stereo_;
  PrintPane& print_;
  HighlightTool songTool_, stereoTool_;
  HighlightMeasure measure_;
  std::vector<Source> sources_;
  doc::TrackId only_;
  std::string within_;
  bool cut_ = false;
  On on_ = On::None;
  bool shape_ = false, sound_ = false;  // to be measured again: what is in the shape; what there is
  uint32_t timer_ = 0;

  std::vector<Row> rows_;
  std::vector<uint32_t> order_;  // the sources as they stood
  std::string range_, notes_, when_;
  std::vector<std::string> remarks_, lines_;  // lines_: as they are broken
  bool warned_ = false;                       // the first remark is about something missing
  ui::IRect card_;
  int32_t nameW_ = 0;  // the names' column, device px
  CardSide side_ = CardSide::None;
  bool drags_ = false;  // the highlight was being drawn when it was placed last
  int hover_ = -1;
  Part part_ = Part::Row;  // … on this of it (Shows: on no row)
  CardSolo solo_;
  bool added_ = false, addedMine_ = false;  // VS.52: Added alone is heard; it was asked for in here
  bool fresh_ = false;     // drawn around something else since the numbers were last whole: is who is soloed in it?
  int32_t showsW_ = 0;     // "Show only soloed", device px
  ViewContext::Subscription viewSub_, docSub_;
};

}  // namespace pq::views::visualizer
