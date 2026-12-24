#pragma once

// VS.25: the EQ as a plane above the land (turn_view.h): the gain of the EQ that is painted on, over frequency and time, a see-through
// sheet that hangs over the sound it acts on.
//
//        ┄┄╭─╮┄┄┄┄┄┄┄┄┄┄╮  ╭┄┄┄   a boost is a hill, a cut a dent, flat at 0 dB; its front edge is the EQ's curve, with its nodes
//          ╎ ╎           ╰─╯
//          ╎             ╎        plumb lines: which place below a hill or a dent belongs to
//      ╱╲__╱╲___╱╲╱╲____╱╲___     the land
//
//   gain       Of one EQ, the one in the front edge (gainOf): RowGain (row_gain.h) for its lines and strokes, also those that are only being
//              painted; BandMotion for what its dynamic bands did.
//   scale      The plane's full depth is 6, 12 or 24 dB: the least that holds all there is in the box, and what the tool in hand does. It
//              follows slowly, and not while a hand is at work: a dent that is painted grows, and what is dragged stays under the pointer.
//              The front edge has the same scale, with its range written beside it.
//              Bands add up, so there is more than 24 dB, and no end to it. What goes beyond the scale is not cut off: it gets closer
//              together the further it goes, in some room of its own over the plane and a little under it (Stand::heightOf). So 40 dB are
//              higher than 30, a peak stays a peak, nothing of it leaves the window, and a curve of 6 dB beside it is as high as ever.
//              Only what bands with a gain do counts, and what stands over 0 dB: a High Pass or a Low Pass goes down into the room under
//              the scale, and the dent beside it is as deep as without it.
//   front      There the curve has the EQ display's axis, ±24 dB. A sum that is higher widens it to ±48 (kFronts), and it is back once
//              nothing has needed that for a while.
//   ribs       The EQ's curve again at every bar, twice a bar while there are few of them, filled down (or up) to 0 dB. Between them the
//              plane is glass, so that what a dynamic band does from beat to beat is not lost.
//   stands     Over the highest peaks. On the way to Flat it settles onto the picture, on the way to Front its front edge becomes the
//              display's curve there, as it is without a plane. Where the EQ does nothing in the whole song, and no tool is in hand, it is away.
//
// UI thread. Costs: only what is another one is worked out and uploaded, a line for each slot of the terrain's ring; nothing while it is off.
// tests/views/test_visualizer_turn.cpp "visualizer turn costs (perf)", "… on the GPU (perf)".

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <vector>

#include "eq_marks.h"
#include "pq/core/time.h"
#include "pq/ui/terrain.h"
#include "turn_land.h"
#include "turn_pose.h"

namespace pq::ui {
struct PaintContext;
}

namespace pq::views::visualizer {

namespace plane {

inline constexpr float kScales[] = {6.0f, 12.0f, 24.0f};    // dB: what full depth can be
inline constexpr float kFronts[] = {24.0f, 48.0f, 96.0f};   // … and half the height from the front
inline constexpr float kHolds = 1.025f;                     // so much more than a scale it still holds

// H of 0 dB and of a dB, how much of it is there (0: none), how high the box has to be for it, and how far from 0 dB the EQ's display goes.
struct Stand {
  float at = 0.0f, perDb = 0.0f, there = 0.0f, top = turn::kHeight, half = turn::kHeight;
  // H: so far from 0 dB a dB is perDb; and all that goes further gets that much room, up and down (> 0). The same as the shader's heightAt.
  float even = turn::kHeight, over = 0.01f, under = 0.01f;
  float heightOf(float db) const noexcept {
    const float way = std::fabs(db) * perDb, more = std::max(way - even, 0.0f), room = db < 0.0f ? under : over;
    return at + std::copysign(std::min(way, even) + room * more / (room + more), db);
  }
  float foot() const noexcept { return at - even - under; }  // nothing is as low
};

// The part of `gain` that is this EQ's, and what is only being painted.
RowGainPtr gainOf(const RowGainPtr& gain, doc::DeviceId eq);

// What its bands without a gain do, the High and Low Passes and the like; null: it has none that does anything.
RowGainPtr cutsOf(const RowGainPtr& gain);

// A place from which a plumb line falls.
struct Plumb {
  uint32_t row = 0, cell = 0;  // line of `db`, part across
  float db = 0.0f;
};
// Where the hills and dents of `db` (lines of `cells` dB each) are at their most: one for each; for those that run on over several of the lines
// `at` (rising), one at each of them. What comes back within `gap` lines is the same one still (a dynamic band's, from beat to beat).
void plumbs(std::span<const float> db, uint32_t cells, std::span<const uint32_t> at, uint32_t gap, std::vector<Plumb>& out);
// Under many strokes the lines are no forest: all of them together have no more light than the kPlumbs strongest would, and what is well below the
// last of those has none. `is`: T and light of each (lay()); `scratch`: room.
inline constexpr size_t kPlumbs = 8;
void thin(std::span<const Plumb> of, std::span<std::array<float, 2>> is, std::vector<float>& scratch);

// How many bars lie from one rib to the next, and how much there is of those halfway. `px`: a bar on the screen; `least`: ribs are never closer.
inline constexpr int64_t kMostApart = 1024;
struct Ribs {
  int64_t bars = 1;  // a power of two, ≤ kMostApart
  float halves = 0.0f;
};
Ribs ribsFor(double barsInBox, float px, float least) noexcept;

// How much deeper it is in this pane: in a low one the ridges are low (turn::standIn), and a dB has to be seen there too.
float deeperIn(const ui::Rect& turned) noexcept;

}  // namespace plane

class EqPlane {
public:
  static constexpr uint32_t kCells = 128;  // across, of what the plumb lines are found in

