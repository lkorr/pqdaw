#pragma once

// SS.1: the songs folder (library::SongMap) round the open song, as geometry: where each song and folder lies in the circuit canvas's own
// world, the outlines round them, what is under a point. No UI state, no drawing (space_layer.h).
//
// THE WORLD IS THE OPEN SONG'S. Its Master stays where the model has it; the folder it lies in is laid round it, at the size that gives the
// Master its place there, and so on outwards. So nothing of the song is converted, whatever the zoom, and the numbers are exact where one
// is. The price: when the song gets another place in its folder it is the folder that moves. held() gives the view that shows the same of it.
//
// A folder's ground has units of its own (SongMap) and is fitted into the folder's box on the ground of the one around it. Its outline goes
// round what lies on it, as a group track's does (IslandBuilder), with its name in a strip over that.
//
// Cost: make() is a few additions a song, and builds the outlines of those folders whose ground has changed (measured: test_space_geo.cpp).
// UI thread.

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "pq/library/song_map.h"
#include "pq/views/project_patch/island_outline.h"

namespace pq::views::project_patch {

struct SpaceRect {
  double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  double w() const noexcept { return x1 - x0; }
  double h() const noexcept { return y1 - y0; }
  double cx() const noexcept { return 0.5 * (x0 + x1); }
  double cy() const noexcept { return 0.5 * (y0 + y1); }
  bool empty() const noexcept { return !(x1 > x0) || !(y1 > y0); }
  bool contains(double x, double y) const noexcept { return x >= x0 && x <= x1 && y >= y0 && y <= y1; }
  friend bool operator==(const SpaceRect&, const SpaceRect&) = default;
};
SpaceRect lerp(const SpaceRect& a, const SpaceRect& b, double t) noexcept;

// A folder's ground in the world: world = o + k * own.
struct SpaceFrame {
  double ox = 0, oy = 0, k = 0;  // k = 0: none
  SpaceRect of(const library::SongBox& b) const noexcept {
    return {ox + k * (b.x - 0.5 * b.w), oy + k * (b.y - 0.5 * b.h), ox + k * (b.x + 0.5 * b.w), oy + k * (b.y + 0.5 * b.h)};
  }
  friend bool operator==(const SpaceFrame&, const SpaceFrame&) = default;
};
SpaceFrame lerp(const SpaceFrame& a, const SpaceFrame& b, double t) noexcept;

// The view (its top left corner, its zoom) that shows of the ground at `is` what (x, y, zoom) shows of it at `was`.
void held(const SpaceFrame& was, const SpaceFrame& is, double& x, double& y, double& zoom) noexcept;

// A song's name inside its island: broken between its words (also at _ and -) into the one, two or three lines that can be the largest in a
// box `w` x `h`; a name that would get too small to read is cut, with "…". `size` is the letters' height, as nameEms counts them.
struct SongLabel {
  std::array<std::string, 3> lines;
  uint32_t count = 0;
  float size = 0.0f;
  bool cut = false;
  static constexpr float kLine = 1.14f;  // from line to line, of `size`
};
SongLabel labelFor(const std::string& name, float w, float h);

class SpaceGeo {
public:
  static constexpr uint32_t kNone = library::SongMap::kNone;

  struct Shape {  // of a folder, in its ground's units
    IslandOutline outline;
    IslandMesh fill;
    library::SongBox all;           // round all of its lines: what is fitted into the folder's box
    float nameX = 0, nameY = 0, nameSize = 0;  // the name: its left end, the middle of its letters, their height
  };

  // From the map as it is. `open`: the song that is open (kNone: it is not in the songs folder: it lies beside it); `song`: its Master.
  // `put`: a drag's places instead of the map's, on `ground`: that folder keeps its fit in the one around it until it is let go.
  // SS.2: `aspects`: by item, how wide a song's picture is to its height (0, or beyond the end: it has none): its island has that shape in its
  // box, as the open song has.
  void make(const library::SongMap& map, uint32_t open, const SpaceRect& song, std::span<const library::SongMap::Put> put = {}, uint32_t ground = kNone,
            std::span<const float> aspects = {});
  void clear();

  bool empty() const noexcept { return root_ == kNone; }
  uint32_t root() const noexcept { return root_; }
  uint32_t open() const noexcept { return open_; }  // the open song's item; kNone: beside the root
  size_t size() const noexcept { return rects_.size(); }

  // An item's island in the world: a song's box, a folder's outline (empty: not shown). The open song's: its Master.
  const SpaceRect& rect(uint32_t i) const noexcept { return rects_[i]; }
  const SpaceFrame& frame(uint32_t folder) const noexcept { return frames_[folder]; }
  const std::shared_ptr<const Shape>& shape(uint32_t folder) const noexcept { return shapes_[folder]; }
  const SpaceRect& song() const noexcept { return song_; }
  SpaceRect all() const noexcept;  // the root's outline, and the open song where that lies beside it

  // The innermost island at a point of the world, the open song's included; kNone: water.
  uint32_t at(const library::SongMap& map, double x, double y) const;

  // The outline of a song: one of a few, by its file; 0 … 1 across its box both ways.
  struct SongShape {
    std::vector<graph::Point2> line;  // closed
    IslandMesh fill;
  };
  static const SongShape& songShape(const library::TagKey& key, bool close = false);  // close: for one that is large on the screen

private:
  std::shared_ptr<const Shape> build(const library::SongMap& map, uint32_t folder, std::span<const library::SongMap::Put> put);
  void inwards(const library::SongMap& map, uint32_t folder, std::span<const float> aspects);
  library::SongBox boxOf(const library::SongMap& map, uint32_t i) const;

  uint32_t root_ = kNone, open_ = kNone;
  SpaceRect song_;
  std::vector<SpaceRect> rects_;
  std::vector<SpaceFrame> frames_;
  std::vector<std::shared_ptr<const Shape>> shapes_;
  std::vector<library::SongBox> fits_;  // by folder: what of its ground is fitted into its box
  std::vector<uint64_t> of_;            // … what its shape was made for
  std::vector<library::SongMap::Put> put_;
  IslandBuilder builder_;
};

}  // namespace pq::views::project_patch
