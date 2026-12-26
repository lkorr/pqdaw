#pragma once

// SS.1: the songs around the open one, in Islands. Past Master the circuit goes on: the folder the song is in, with its other songs as islands,
// the folder round that, up to the songs folder. One goes about there as inside the song: Q and Esc one layer out, a click one layer in, a
// double click all the way, the wheel, the path bar. A click on another song opens it (a tab, as the browser does; this song
// stays in its own as it is, and plays on until the other is there).
//
// SS.3, the way there. It is read while the view flies to its island (ProjectTabs::flyTo), and waited for on it if that takes longer: the island's
// outline fills, under its name stands for how long. Then its tab is shown, its circuit with the song lying just where the island lay and
// the island over it, which fades: paintArrival. Until that
// moment nothing has happened to this song. Another click goes to that song instead; Q, Esc, a hand on the view or being sent elsewhere ends it. One
// that cannot be opened: the view goes back out, its island is red, and the status line and the pointer's info say why.
//
// By hand: a drag puts a song or a folder anywhere on the ground of the folder the view is in. The others make room when it is let go, and only those
// it lies on. Ctrl+Z / Ctrl+Y are the places' own while the view is out here. NO FILE is moved, renamed or changed by any of it.
//
// SS.2, SS.5: a song is seen as what it is: its circuit, as a picture (SongPictures: made by a helper process, kept as files) that is as sharp as it
// is large. So the way out of one song and into another is one zoom. The island has the picture's shape, the name stands in its upper line, and
// goes as one comes close. A song without a picture yet is a plain island with its name in it. A Live Set is paler. The open one is drawn as it is while
// it is large; small, by its picture where that still has its shape.
//
// The parts: SongSpace (pq/views/song_space.h) has the folder and the places, for all tabs; SpaceGeo (space_geo.h) says where each lies in this
// circuit's world, whose measure is the open song; this is what is seen and done of it in one circuit. A song's Master is never drawn here: the
// ground under the blocks does that as ever, and nothing of the song is converted for it.
//
// Cost. In the song: nothing (a comparison a frame the view moves). Out here a paint writes the islands in sight: what is under a few
// pixels as plain rounded boxes, nothing under a pixel; the outlines are made once per change of a folder. Nothing runs by itself; a glide or a
// flight asks for frames until it is over. While the open song is small on the screen only its islands are drawn, not its blocks and cables.
//
// UI thread only.

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "pq/ui/overlay.h"
#include "pq/ui/text_outline.h"
#include "pq/views/leave_card.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/project_tabs.h"
#include "pq/views/song_space.h"
#include "space_geo.h"

namespace pq::views::project_patch {

// Of a level's zoom: from there it is entered, under that left (levels.cpp, "where the view is"); and so much closer than all of what is around it.
inline constexpr double kLevelEnter = 0.95, kLevelLeave = 0.75, kLevelDeeper = 1.1;
// SS.7: of another song's zoom: from there on (not all of it is in view any more) it is gone into, not looked at; and the closest its picture lets one come.
inline constexpr double kInto = 1.05, kSongClosest = 1.5;

class SpaceLayer final : public SongSpace::Listener, public ProjectTabs::Listener {
public:
  using Level = ProjectPatchView::Level;
  using View = circuit::CircuitCanvas::View;
  static constexpr uint32_t kNone = library::SongMap::kNone;

  // Only with ViewContext::songSpace() and projectTabs(): one of the app's circuits (installProjectPatch).
  SpaceLayer(ProjectPatchView& view, SongSpace& space, ProjectTabs& tabs);
  ~SpaceLayer();
  SpaceLayer(const SpaceLayer&) = delete;
  SpaceLayer& operator=(const SpaceLayer&) = delete;

