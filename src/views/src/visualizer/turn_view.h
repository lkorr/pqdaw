#pragma once

// VS.10: the Visualizer's spectrogram seen from anywhere: one picture that turns, not a second one.
//
//        Flat                     3D                                Front
//   ┌ from above ──┐       ┌ in between ─────┐            ┌ from the front ─┐
//   │f ▒▓░  ▒▓░    │       │      ╱╲  older ╱│            │ dB  ╱╲   ●──╮    │
//   │  ░▒▓▒░░▒▓▒   │  ⇄    │  now ╲ ╲╱╲ ╱╲╱ ╱ │     ⇄      │ ●──╯  ╲╱╲  ╲╱╲  │
//   └──── time ────┘       └──── frequency ───┘           └── frequency ────┘
//
// While it is flat this view does not exist to anybody: it is hidden, nothing here is computed or rendered, and PrintPane draws
// and takes the pointer as ever. Turned, it lies over the whole pane.
//   picture     the terrain (pq/ui/terrain.h) is coloured by the spectrogram's own texture and stands as high as the same
//               composition says (PrintPicture::heights): sources, EQ, preview, dimmed and outdated parts are all in it. From
//               straight above it is the spectrogram pixel for pixel; what Flat has besides (rules, hatching, highlight, tools,
//               the playhead) fades out over the first degrees, so neither leaving nor reaching Flat is seen.
//   time        the box holds as much time as Flat shows: the depth's zoom is the same Ctrl + wheel, and turning changes what is
//               seen, not how much. Its front edge is NOW: the playhead while playing, the start marker while stopped. What came
//               before runs away from it and fades.
//   the way     between Flat and there (VS.38): what both show stays seen and only moves, the box slides from what Flat shows. Where a loop
//               makes them differ (Flat has the song as it is) both are drawn, the one fades into the other; so do two places of the song
//               that have nothing in common, each where it is. Never less light than one of them has. Let go of between them it is all
//               in the nearer one, and that is the one the tools are on (Side, lay()). Where they don't differ it is drawn once.
//               Playing: nothing lies after now (it would stand in front of it), unless "Ahead" is on, below. Stopped, with less song before the marker than the
//               box holds (at bar 1: none): the box holds the first bars instead, and what comes after the marker lies in front of
//               it, low and dim, so there is something to see. The same with a highlight after the marker (drawing one puts the
//               marker at its beginning): the box reaches to its end.
//   a loop      where the song goes back to the loop's beginning nothing in the box jumps: behind now lies what was played, the loop's end
//               behind its beginning (VS.23; LandTime: which part of the song lies where. The box' ticks are the song's at now and count on
//               over a seam; Piece: a stretch without one). A slice and a column of the picture are there once when the loop has room in
//               their rings, however often it is seen; a longer one goes on beside itself in them (Piece::slices, columns).
//               Each place of the song is there once, where it was heard last (VS.31, Piece::left): where it was heard before the floor is
//               empty, so a loop of 4 bars has 4 bars of land behind now. And up to now there is only what this pass has printed: the
//               analysis is some 0.1 s behind, and there the store has the pass before it (PrintStore::View::head, hear()).
//   Ahead       (a switch, 3D only) now stands at a third from the front, and before it lies what comes next, in a loop its beginning after
//               its end: as it was printed last, with the EQ as it is now, lower and see-through, thinnest before now, whose curves
//               show through it. Nothing is guessed: what was not printed is the floor. The tools work there as behind now: a place is the
//               song's tick that lies there. Off it is no work at all.
//   slices      a slice is S of the picture's columns, S the least with which the box fits into the terrain's 320 slots (longer
//               ranges: coarser slices, like the spectrogram's own columns); it lies fixed on the song and takes the PEAK of its
//               columns, so nothing flickers while it passes. One is uploaded when it changed, 3.5 KB:
//               it has two heights, eased (land_ease.h) for 3D and as printed for Front. The terrain and the pointer's land mix them by how
//               far it is turned to the front, so a turn makes and uploads no slice.
//   now         the front edge as finely as it was printed (10 ms at 120 BPM), not a slice: a wall with a line for each source in
//               its colour. While playing it rises at once and falls in kFall.
//   EQ          of the EQ that is painted on (EqLines: one for all that is shown), its response and its bands' nodes stand in the
//               front edge, drawn and grabbed as in the EQ's own display (panel/eq_plot.h), dark-rimmed over the sources; what it
//               does to them is in the picture already. A High Pass and a Low Pass are pulled in from its two ends (VS.35), as from
//               the edges of the flat picture; back there they are gone.
//   painting    (VS.13) with the EQ line or the brush in hand the left button works on the land, at the first surface under the
//               pointer (turn_land.h): the tool gets the same events in the same picture as in Flat, only the place comes from the
//               land, so strokes, fits, undo and preview are the very same, and the brush has the same ticks and octaves. That is
//               where a gesture starts; from there on the pointer goes over a level plane (Land::led), so a straight drag is a
//               straight stroke. The land sinks and rises with the preview, and while the song plays it runs on under the hand: a
//               stroke lies where the pointer was over the song at each moment, so a gesture that is about time (PlotTool::timing)
//               goes on in every frame, also while the pointer is still (VS.23, carry()), and over a loop's seam at its beginning; what is
//               about one stretch of the song (a line) stays on the side of it where it began (PlotTool::leaps). A tool's lines
//               and the brush's circle are laid over the land, faint where a ridge stands before them; a held pointer that is not
//               where its place is has a thin line to there. From the front there is no time to paint in: a line's frequency is read
//               off the front edge there, and the window refuses the brush. Marks: eq_marks.h, they are in the picture.
//   highlight   (VS.3, VS.39) what is in it is lit, all else dark, and the flat picture's light line goes around it, laid over the land as a
//               tool's lines are, whatever is in hand. placeOf() is where on the screen it lies: its card stands beside that.
//   dynamic     bands (VS.11, BandMotion): the front edge as it is heard, pushed down: a sheet in the band's colour hangs from the
//               level without it to the lit edge it is pushed to, the stronger the more it does, nothing at 0 dB. The dents run
//               back with the history, in a coat of the same colour, as far as is known what the band did; where it is not, the
//               picture stays as it was printed.
//               Their curves in the EQ are its display's: faint the most a band does, over it what it does now (readEq).
//
// Gestures, the same in Flat, 3D and Front and with every tool in hand (VS.22).
//   right drag   turns it, as fast sideways as up and down, wherever it began (kLimits); out of Flat it lifts off whichever way it is
//                pulled (turn::lifted). Zoomed or moved, it turns about the place it was taken at. Let go of within kEnd of Flat or
//                Front it goes there; never before that. A click of the right button is the node's (its menu) or the tool's.
//   middle drag  moves it: what was taken hold of stays under the pointer. In Flat that is the song's time and frequency (PrintPane).
//                A double-click is the way back: the view it opens with. So is 3D pressed again. (A touchpad has no such button: Shift
//                and the right one do the same.)
//   wheel        zooms towards the pointer (Flat's scrolls in frequency). It changes a node or a line only while that is held, or when it
//                is the selected one and the pointer is on it. Alt + wheel scrolls in frequency, Ctrl + wheel, Ctrl + Alt + wheel
//                and Shift + wheel do what they do flat: time, frequency, the start marker.
//   left         is the tool's; where it has nothing to do there (beside the land, a highlight from the front) it turns as well.
//                A node: drag, Shift fine, double-click 0 dB; selected: wheel Q, Alt + wheel stages. Double-click elsewhere: a new band.
//
// UI thread. Frames: while it turns, glides or the song plays; none at rest. Turning costs a new view for the GPU only.

