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
//   time        (VS.48) the box is the stretch of the song that the pane shows: one place of the song in Flat, 3D, Front and on the way between
//               them, moved by the same rules (print_pane.h goAlong) and gestures. So turning moves nothing but the view, what stands still in
//               one of them stands still in all, and a loop that has room lies there once, however often it is played.
//               The land has the same light wherever now is; the back a little less.
//   after now   lies what an earlier pass has printed, with the EQ as it is now; while it plays it is seen with Ahead only (PrintPane::later), as
//               flat. Nothing is guessed: what was not printed is the floor. The tools work there as behind now.
//               Up to now there is only what this pass has printed: the analysis is some 0.1 s behind, and there the store has the pass before
//               it (PrintStore::View::head, hear()).
//               From the front there is no time to be seen: what is over is faint behind the curves of now, the fainter the longer it is over; in
//               a loop that is all of it, so nothing is another one there where it goes back.
//   slices      a slice is S of the picture's columns, S the least with which the box fits into the terrain's 320 slots (longer
//               ranges: coarser slices, like the spectrogram's own columns); it lies fixed on the song and takes the PEAK of its
//               columns, so nothing flickers while it passes. One is uploaded when it changed, 3.5 KB:
//               it has two heights, eased (land_ease.h) for 3D and as printed for Front. The terrain and the pointer's land mix them by how
//               far it is turned to the front, so a turn makes and uploads no slice.
//               In place nothing is uploaded but what is printed anew: a slice when all of it is known. One that lies after now looks back to
//               columns that change under the playhead; it waits with that until it is played itself, or the song stops (Slot::older).
//   now         the front edge (its name from when it always was the box' front; seen from there it still is), as finely as it was printed (10 ms at
//               120 BPM), not a slice: a wall with a line for each source in its colour, at now's place on the land. While playing it rises at once
//               and falls in kFall. Its curves are seen through what lies before it. With now elsewhere in the song it is there from the front only.
//   EQ          of the EQ that is painted on (EqLines: one for all that is shown), its response and its bands' nodes stand in the
//               front edge, drawn and grabbed as in the EQ's own display (panel/eq_plot.h), dark-rimmed over the sources; what it
//               does to them is in the picture already. Under a hand it stands still, and then goes on with now; with now elsewhere it is at the
//               box' near end. A High Pass and a Low Pass are pulled in from its two ends (VS.35), as from
//               the edges of the flat picture; back there they are gone.
//   painting    (VS.13) with the EQ line or the brush in hand the left button works on the land, at the first surface under the
//               pointer (turn_land.h): the tool gets the same events in the same picture as in Flat, only the place comes from the
//               land, so strokes, fits, undo and preview are the very same, and the brush has the same ticks and octaves. That is
//               where a gesture starts; from there on the pointer goes over a level plane (Land::led), so a straight drag is a
//               straight stroke. The land sinks and rises with the preview. Where the song runs under the hand (Follow Playhead, or the
//               playhead comes near the end of the box) a stroke lies where the pointer was over the song at each moment, so a gesture that
//               is about time (PlotTool::timing) goes on in every frame, also while the pointer is still (VS.23, carry()). A tool's lines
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
//                and Shift + wheel do what they do flat: they zoom in time about the place under the pointer and in frequency, and go through the song.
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
  // VS.43: where a sound of that level is in the front edge, as it is drawn: what the scale at the left of Front goes by.
  ui::Vec2 placeOfLevel(double hz, double db) const noexcept;
  static constexpr double kLevels[] = {-10.0, -30.0, -50.0, -70.0};  // dB, its lines (at the left, off the EQ's own lines)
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
  // PrintPane::onMapped says when that is another one.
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
  void comesIn() noexcept { comes_ = true; }  // a page is turned, or what lies after now is seen from here on: the land grows from now on, kComingSlices a frame
  void sourcesChanged();
  void printed(PrintPicture::Look look);  // PrintPane::follow while turned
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
  uint32_t slice(int64_t n, float* eased, float* printed, Coat& coat) const;
  // … its heights as it is drawn now: the further it is turned to the front, the nearer to the printed ones.
  uint32_t slice(int64_t n, float* heights, Coat& coat) const;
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
  PlotMap landMap() const noexcept;  // what the tools are given: the box as a flat picture
  bool here() const noexcept { return here_; }        // now is in the box
  uint32_t frontRow() const noexcept { return frontRow_; }  // the one of rows() that is now's (here(), or seen from the front)
  float eqDepth() const noexcept { return standT_; }  // T at which the EQ stands
  ui::Vec2 place(double hz, double db) const noexcept;  // in the front edge, device px
  // VS.35: where a filter is pulled in from: the end of the front edge's 0 dB, or of its curve where that is higher; device px.
  ui::Vec2 endPlace(EqLines::End e) const noexcept;
  uint64_t frames() const noexcept { return frames_; }