  // ---- the levels beyond the song (levels.cpp asks)
  static bool beyond(const Level& l) noexcept { return l.kind == Level::Kind::Folder || l.kind == Level::Kind::Away; }
  bool present() const;  // there are some
  bool out() const;      // the view is on one of them, or going there
  std::vector<Level> outside() const;             // from the songs folder to the one around the song; empty: not present()
  std::vector<Level> pathTo(const Level& l) const;  // … to one of them; empty: it is not there
  std::vector<Level> levelsIn(const Level& l) const;
  std::string nameOf(const Level& l) const;  // the song's own too
  std::string kindOf(const Level& l) const;
  bool rect(const Level& l, ui::Rect& world);
  // Where view `v` is (`cx`, `cy`: its middle), coming from `was`: the path to a level beyond the song; none: in the song.
  std::optional<std::vector<Level>> read(const View& v, double cx, double cy, std::span<const Level> was);
  double zoomFloor();                      // 0: none of its own
  double zoomCap(ui::Vec2 device) const;   // 0: the same
  // Out past the song when nothing is known of the folder yet: goes there as soon as it was read; asks for a folder when none is chosen.
  bool goOut();
  void look() { space_.look(); }  // the view goes there: is the folder still as it was?
  bool asks() const;  // … it would do either
  bool chosen() const noexcept { return !space_.folder().empty(); }

  // ---- the canvas
  bool alone();  // the open song is so small that its picture does, or its ground
  bool paintOwn(ui::PaintContext& ctx);  // … its picture. false: it has none of its shape
  void paint(ui::PaintContext& ctx);      // under the song
  void paintOver(ui::PaintContext& ctx);  // over it: its name, what is dragged, what the pointer is on
  bool pointer(const ui::PointerEvent& e);  // (out(): it takes all but the wheel, and Alt's and the middle button's pan)
  bool key(const ui::KeyEvent& e);
  ui::Cursor cursor() const;
  ui::InfoText info() const;
  std::vector<ui::MenuItem> menuOf(const Level& l, bool contents);
  // IS.16: how the songs lie in the folder `l` is, or is in: the choices, the one it has now ("": My Places), another shuffle.
  std::vector<ui::MenuItem> arrangeItems(const Level& l);
  std::string arrangedBy(const Level& l) const;
  void shuffle(const Level& l);
  ui::MenuItem folderItem();  // "Songs Folder…"

  // ---- what happens to the view
  void onFrame(double now);
  bool gliding() const noexcept { return glide_.on || arrival_; }
  void settle();          // the view is sent somewhere: everything lies where it was going, and no song is waited for
  void zooming(bool on);  // SS.7: the canvas's zoom moves, or has come to rest: closer to a song than all of it opens it
  void movedByHand();     // the wheel or a pan, before it moves
  void hidden();          // the circuit was closed
  double flightSeconds() const noexcept { return flight_ && flight_->step == Flight::Step::Flying ? flight_->seconds : ProjectPatchView::kFlightSeconds; }
  void rebuilt();         // the song was laid out anew: the folder's ground stands
  void replaced();        // another project in the same tab
  void replacedAndBuilt();  // … and the circuit shows it
  void projectChanged();  // its name, its folder
  void cancel();          // the press in hand is over, and changes nothing

  void songSpaceChanged() override;
  void songOpened() override;
  void songPicturesChanged() override;
  // SS.2: the shape of the canvas the song that comes up here was laid out for in its picture; 0: this canvas's own.
  float laidOutFor() const;
  void projectTabsChanged() override;

  double closeness(uint32_t item) const;  // the zoom, 1: all of that island in view