#include <array>
#include <complex>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "band_motion.h"
#include "eq_lines.h"
#include "eq_marks.h"
#include "eq_plane.h"
#include "highlight_tool.h"
#include "land_ease.h"
#include "land_time.h"
#include "pointer_box.h"
#include "pq/ui/controls.h"
#include "pq/ui/fine_drag.h"
#include "pq/ui/terrain.h"
#include "pq/views/view_context.h"
#include "print_picture.h"
#include "turn_land.h"
#include "turn_pose.h"

namespace pq::views::visualizer {

class PrintPane;

using TurnMode = VisualizerTurn;

class TurnView final : public ui::Control {
public:
  static constexpr float kTurnSeconds = 0.5f, kGlideSeconds = 0.35f;
  static constexpr float kTurn = 0.3f;                     // degrees a logical px of a drag
  static constexpr float kSlop = EqLines::kSlip;           // logical px a press moves before it is a drag
  static constexpr float kEnd = 5.0f;                      // degrees: let go of this near to Flat or Front it goes there
  static constexpr float kFall = 0.12f;                    // seconds
  static constexpr float kFollow = 0.05f;                  // … and the colour of a sum follows whose it is
  static constexpr double kEqDb = 24.0;                    // the EQ's axis: ± this, 0 dB at half height (more of it for a higher sum: EqPlane::axis); a band's gain ends there
  static constexpr float kEqSize = 1.7f;                   // logical px a unit of the EQ's display takes
  static constexpr float kFacing = 0.3f;                   // from here on (the front edge's cosine to the viewer) its nodes can be taken
  static constexpr uint32_t kMostCurves = 20;              // sources with a line of their own
  static constexpr uint32_t kMaskCells = ui::kTerrainCols - kRows;
  static constexpr uint32_t kCurvePoints = 512;

  TurnView(ViewContext& ctx, VisualizerPort& port, PrintPane& pane, PrintPicture& picture);
  ~TurnView() override;