private:
  // awayOf: by then what the flat pane draws over the picture has faded (rules, tools, playhead), and its ruler and axis.
  static constexpr float kOver = 0.07f, kVeil = 0.2f;
  struct Slot {
    int64_t slice = std::numeric_limits<int64_t>::min();
    bool stale = true;
    bool older = false;        // what it looks back to is another one: made again when it is played, or when the song stops
    uint32_t moved = 0;        // what the dynamic bands did there, as a number (Moves::key)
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
  bool readTime();             // now, and the pane goes along with it; true: something of it is seen
  void lay(float dt = 0.0f);   // the box, and where in it now and the EQ stand
  std::array<TickSpan, 2> fresh() const;  // while it plays: where something may still be printed: behind now, and before a loop's end it came from
  void allStale() noexcept;    // every slice is worked out again
  double boxAt(float T) const noexcept { return window_.t0 + 0.5 * (static_cast<double>(T) + 1.0) * (window_.t1 - window_.t0); }
  float depthOf(double tick) const noexcept { return static_cast<float>(2.0 * (tick - window_.t0) / (window_.t1 - window_.t0) - 1.0); }
  double ticksPerSecond(double tick) const;
  bool read(PrintPicture::Look look);  // the picture over the box; true: another one
  bool prepare(ui::TexturePool* images);  // everything the terrain is drawn from; false: nothing to draw
  void slices(int64_t first, int64_t last);
  double each() const noexcept { return column_ * static_cast<double>(per_); }  // ticks a slice
  // The slices whose middles are the nearest to `tick`, before and after it.
  int64_t sliceBefore(double tick) const noexcept { return std::max<int64_t>(0, static_cast<int64_t>(std::floor(tick / each() - 0.5))); }
  int64_t sliceAfter(double tick) const noexcept { return static_cast<int64_t>(std::floor(tick / each() + 0.5)); }
  struct Around;
  bool layRows(Around& out);   // rows_, looks_
  bool draw(const Around& of);  // … into terrain_
  void putUp();                // stand_ and the view
  void readNow(float dt);      // the front edge
  void hear();                 // how far this pass is printed
  PrintPicture::Pass passNow() const, passLast() const;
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
  void layOver(ui::DrawList& dl, const PlotMap& m, std::span<const ui::Vec2> points, const Laid& how);
  struct Reach;
  void stepAlong(const PlotMap& m, std::span<const ui::Vec2> points, float step);  // → rope_: where it goes …
  void lookAlong(const Reach& reach, std::span<Rope> rope, float step, size_t from, size_t to);  // … how high, and is it seen
  void strokeAlong(ui::DrawList& dl, std::span<const Rope> rope, const Laid& how, float scale);
  void paintTool(ui::PaintContext& ctx, float alpha);
  template <class F>
  void eachEdge(const PlotMap& m, F&& f);  // the highlight's: f(points, how)
  void keepEdge(const PlotMap& m);
  void layEdge(ui::DrawList& dl, const PlotMap& m);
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
  double now_ = 0.0, flatTicks_ = 0.0;  // now; how much is shown
  bool playing_ = false, timed_ = false;
  bool here_ = false;                 // now is in the box
  bool comes_ = false;                // comesIn(), until all of it is there
  double edgeAt_ = 0.0;               // the tick where the front edge stands: now's, else the box' near end
  float standT_ = 1.0f, standsBy_ = 0.0f;  // T where the EQ stands; so far from the front edge: a hand holds it, or did
  double loopFrom_ = 0.0, loopTo_ = 0.0;   // the loop, as last read (as long as nothing: none)
  double passFrom_ = 0.0;             // this pass of the song began here: it began to play or was put there, or it is the loop's beginning
  TickSpan before_;                   // … and then what the pass before it played (empty: it did not come from the loop's end),
  int64_t laps_ = 0;                  // … and how often it has gone back in a row
  double heard_ = -1.0;               // … all that has been printed of it ends here; below 0: nobody says so
  double printedTo_ = -1.0;           // while playing nothing new is there after it
  std::vector<EqPlane::Part> sheets_;  // for the plane: what is known of the box, before now and after it
  std::vector<TickSpan> near_;
  ui::DragBox* tilt_;                 // "Tilt": slope()
  FrameMoves moves_;                  // while a point is dragged

  // the terrain
  std::unique_ptr<ui::Terrain> terrain_ = std::make_unique<ui::Terrain>();
  std::array<Slot, ui::kTerrainSlots> slots_;
  bool there_ = false;                // it is drawn
  int64_t per_ = 0;                   // columns a slice
  double column_ = 0.0;               // ticks each
  std::vector<float> batch_, printed_;  // slices on their way to the terrain; their second heights
  std::vector<ui::TerrainRow> rows_;
  std::vector<ui::TerrainRowLook> looks_;
  std::vector<ui::TerrainCurve> curves_;
  uint32_t frontRow_ = 0;
  bool wall_ = false;                 // the front edge is there: now is in the box, or it is seen from the front
  turn::Lens view_;
  turn::Across across_;
  mutable LandEase ease_;             // (what it made is kept)

  EqPlane plane_;                     // VS.25
  std::vector<doc::PaintBand> answers_;  // the dynamic bands in it
  plane::Stand stand_;                // … and where the EQ stands: up there, or in the front wall

  // the tool in hand
  Land land_;
  ui::Mods mods_ = ui::mod::kNone;    // as of the last event
  std::optional<ui::Vec2> hand_;      // where it is, in landMap(); null: beside the land
  Land::Place from_;                  // where its gesture started …
  ui::Vec2 grip_;                     // … and how far from the pointer that is seen (px): on a line it took hold of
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
    double row0 = 0.0, row1 = 0.0, t0 = 0.0, ticks = 0.0;
    bool operator==(const Seen&) const = default;
  };
  // Its edge as it lies on the land. Where it goes is worked out once, for some way beyond the box: a song that plays only moves it. How
  // high it lies there and what hides it is looked up again while the song plays, some of it in every frame; else when anything changed.
  struct Rim {
    bool laid = false, whole = false;  // whole: all of it was looked up since anything changed
    size_t next = 0;                   // which part is next
    turn::Lens view;
    turn::Across across;
    int32_t high = 0;  // of the box, px
    double from = 0.0, t0 = 0.0, ticks = 0.0;  // the box: where it was when the edge was laid, and is for the steps; its length
    uint64_t land = 0;
    Laid how;
    std::vector<Rope> steps;
    std::vector<size_t> ends;  // of its parts, in steps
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
