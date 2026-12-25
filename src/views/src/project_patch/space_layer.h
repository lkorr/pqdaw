#pragma once

// SS.1: the songs around the open one, in Islands. Past Master the circuit goes on: the folder the song is in, with its other songs as islands,
// the folder round that, up to the songs folder. One goes about there as inside the song: Q and Esc one layer out, a click one layer in, a
// double click all the way, the wheel, the path bar. A click on another song opens it (a tab, as the browser does; this song
// stays in its own as it is, and plays on until the other is there).
//
// By hand: a drag puts a song or a folder anywhere on the ground of the folder the view is in. The others make room when it is let go, and only those
// it lies on. Ctrl+Z / Ctrl+Y are the places' own while the view is out here. NO FILE is moved, renamed or changed by any of it.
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
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/project_tabs.h"
#include "pq/views/song_space.h"
#include "space_geo.h"

namespace pq::views::project_patch {

// Of a level's zoom: from there it is entered, under that left (levels.cpp, "where the view is"); and so much closer than all of what is around it.
inline constexpr double kLevelEnter = 0.95, kLevelLeave = 0.75, kLevelDeeper = 1.1;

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
  bool alone();  // of the open song only the ground is worth drawing
  void paint(ui::PaintContext& ctx);      // under the song
  void paintOver(ui::PaintContext& ctx);  // over it: its name, what is dragged, what the pointer is on
  bool pointer(const ui::PointerEvent& e);  // (out(): it takes all but the wheel, and Alt's and the middle button's pan)
  bool key(const ui::KeyEvent& e);
  ui::Cursor cursor() const;
  ui::InfoText info() const;
  std::vector<ui::MenuItem> menuOf(const Level& l, bool contents);
  ui::MenuItem folderItem();  // "Songs Folder…"

  // ---- what happens to the view
  void onFrame(double now);
  bool gliding() const noexcept { return glide_.on; }
  void settle() { endGlide(true); }  // the view is sent somewhere: everything lies where it was going
  void movedByHand();     // the wheel or a pan, before it moves
  void rebuilt();         // the song was laid out anew: the folder's ground stands
  void replaced();        // another project in the same tab
  void replacedAndBuilt();  // … and the circuit shows it
  void projectChanged();  // its name, its folder
  void cancel();          // the press in hand is over, and changes nothing

  void songSpaceChanged() override;
  void songOpened() override;
  void projectTabsChanged() override;

  // ---- for tests
  const SpaceGeo& geo();
  uint32_t dragged() const noexcept { return mode_ == Mode::Drag ? item_ : kNone; }
  std::optional<Level> levelAt(ui::Vec2 device);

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
  struct Paint;  // space_paint.cpp

  const library::SongMap& map() const noexcept { return space_.map(); }
  bool refresh();               // geo_ of the map, the song and a drag as they are; false: there is nothing
  uint32_t findOpen() const;    // the open song in the map, if it is there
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
  void open(uint32_t item);
  void arrived();
  void failed();
  void takeOver();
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
  void paintOutline(Paint& p, const SpaceGeo::Shape& s, const SpaceFrame& f, float alpha, bool lit);
  void paintLabel(Paint& p, uint32_t i, const SpaceRect& r, ui::Rgba col, bool plate);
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

  uint32_t pending_ = kNone;  // a song the view is on its way to
  bool sent_ = false;         // … it was asked for
  bool wantOut_ = false;      // … out, as soon as there is something
  bool fresh_ = false;        // this tab got its project since a Live Set was asked for
  std::weak_ptr<const doc::Project> taken_;  // the project the last hand-over was made with (replacedAndBuilt)

  // the drawing's
  std::vector<SongLabel> labels_;
  uint32_t labelsOf_ = 0;
  std::vector<ui::Vec2> pts_;
  std::vector<std::pair<std::string, ui::TextOutline>> large_;  // names drawn as shapes
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace pq::views::project_patch