  // ---- which view ----
  TurnMode mode() const noexcept { return mode_; }  // that it has, or is turning to (Turned: any angle between)
  void setMode(TurnMode m, bool turning = true);
  bool ahead() const noexcept { return coming_->on(); }  // VS.23: what comes next is shown while it plays
  std::function<void()> onMode;                     // mode() is another one
  bool on() const noexcept { return on_; }          // not flat, or on the way
  bool covers() const noexcept { return on_ && away_ >= kVeil; }  // nothing of the flat pane is seen any more
  bool turnedByLeft() const noexcept { return turning_ && armedBy_ == ui::PointerButton::Left; }  // … at this moment, by hand
  bool byHand() const noexcept { return turning_ || shifting_; }  // a drag of the right or the left button turns or moves it, Flat too
  const cam3d::Pose& pose() const noexcept { return orbit_.pose; }
  // VS.32: how it is seen, or will be once it is there.
  struct Place {
    TurnMode mode = TurnMode::Flat;
    cam3d::Pose pose, home;  // home: where 3D opened in a pane of that size
    bool atHome = false;     // … and it is there
    std::optional<turn::Point> about;  // what the next drag turns it about (about_, moved_)
    bool moved = false;
    friend bool operator==(const Place&, const Place&) = default;
  };
  Place place() const noexcept;
  void goTo(const Place& to);  // in a glide, from wherever it is now
  void setAhead(bool on);
  // VS.43: where a sound of that level is in the front edge, as it is drawn: what the scale at the left of Front goes by.
  ui::Vec2 placeOfLevel(double hz, double db) const noexcept;
  static constexpr double kLevels[] = {-10.0, -30.0, -50.0};  // dB, its lines (over where the picture turns black, and off the EQ's own lines at the left)
  // How much the highs are lifted against the lows, here and in Front (RowHeights).
  float slope() const noexcept { return picture_.high().slope(); }
  void setSlope(float slope);
  std::function<void()> onSlope;  // it is another one

  // ---- what stands in the front edge ----
  // The EQ that is edited: `lines` looks after its bands (null: none is shown). `source`: whose moves BandMotion is asked for.
  // `together`: the EQ comes after the prints (the master's, a group's over its members), it is not in them.
  struct Edited {
    EqLines* lines = nullptr;
    uint32_t source = BandMotion::kMaster;
    bool together = false;
    LaneTime time;  // VS.15: where its lanes are in the picture
    friend bool operator==(const Edited&, const Edited&) = default;
  };
  void setEdited(const Edited& e);
  void setHighlight(const HighlightTool* t);  // its shape is lit
  // The box on the screen of all that is seen of a highlight, as the land was drawn last (laidOut(): it was, since it was turned); null: nothing.
  // PrintPane::onMapped says when that is another one, but for a song that plays and takes it along.
  std::optional<ui::IRect> placeOf(const HighlightShape& s) const;
  bool laidOut() const noexcept { return on_ && timed_ && !rows_.empty(); }
  // VS.25: the plane above the land; what the EQ in the front edge does, in the ticks of its lanes (Layer::time).
  void setPlane(EqMarks::Layer does);
  std::function<double()> handDb;  // the most the tool in hand does (0: there is none): the plane has room for it
  void setPlaneOn(bool on);
  void setMotion(const BandMotion* m);        // VS.11; the picture's marks ask it too, also while it is flat

  // ---- from the pane ----
  // A press of the right button over the flat picture, and all that follows up to its release. A click of it is the tool's.
  void pull(const ui::PointerEvent& e);
  bool pulling() const noexcept { return pulled_; }
  void wake();                           // something it shows is, or may be, another one
  void sourcesChanged();
  void printed(PrintPicture::Look look, double from = 0.0, double to = 0.0);  // PrintPane::follow while turned
  bool cancel();                         // Esc: a drag of a node is taken back, one of the picture ends
  void letGo();                          // … a node's only: its EQ is another one now
  void takeBack();                       // … a node's, and a filter that is pulled in: nothing can be edited here any more
  bool key(const ui::KeyEvent& e);

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onHoverChanged(bool hovered) override;
  void onFocusChanged(bool) override {}
  void onCaptureLost() override;
  void onFrame(double now) override;
  bool panBegin(ui::Vec2 pos) override;
  void panBy(ui::Vec2 delta) override;
  // The tool whose the left button is here: the pane's, else the highlight's, from anywhere but the front.
  PlotTool* hand() const noexcept;
  ui::Cursor cursorAt(ui::Vec2 p) const override;

  // What dynamic bands make at one moment, for the terrain's coats, over the rows: how much (0 … 1), and which band does the most
  // (after them, the two colours of marks: kCutTint, kBoostTint).
  struct Coat {
    std::array<float, kMaskCells> strong{};
    std::array<uint8_t, kMaskCells> band{};
    std::array<float, kMaskCells> field{};     // what the marks' lines are drawn from (EqMarks::OnLand)
    std::array<uint8_t, kMaskCells> broken{};
  };
  // Slice `n`: its columns' peaks, kRows of 0 … 1, eased (land_ease.h) and as they were printed, both pushed down; its coat. Returns what the
  // dynamic bands did there (Moves::key).
  uint32_t slice(int64_t n, float* eased, float* printed, Coat& coat, const LandEase::Part& part = {}) const;
  // … its heights as it is drawn now: the further it is turned to the front, the nearer to the printed ones.
  uint32_t slice(int64_t n, float* heights, Coat& coat, const LandEase::Part& part = {}) const;
  // Whose colour the slopes in the last one have, RGB8 (LandEase::tints). (In Front none is seen.)
  const std::array<uint32_t, kRows>& tints() const noexcept { return ease_.tints(); }