  // ---- for tests
  const SpaceGeo& geo();
  uint32_t dragged() const noexcept { return mode_ == Mode::Drag ? item_ : kNone; }
  std::optional<Level> levelAt(ui::Vec2 device);
  uint32_t goingTo() const noexcept { return flight_ ? flight_->item : kNone; }
  bool waiting() const noexcept { return flight_ && flight_->step == Flight::Step::There; }
  float ring() const noexcept { return flight_ ? flight_->ring : 0.0f; }
  std::string word() const;  // … said under its name
  float covered() const noexcept { return arrival_ ? arrival_->much : 0.0f; }  // … by the island this song came as
  const std::string* whyNot(uint32_t item) const;  // it did not open the last time
  LeaveCard* card() const noexcept { return card_; }

private:
  enum class Mode : uint8_t { None, Pressed, Pan, Drag };
  // A move of everything to where it lies from now on, with the view: both as they were are kept, and drawn in between. In the world of either the
  // open song has the same place, so it needs no part in it; what stands on the ground of `hold` stands still on the screen.
  struct Glide {
    bool on = false;
    double start = -1.0, seconds = 0.0;
    float at = 1.0f;  // 0 … 1, eased
    std::vector<SpaceRect> rects;
    std::vector<SpaceFrame> frames;
    std::vector<std::shared_ptr<const SpaceGeo::Shape>> shapes;
    uint32_t hold = kNone;
    View from, to;  // in the units of hold's ground
    std::optional<Level> level;  // all of it was in view, and is at the end
  };
  struct Flight {
    enum class Step : uint8_t {
      Asked,   // the app was told: it ends a take first
      Asking,  // this song has changes: what is to become of them (LeaveCard, then perhaps Save As)
      Flying,  // the view is on its way
      There,   // … and waits
    };
    Step step = Step::Asked;
    uint32_t item = kNone;
    uint64_t serial = 0;
    double seconds = 0.0, since = -1.0;  // the flight's; when it came there
    float ring = 0.0f;   // of the outline, 0 … 1: the file's bytes up to kRingRead; from there on it only says that it goes on
    uint32_t waited = 0;  // seconds
    std::weak_ptr<const doc::Project> discard;  // "Don't Save" was said of this: what is changed after that is not meant
    bool into = false;  // SS.7: begun by zooming into it: the view stays where it is. By a click it flies there
  };
  // This song has just come up in the place of its island.
  struct Arrival {
    uint32_t item = kNone;
    ui::Rect at{};  // logical px of the canvas
    double start = -1.0;
    int frames = 0;
    float much = 1.0f;  // of the island
    bool into = false;  // SS.7: the view stays where it is after that
  };
  struct Paint;  // space_paint.cpp

  const library::SongMap& map() const noexcept { return space_.map(); }
  bool refresh();               // geo_ of the map, the song and a drag as they are; false: there is nothing
  uint32_t findOpen() const;    // the open song in the map, if it is there
  uint32_t folderOf(const Level& l) const;  // it, or the one it is in (the open song: its own)
  uint32_t ground() const;      // the folder the view is in (kNone: not out)
  bool contains(uint32_t folder, uint32_t i) const;  // … somewhere in it
  void glideTo(Glide was, uint32_t hold, const View& before, bool all);
  Glide standing();             // all as it lies now, to glide from
  void endGlide(bool there);
  SpaceRect rectNow(uint32_t i) const;
  SpaceFrame frameNow(uint32_t folder) const;
  double px() const;            // device px a logical one
  std::pair<double, double> world(ui::Vec2 device) const;
  void setView(const View& v);

  std::optional<Level> toward(const Level& to) const;  // one layer from where the view is
  void go(const Level& l);
  void open(uint32_t item, bool into = false);
  void ask();
  void answered(LeaveChoice c);
  void depart();
  void wait(double now);
  bool handOver();
  void turnBack(uint32_t item, const std::string& why);
  void dropFlight();
  void closeCard();
  void takeOver();
  void away();
  void stand();  // the arrival's view
  void home();
  void hover(ui::Vec2 pos);
  void unhover();
  void dragTo(ui::Vec2 pos);
  void endDrag(bool drop);
  void chooseFolder(ui::Vec2 at);
  void damage();