  // ---- what it shows (true: something else) ----
  bool set(EqMarks::Layer does);  // of one EQ (plane::gainOf), in the ticks of its lanes
  bool setOn(bool on);
  bool on() const noexcept { return on_; }
  void setHand(double db) noexcept { hand_ = static_cast<float>(db); }  // the most the tool in hand does; 0: there is none
  void setFront(float db, bool playing) noexcept;  // how high the front edge's curve is, dB: the display's axis holds it
  void answersChanged() noexcept;  // the dynamic bands are others
  void forget() noexcept;         // the terrain is gone; the next look finds the plane where it belongs, at once
  void rest(ui::Terrain& to);     // … instead of a look while idle(): its texture is given back

  // ---- a frame ----
  // A stretch of the song in the box (land_time.h), all of it known.
  struct Part {
    double from = 0.0, to = 0.0, by = 0.0;  // the box' ticks; the song is at box + by
    int64_t first = 0, last = -1;           // its slices, a slot each …
    int64_t moved = 0;                      // … and how far they are moved in the terrain's ring
    double box(double song) const noexcept { return song - by; }
    uint32_t slot(int64_t slice) const noexcept { return ui::terrainSlotOf(slice + moved); }
    int64_t lines() const noexcept { return std::max<int64_t>(0, last - first + 1); }
  };
  struct Frame {
    double t0 = 0.0, t1 = 0.0, now = 0.0;  // the box, and now, in its ticks
    double each = 1.0;                     // ticks a slice
    std::span<const Part> parts;           // from the back to the front, now between two of them while it plays
    int64_t bars = 1;                      // TerrainRowLook::bar counts so many of them, from a whole number of plane::kMostApart on
    uint64_t motion = 0;                   // BandMotion::stamp …
    double near = 0.0;                     // … and from where on, up to now, it may know something else by another one while it plays
    float edge = 0.0f;                     // the most the EQ does in the front edge, or a band there at its Gain, dB
    bool playing = false;
  };
  // What the dynamic bands do at a tick of the picture: added to `db` (kRows; null: not asked for). Returns a number for it, the same for what
  // looks the same.
  using Moved = std::function<uint32_t(double tick, float* db)>;
  bool idle() const noexcept { return !on_ && rise_.is == 0.0f; }  // nothing is to be done for it
  // Works out what is not known yet and gives it to the terrain; `now`: the front edge's curve, kRows of dB. True: it stands elsewhere now.
  bool read(const Frame& f, const Moved& moved, std::span<const float> now, ui::Terrain& to);
  // Ribs and plumb lines, once `rows` and `view` are those of the frame.
  void lay(const TimeSigMap& sig, std::span<const ui::TerrainRow> rows, std::span<const ui::TerrainRowLook> looks, const turn::Lens& view, const plane::Stand& stand,
           float scale);
  ui::TerrainSheet sheet(const plane::Stand& stand, ui::TextureId heights, float alpha, float scale) const noexcept;
  std::span<const ui::TerrainRow> ribs() const noexcept { return ribs_; }
  void paintPlumbs(ui::PaintContext& ctx, const turn::Lens& view, const turn::Across& across, const Land& land, const plane::Stand& stand, float alpha) const;
  // The range beside the front edge, at T = `t`.
  void paintRange(ui::PaintContext& ctx, const turn::Lens& view, const plane::Stand& stand, float t, float alpha) const;