  // ---- tests ----
  // The song's stretch in the box, and now.
  struct Window {
    double t0 = 0.0, t1 = 0.0, now = 0.0;
  };
  const Window& window() const noexcept { return window_; }
  const turn::Lens& projector() const noexcept { return view_; }
  cam3d::Pose home() const noexcept { return turn::home(turnedRect()); }  // where 3D opens
  const turn::Across& across() const noexcept { return across_; }
  const ui::Terrain& terrain() const noexcept { return *terrain_; }
  const Land& ground() const noexcept { return land_; }
  const EqPlane& eqPlane() const noexcept { return plane_; }
  std::span<const float> eqCurve() const noexcept { return total_; }  // what the EQ does now, dB at eqHz()
  std::span<const double> eqHz() const noexcept { return hz_; }
  uint32_t eqReads() const noexcept { return eqReads_; }  // how often its bands were worked out
  const plane::Stand& stand() const noexcept { return stand_; }
  // Where a line of the tool can be taken hold of (PlotTool::Line::grips), as it was drawn last.
  struct Grip {
    ui::Vec2 px;
    Land::Place at;
    bool on = false;  // the line goes on to the next one
  };
  std::span<const Grip> grips() const noexcept { return grips_; }
  std::span<const PointerLine> pointerLines() const noexcept { return pointed_; }
  std::span<const ui::TerrainRow> rows() const noexcept { return rows_; }
  std::span<const ui::TerrainRowLook> looks() const noexcept { return looks_; }
  int64_t sliceColumns() const noexcept { return per_; }
  const std::array<uint16_t, kRows>& nowHeights() const noexcept { return sum_; }
  // The numbers beside the land as they were drawn last: frequencies ("1k"), bars ("9"), beats ("9.3").
  struct Number {
    ui::Rect box;        // its letters, device px
    float light = 0.0f;  // 0 … 1
    std::string text;
  };
  const std::vector<Number>& numbers() const noexcept { return numbers_; }
  const std::array<float, kRows>& fallen() const noexcept { return held_; }  // … as drawn
  std::optional<ui::Vec2> nodeOf(doc::DeviceId band) const;
  // Where a place of the picture is on the screen, on the land as it is drawn; the place under the pointer (null: none).
  ui::Vec2 onLand(double tick, double hz) const;
  struct Spot {
    double tick = 0.0, hz = 0.0;
  };
  std::optional<Spot> spotAt(ui::Vec2 p) const;
  TickSpan span() const noexcept;  // from the first to the last tick of the song that is in the box
  // What of the song lies where in the box (its time in ticks: window()), over a loop's seams too; to come: as far as the box goes.
  const LandTime& landTime() const noexcept { return folds_ ? time_ : plain_; }
  // On the way between Flat and the land, where they show something else (Side): how strongly each is drawn, the land over the flat picture.
  // One of them is always all there.
  float landStrength() const noexcept { return over_; }
  float flatStrength() const noexcept { return under_; }
  // What the tools are given: the box as a flat picture, its ticks those of the song at `x` (null: at now).
  PlotMap landMap(std::optional<float> x = std::nullopt) const noexcept;
  ui::Vec2 place(double hz, double db) const noexcept;  // in the front edge, device px
  // VS.35: where a filter is pulled in from: the end of the front edge's 0 dB, or of its curve where that is higher; device px.
  ui::Vec2 endPlace(EqLines::End e) const noexcept;
  uint64_t frames() const noexcept { return frames_; }

private:
  // awayOf: by then what the flat pane draws over the picture has faded (rules, tools, playhead), and its ruler and axis.
  static constexpr float kOver = 0.07f, kVeil = 0.2f;
  // A stretch of the song in the box, without a jump in it. Box ticks; the song is at box + by.
  struct Piece {
    double from = 0.0, to = 0.0, by = 0.0;
    double begins = 0.0, ends = 0.0;  // where the song jumps, in the box or not (nowhere: without end)
    int64_t slices = 0, columns = 0;  // how far its slices are moved in the terrain's ring, its columns in the picture's
    int64_t turn = 0;                 // how often the song had gone back before it
    double gone0 = 0.0, gone1 = 0.0;  // VS.31: this part of it was heard again since (gone0 = gone1: none): each place is there once, where it was heard last
    double song(double box) const noexcept { return box + by; }
    bool gone(double box) const noexcept { return box > gone0 && box < gone1; }
    // What is left of it, before and after that part: f(from, to).
    template <class F>
    void left(F&& f) const {
      if (gone1 <= gone0) return f(from, to);
      if (gone0 > from) f(from, gone0);
      if (gone1 < to) f(gone1, to);
    }
  };
  struct Slot {
    int64_t slice = std::numeric_limits<int64_t>::min();
    bool stale = true;
    uint32_t moved = 0;        // what the dynamic bands did there, as a number (Moves::key)
    LandEase::Part part;       // the columns there are before it
  };
  struct Moves {
    std::array<BandMove, doc::kMaxBandsPerChain> all;
    size_t n = 0;
    uint32_t heard = 0;             // how many of them as they are now (BandMotion::heard: what their marks are filled by)
    uint32_t key() const noexcept;  // the same for what looks the same (to 1/8 dB)
  };
  struct Node {
    doc::DeviceId band;
    uint32_t number = 0, type = 4;
    ui::Rgba colour = 0;
    ui::Vec2 at;       // device px
    bool off = false, gains = true;
  };