  // space_paint.cpp
  float shade();  // how much of it there is to see: nothing in the song, all of it out here
  void paintFolder(Paint& p, uint32_t i);
  void paintSong(Paint& p, uint32_t i, float alpha);
  void paintIsland(Paint& p, uint32_t i, const SpaceRect& r, float alpha);  // … lying at r
  void paintRing(Paint& p);
  void paintArrival(ui::PaintContext& ctx);
  void paintOutline(Paint& p, const SpaceGeo::Shape& s, const SpaceFrame& f, float alpha, bool lit);
  void paintLabel(Paint& p, uint32_t i, const SpaceRect& r, ui::Rgba col);
  // Its name in the upper line of its island: `line`, closed, in device px.
  void paintName(Paint& p, uint32_t i, const ui::Rect& d, std::span<const ui::Vec2> line, float alpha);
  static float nameSize(std::string_view name, float w, float h, float us);  // device px
  void paintPicture(Paint& p, const SongPictures::Shown& pic, const ui::Rect& d, float alpha);
  const SongPictureHead* pictured(uint32_t i) const;  // null: it has no picture, or not one that can be drawn
  void outlineOf(uint32_t i, const ui::Rect& d, bool close, std::vector<ui::Vec2>& to) const;
  void sawPictures();  // after the folders were drawn: what was seen
  void more();         // some are still on their way: another frame
  void paintTag(Paint& p);
  void stroke(Paint& p, std::span<const ui::Vec2> closed, ui::Rgba col, float w);
  float text(Paint& p, std::string_view s, float x, float y, float size, ui::Rgba col, bool middle = false);
  const SongLabel& labelOf(uint32_t i);

  ProjectPatchView& view_;
  SongSpace& space_;
  ProjectTabs& tabs_;

  SpaceGeo geo_;
  uint32_t geoOf_ = 0;       // the map's version it was made of
  bool stale_ = true;
  uint32_t open_ = kNone;
  uint32_t openOf_ = 0;
  bool openAsked_ = false;
  Glide glide_;

  Mode mode_ = Mode::None;
  ui::Vec2 press_{}, last_{};
  uint32_t item_ = kNone, on_ = kNone;  // what is dragged, on whose ground
  std::optional<Level> pressed_, clicked_;
  std::pair<double, double> grab_{};    // the pointer from the island's middle, in its ground's units
  std::vector<library::SongMap::Put> put_;
  bool dragAll_ = false;                // all of the level was in view when the drag began
  std::optional<Level> hover_, tag_;    // where a click goes; what is under the pointer

  std::optional<Flight> flight_;    // to another song
  uint64_t flights_ = 0;
  std::optional<double> handFrom_;  // SS.7: the zoom before the hand's first step of the one that is going on
  LeaveCard* card_ = nullptr;       // SS.4: open (the overlay layer's)
  bool sent_ = false;               // it is being opened
  std::optional<Arrival> arrival_;  // from another song
  std::shared_ptr<const bool> arriving_;  // SongSpace::arriving: that, and the last bit of the way after it
  std::vector<std::pair<uint32_t, std::string>> broken_;  // what did not open, and why: until it is asked for again
  bool wantOut_ = false;      // out, as soon as there is something
  bool fresh_ = false;        // this tab got its project since a Live Set was asked for
  std::weak_ptr<const doc::Project> taken_;  // the project the last hand-over was made with (replacedAndBuilt)

  // the drawing's
  std::vector<SongLabel> labels_;
  uint32_t labelsOf_ = 0;
  std::vector<ui::Vec2> pts_;
  std::vector<SongPictures::Seen> seen_;  // songs drawn in this paint, and how wide
  bool looked_ = false, again_ = false;   // pictures are in use; one of them comes in
  std::vector<float> aspects_;            // SpaceGeo::make
  uint64_t aspectsOf_ = 0;
  float cameFor_ = 0.0f;                  // Going::canvas of the arrival
  std::vector<std::pair<std::string, ui::TextOutline>> large_;  // names drawn as shapes
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace pq::views::project_patch