  // `perDb`: H a dB as the EQ's display has it.
  plane::Stand stand(float away, float front, float perDb, float deeper = 1.0f) const noexcept;
  // The scales and the way up and down go on by `dt` s; `held`: a hand is at work, they stay. True: something moved.
  bool tick(float dt, bool held);
  bool waits() const noexcept { return scale_.is != wanted_ || rise_.is != (there_ ? 1.0f : 0.0f) || axis_.is != wantedAxis_ || room_.is != wantedRoom(); }
  // The display's axis in Front goes to ± so many dB: one of kFronts, on the way between two the wider one.
  double axis() const noexcept { return static_cast<double>(axis_.is <= plane::kFronts[0] ? plane::kFronts[0] : axis_.is <= plane::kFronts[1] ? plane::kFronts[1] : plane::kFronts[2]); }

  // ---- tests ----
  float scale() const noexcept { return scale_.is; }
  float most() const noexcept { return most_; }              // dB, of all there is in the box (plane::cutsOf only over 0 dB)
  std::span<const float> at(int64_t slice, int64_t moved = 0) const noexcept;  // kCells of dB; empty: not there
  const Frame& frame() const noexcept { return of_; }
  std::span<const plane::Plumb> plumbs() const noexcept { return plumbs_; }
  const plane::Ribs& spacing() const noexcept { return spacing_; }

private:
  struct Glide {
    float is = 0.0f, from = 0.0f, to = 0.0f, way = 1.0f;
    void set(float v) noexcept { is = from = to = v, way = 1.0f; }
    bool go(float v, float dt, float seconds) noexcept;  // true: it moved
  };
  // How far it goes up and down, dB.
  struct Reach {
    float up = 0.0f, down = 0.0f;
    float most() const noexcept { return std::max(up, down); }
    void add(const Reach& o) noexcept { up = std::max(up, o.up), down = std::max(down, o.down); }
  };
  struct Lift {
    int64_t slice = std::numeric_limits<int64_t>::min();
    bool stale = true;
    bool flat = false;      // the terrain has zeros there
    uint32_t moved = 0;
    Reach reach;
  };
  Reach needOf(std::span<const float> db, double lane0, double lane1) const noexcept;  // how much of the scale a line of it (kRows) takes
  void lift(const Frame& f, const Moved& moved, ui::Terrain& to);

  EqMarks::Layer does_;
  RowGainPtr cuts_;  // … what of it does not count (plane::cutsOf)
  bool on_ = false, fresh_ = true, freshAxis_ = true;  // (fresh: not seen since it was put away)
  float hand_ = 0.0f;
  std::array<Lift, ui::kTerrainSlots> lifts_;
  uint64_t motion_ = 0, version_ = 0;    // … ; how often something of it was another one
  std::vector<float> batch_, now_, db_;  // a texel a row; … of now; kCells a slot
  Reach reach_;                          // of all there is in the box …
  float most_ = 0.0f, wanted_ = plane::kScales[0], rest_ = 0.0f;  // … and with the nodes; … ; s since a hand was last at work
  bool there_ = false, playing_ = false;
  Glide scale_{plane::kScales[0], plane::kScales[0], plane::kScales[0], 1.0f}, rise_;
  Glide axis_{plane::kFronts[0], plane::kFronts[0], plane::kFronts[0], 1.0f};  // of Front
  Glide room_{0.0f, 0.0f, 0.0f, 1.0f};  // 1: the box is high enough for what goes beyond the scale; the land is smaller for it, so only while there is any
  float wantedRoom() const noexcept { return reach_.up > plane::kHolds * plane::kScales[2] ? 1.0f : 0.0f; }
  float wantedAxis_ = plane::kFronts[0], calm_ = 0.0f;                         // … ; s since the front edge last needed all of it

  plane::Ribs spacing_;
  float linesPerBar_ = 1.0f;  // of TerrainRowLook::bar
  std::vector<ui::TerrainRow> ribs_;
  std::vector<uint32_t> plumbAt_, plumbWas_;
  std::vector<float> plumbDb_;
  std::vector<plane::Plumb> plumbs_;
  std::vector<int64_t> plumbOf_, plumbKey_;  // version_ and the slices they were found in
  std::vector<std::array<float, 2>> plumbIs_;  // … now: T, how strong
  std::vector<float> plumbBy_;
  std::vector<Part> parts_;
  Frame of_;  // (its parts: parts_)
};

}  // namespace pq::views::visualizer