  bool editable() const noexcept { return edited_.lines != nullptr; }  // the EQ that stands there; not while it fades, on the way to Flat
  ui::Rect turnedRect() const noexcept;  // what the land fills
  void dragged(const ui::PointerEvent& e, bool flat);  // the press moves: past a click's reach it turns the picture, or moves it
  void beginTurn(ui::Vec2 at, bool flat);
  void turnTo(ui::Vec2 at);
  void endTurn();
  void viewChanged(bool stops, const turn::Lens& was);  // moved or zoomed by hand; `stops`: on its way to a view it does not get there now
  void leave();                // Flat → turned
  void land();                 // … and back
  void setModeNow(TurnMode m);
  bool readTime(float dt);     // window_; true: it is another one, or still gliding
  void lay();                  // window_ for the pose
  void layPieces();            // … and what is in it
  void layFlat(double from);   // … of the flat picture beside the land, from there on
  void swapSides() noexcept;   // the members of a Side are the other one's
  void swapGround() noexcept;  // … what was given to its terrain alone
  template <class F>
  void onLand(F&& f);          // … while f() runs: the land's
  bool rest(float dt);         // rest_
  void allStale() noexcept;    // every slice is worked out again
  int64_t slicesFor(double ticks) const noexcept;  // Piece::slices of the next one, that many ticks earlier in the song than this one's end
  size_t pieceAt(double box) const noexcept;       // pieces_ is not empty
  std::span<const Piece> nearPieces() const noexcept;  // those nearest to now: what is drawn as often as a loop is seen is drawn in these
  double boxAt(float T) const noexcept { return window_.t0 + 0.5 * (static_cast<double>(T) + 1.0) * (window_.t1 - window_.t0); }
  float depthOf(double box) const noexcept { return static_cast<float>(2.0 * (box - window_.t0) / (window_.t1 - window_.t0) - 1.0); }
  PlotMap mapOf(const Piece& p) const noexcept;
  double ticksPerSecond(double tick) const;
  bool read(PrintPicture::Look look, double from = 0.0, double to = 0.0);  // the picture over the box; true: another one
  bool prepare(ui::TexturePool* images);  // everything the terrain is drawn from; false: nothing to draw
  void slices(const Piece& p, int64_t first, int64_t last);
  struct Around;
  bool layRows(Around& out);   // rows_, looks_
  bool draw(const Around& of);  // … into terrain_
  void putUp();                // stand_ and the view
  uint32_t slotOf(const Piece& p, int64_t slice) const noexcept;
  void readNow(float dt);      // the front edge
  void hear();                 // how far this pass is printed
  PrintPicture::Pass passAt(const LandTime::Stretch& s, bool over) const;
  bool goneAt(double box) const noexcept { return !pieces_.empty() && pieces_[pieceAt(box)].gone(box); }
  void readShape();            // the lit patch
  void readEq();               // curve_, bands_
  void readBands();            // … as its dynamic bands do now, over what readEq made
  void mixed(std::span<const std::complex<double>> wet, std::vector<float>& db) const;  // … with its Mix, dB
  void placeNodes();
  bool movesAt(double tick, Moves& out) const;       // the dynamic bands' there; false: none, or none is known
  bool movesNow(Moves& out) const;                   // … in the front edge: stopped, the most each does in the stretch that is shown there
  // `m` at `tick`: over kRows by how much what leaves the EQ is another for them, its Mix with it, dB; coat: with theirs over it. False: nothing.
  bool pushOf(const Moves& m, double tick, float* db, Coat* coat) const;
  void cover(Coat& c, uint32_t band, const float* power) const noexcept;  // `power`: by how much it is another for that band (throughMix)
  void coatMarks(Coat& c, double tick0, double tick1) const;  // … where a mark (eq_marks.h) is stronger
  void veil(Coat& c, const float* db, double tick0, double tick1) const;
  void mark(const Coat& c, const bool* lit, float* cells) const noexcept;
  float facing() const noexcept { return view_.R[8]; }
  void paintLevels(ui::PaintContext& ctx, float alpha, bool names);
  void paintLabels(ui::PaintContext& ctx, float alpha);
  void paintEq(ui::PaintContext& ctx, float alpha);
  void readPointer();
  ui::Vec2 reachAt(ui::Vec2 at, float px) const;  // how far a ring of that radius round a place in landMap() is seen to reach, to the side and up
  const Node* nodeAt(ui::Vec2 p) const noexcept;
  const doc::PaintBand* band(doc::DeviceId id) const noexcept;
  bool wheelNode(const ui::PointerEvent& e);
  void dragNode(const ui::PointerEvent& e);
  // VS.35: a High Pass and a Low Pass are pulled in from the two ends of the front edge, as from the edges of the flat picture (EqLines::pull).
  std::optional<EqLines::End> endAt(ui::Vec2 p) const noexcept;
  float atEnd(EqLines::End e, float F) const noexcept;
  bool pulls() const noexcept { return edited_.lines != nullptr && edited_.lines->pulling().has_value(); }
  void pullTo(const ui::PointerEvent& e);
  void paintEnds(ui::PaintContext& ctx) const;
  float turnedTop() const noexcept;                          // how high what stands in the box is, once it is turned
  turn::Lens lensAt(const cam3d::Pose& p) const noexcept;    // the view from there
  bool settle(float dt);                                     // ends_ after a button's way that was broken off; true: they are others
  float heightOfDb(double db) const noexcept;  // of the EQ's curve, wherever it stands
  bool readPlane(EqPlane::Frame f);
  bool held() const;
  bool addAt(ui::Vec2 p);  // false: that is not on the front edge
  void openMenu(const Node& n, ui::Vec2 at);
  void run(const doc::ops::EditResult& r, const char* label);
  void changed() { markDirty(); }
  void arrange(ui::LayoutPass& pass) override;
  // ---- the tool in hand ----
  std::optional<PointedAt> pointedAt() const;  // what pointerLines() is about
  void offer(ui::Vec2 at);                    // PrintPane::onMenu, for a right click nobody took
  std::optional<ui::Vec2> placeAt(ui::Vec2 p, bool held) const;  // in landMap()
  bool overSong(ui::Vec2 p) const;  // a hand that holds a tool: there is something of the song in the box where it is
  // What a pointer that holds nothing is on: a line of the tool, as it is drawn (over the peaks, so not where the land under the
  // pointer is), or the land.
  std::optional<Land::Place> touched(ui::Vec2 p) const;
  bool give(const ui::PointerEvent& e);  // to it, at the place on the land; false: it is not the tool's
  void lastMove(bool frame);             // what was kept of the pointer's moves with a point
  void carry();                          // the song ran on under a hand that holds it
  void aim(ui::Mods mods);               // the pointer is over it, or lies still while it moves under it
  // Lines of the picture, laid over the land (map px: landMap's) like a rope: no higher than its peaks around there, and evenly from
  // one to the next. What stands behind the land is dimmer.
  struct Laid {
    ui::Rgba colour = 0;
    float width = 1.0f;
    bool under = false, dashed = false;
    float step = 5.0f;   // px of the picture from one place where it lies on the land to the next
    bool spare = false;  // on the screen straight stretches of it have two points
  };
  struct Rope {  // such a place
    float F, T, H, way, ground;  // H: of the line
    bool in = false, seen = true;
  };
  // (as far as they lie in `on`: where the song jumps they go on in the next piece, by its own map)
  void layOver(ui::DrawList& dl, const PlotMap& m, const Piece& on, std::span<const ui::Vec2> points, const Laid& how);
  struct Reach;
  void stepAlong(const PlotMap& m, std::span<const ui::Vec2> points, float step);  // → rope_: where it goes …
  void lookAlong(const Reach& reach, std::span<Rope> rope, float step, size_t from, size_t to);  // … how high, and is it seen
  void strokeAlong(ui::DrawList& dl, std::span<const Rope> rope, const Laid& how, float scale);
  void paintTool(ui::PaintContext& ctx, float alpha);
  template <class F>
  void eachEdge(const PlotMap& m, const Piece& on, F&& f);  // the highlight's: f(points, how)
  void keepEdge(const PlotMap& m);
  void layEdge(ui::DrawList& dl, const PlotMap& m, const Piece& on);
  void tellPlace();

  ViewContext& ctx_;
  VisualizerPort& port_;
  PrintPane& pane_;
  PrintPicture& picture_;
  cam3d::Orbit orbit_;
  TurnMode mode_ = TurnMode::Flat;
  bool on_ = false, pulled_ = false, armed_ = false, turning_ = false, shifting_ = false;
  ui::PointerButton armedBy_ = ui::PointerButton::Left;
  bool missed_ = false;  // a frame was wanted while nobody saw it (minimised): paint() asks again
  ui::Vec2 press_{};
  ui::Vec2 turnFrom_{};               // the drag that turns: where the pointer was last; lifts_: where it began
  bool lifts_ = false;                // … out of Flat
  std::optional<turn::Point> about_;  // … about this, which stays where it is seen: the land's middle (null); once it was moved or zoomed by
  bool moved_ = false;                //   hand (moved_), what is in the middle then
  turn::Hold hold_;                   // … as the drag took hold of it
  turn::Ends ends_;                   // on how many degrees before Flat and Front it becomes what is seen there
  cam3d::Pose home_ = turn::home({});  // where 3D opened last: while nothing was touched it goes with the pane
  cam3d::Pose panPose_, panSet_;      // the drag that moves: the pose it began with, the one it made
  ui::Vec2 panWay_{};
  float away_ = 0.0f, front_ = 0.0f;  // awayOf, frontOf the pose
  double last_ = 0.0;                 // the frame before
  uint64_t frames_ = 0;

  // time
  Window window_;                     // as drawn
  double now_ = 0.0, flatTicks_ = 0.0, end_ = 0.0;  // now; how much Flat shows; the box' end once turned
  double slip_ = 0.0;                 // the box is this far from there, gliding
  float slipWay_ = 1.0f, after_ = 1.0f;  // … ; how much is seen of what lies after now
  bool playing_ = false, timed_ = false;
  uint32_t run_ = 0;                  // PlotMap::run: how often it jumped
  double loopFrom_ = 0.0, loopTo_ = 0.0;  // the loop, as last read
  LandTime time_, plain_;             // plain_: the song as it is, on the way to Flat
  bool folds_ = true;                 // time_ is what is in the box
  std::vector<Piece> pieces_;         // … from the back to the front; before the song's beginning there is none
  std::vector<EqPlane::Part> sheets_;  // … for the plane: what is known of them, before now and after it
  Piece at_;                          // of the one now is in: slices, columns, turn
  std::vector<PrintPicture::Piece> parts_;
  std::vector<TickSpan> near_;
  ui::DragBox* tilt_;                 // "Tilt": slope()
  ui::Toggle* coming_;                // "Ahead": while it plays what comes next is there
  float ahead_ = 0.0f;                // … how much of it
  bool unfolds_ = false;              // … it comes or goes: the box moves
  int64_t heldTurn_ = 0;              // Piece::turn where the tool's gesture began
  double heldBy_ = 0.0;               // … and Piece::by, as it was there: PlotTool::runsOn()
  double heldTick_ = 0.0;             // … and the tick it got last
  FrameMoves moves_;                  // while a point is dragged
  double began_ = -std::numeric_limits<double>::infinity();  // … where it began to play or was put (box ticks)
  double heard_ = -1.0;               // … all that has been printed of what was heard ends here (box ticks); below 0: nobody says so
  double printedTo_ = -1.0;           // while playing nothing new is there after it (box ticks)

  // the terrain
  std::unique_ptr<ui::Terrain> terrain_ = std::make_unique<ui::Terrain>();
  std::array<Slot, ui::kTerrainSlots> slots_;
  bool there_ = false;                // it is drawn
  // VS.38: on the way between Flat and the land, where they show something else (the song as it is and a loop's passes; two places of the
  // song that have nothing in common), both are there: each a terrain of its own, seen alike, one fades into the other. The members have
  // the one that is nearer, which the tools are on; this the other one, by the same names.
  struct Side {
    Window window;
    std::vector<Piece> pieces;
    std::unique_ptr<ui::Terrain> terrain = std::make_unique<ui::Terrain>();
    std::array<Slot, ui::kTerrainSlots> slots;
    std::vector<ui::TerrainRow> rows;
    std::vector<ui::TerrainRowLook> looks;
    uint32_t frontRow = 0;
    bool wall = false, there = false;
    Land land;
  };
  std::unique_ptr<Side> beside_;      // null: there is no difference, or it is not on the way
  bool flat_ = false;                 // … the members have the flat picture, it has the land
  std::optional<bool> apart_;         // nothing of the flat picture is in the land's box: neither goes to where the other one is
  TickSpan both_;                     // … what is in both, and in one place (box ticks)
  float way_ = 1.0f;                  // from the one (0) to the other
  float over_ = 1.0f, under_ = 0.0f;  // how strong the land is, and the flat picture under it
  float rest_ = 0.0f;                 // nobody turns it: it is all in one of them, wherever it stands
  int64_t per_ = 0;                   // columns a slice
  double column_ = 0.0;               // ticks each
  std::vector<float> batch_, printed_;  // slices on their way to the terrain; their second heights
  std::vector<ui::TerrainRow> rows_;
  std::vector<ui::TerrainRowLook> looks_;
  std::vector<ui::TerrainCurve> curves_;
  uint32_t frontRow_ = 0;
  bool wall_ = false;                 // now is in the box
  turn::Lens view_;
  turn::Across across_;
  mutable LandEase ease_;             // (what it made is kept)
  int64_t newest_ = std::numeric_limits<int64_t>::max();  // from this slice of the song on the land has what an earlier pass printed

  EqPlane plane_;                     // VS.25
  std::vector<doc::PaintBand> answers_;  // the dynamic bands in it
  plane::Stand stand_;                // … and where the EQ stands: up there, or in the front wall

  // the tool in hand
  Land land_;
  ui::Mods mods_ = ui::mod::kNone;    // as of the last event
  std::optional<ui::Vec2> hand_;      // where it is, in landMap(); null: beside the land
  Land::Place from_;                  // where its gesture started …
  ui::Vec2 grip_;                     // … and how far from the pointer that is seen (px): on a line it took hold of
  bool left_ = false;                 // the box has gone to another place of the song since: until it is over the song there (give)
  bool jumped_ = false;               // … by a jump: until its side of a loop's seam is found again
  bool sizing_ = false;               // its gesture is about the way on the screen: from here, there it was
  ui::Vec2 sizeFrom_{}, sizeAt_{};
  std::vector<ui::Vec2> laid_, shade_, outline_, part_, thin_;
  std::vector<Rope> rope_;
  std::vector<float> ropeHeights_;
  turn::AcrossRows acrossRows_;
  std::vector<Grip> grips_;           // PlotTool::Line::grips, where they are seen, as they were drawn

  // now
  std::array<uint16_t, kRows> sum_{};
  std::vector<uint16_t> each_, read_;
  std::vector<float> cells_;          // the lines' heights by the mask's cells
  std::array<float, kRows> held_{};   // … as they fall
  std::vector<float> heldEach_;
  std::array<float, kRows> other_{};  // summed: how much of the colour is nobody's (SumMixer::kUnknown)
  std::vector<uint32_t> heldOf_;      // whose they are
  float waited_ = 0.0f;               // seconds since they fell last
  std::array<float, kRows> without_{};  // the level without the dynamic bands
  bool pushed_ = false;
  double nowAt_ = -1.0;               // the tick they were read at
  bool nowStale_ = true;
  std::vector<uint32_t> curveOf_;     // which sources have a line, by place

  // the lit patch
  const HighlightTool* highlight_ = nullptr;
  HighlightShape shape_;
  std::array<std::vector<HighlightShape::Stretch>, 2> lit_;  // readShape: what of each slice was in it, and is
  mutable std::vector<HighlightShape::Stretch> cuts_;        // placeOf()
  struct Seen {
    cam3d::Pose pose;
    ui::IRect in;
    double row0 = 0.0, row1 = 0.0, ticks = 0.0;
    bool operator==(const Seen&) const = default;
  };
  // Its edge as it lies on the land. Where it goes is worked out once, for some way beyond the box: a song that plays only moves it. How
  // high it lies there and what hides it is looked up again while the song plays, some of it in every frame; else when anything changed.
  struct Rim {
    struct Part {
      int64_t turn;  // of its piece
      size_t end;    // of steps
    };
    bool laid = false, whole = false;  // whole: all of it was looked up since anything changed
    size_t next = 0;                   // which part is next
    turn::Lens view;
    turn::Across across;
    int32_t high = 0;  // of the box, px
    double from = 0.0, t0 = 0.0, ticks = 0.0;  // the box: where it was when the edge was laid, and is for the steps; its length
    uint64_t land = 0;
    uint32_t run = 0;
    int64_t turn = 0;
    Laid how;
    std::vector<Rope> steps;
    std::vector<Part> parts;
  } rim_;
  std::optional<Seen> toldFrom_;     // tellPlace(): seen like this …
  std::optional<ui::IRect> told_;    // … it was there
  bool tells_ = false;               // … which the next frame says

  // the EQ
  Edited edited_;
  const BandMotion* motion_ = nullptr;
  uint64_t motionStamp_ = 0;
  std::optional<doc::PaintEq> eq_;    // as curve_ has it
  double eqTick_ = 0.0, eqRow0_ = 0.0, eqRow1_ = 0.0;
  double eqLane_ = 0.0;               // … when that is on the bands' lanes
  bool eqMoves_ = false;              // a band has lanes
  uint32_t eqReads_ = 0;
  uint64_t eqStamp_ = 0;              // motion_'s, where a band is dynamic
  bool stands_ = false;               // there is an EQ in the front edge, or there can be
  std::vector<double> hz_;
  std::vector<std::complex<double>> whole_, one_;            // of the static bands together; scratch
  std::vector<std::vector<std::complex<double>>> dynamicH_;  // of each dynamic band at its Gain (else empty)
  std::vector<double> curveRow_;
  std::vector<std::complex<double>> turns_;  // hz_ as the filters take them, at …
  double turnsAt_ = 0.0;                     // … this sample rate (0: hz_ is new)
  std::vector<float> curveF_;                // curveRow_ across the box, as it was …
  turn::Across curveIn_;                     // … bent then
  std::vector<float> total_;          // dB at hz_
  std::vector<std::vector<float>> bandDb_, bandFull_;  // what each does now (nothing: empty); the most a dynamic one does (else empty)
  std::vector<float> totalFull_;      // … and all of it with every dynamic one at its Gain (none: empty)
  float high_ = 0.0f;                 // the most of these two, dB over 0
  std::vector<float> bandNow_;        // the gain each applies now, dB
  std::vector<Node> nodes_;
  std::optional<EqLines::End> pullsAt_;  // the pointer is at it, or pulls from there …
  bool endLeft_ = false;             // … and has been away from it: back there the filter is gone
  doc::DeviceId hover_, dragged_;
  ui::Vec2 dragFrom_{}, dragPress_{}, dragAt_{};  // (the node where dragWay_ begins, and now)
  ui::FineDrag dragWay_;
  bool resting_ = false;  // it has not left the press yet (EqLines::kSlip)
  ui::FineValue dragQ_;
  uint64_t wheelKey_ = 0;
  doc::DeviceId wheeled_;
  float aside_ = 0.0f;  // parts of a notch that did not move the song yet
  double wheelQ_ = 0.0;
  std::optional<ui::Vec2> pointer_;
  std::vector<PointerLine> pointed_;
  std::vector<Number> numbers_;
  ui::Vec2 ringBy_{};                 // … that much further from the pointer (pointerBox)
  std::optional<PointedAt> edge_;     // … and what that is about, where it is the front edge
  std::vector<ui::Vec2> pts_, base_, dev_;
  std::vector<float> dbs_;  // (paintEq)
  std::vector<ui::Rgba> cols_;
  std::vector<uint32_t> idx_;
};

}  // namespace pq::views::visualizer
