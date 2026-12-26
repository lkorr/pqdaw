#pragma once

// IS.7b: how wide the lines of an island (Island::look) lie round what is in it, and the parts one is made of (island_outline.h):
// for the layout, which makes them all (arrange_islands.cpp), and for a drag, which makes those round what is held anew at every
// step (island_live.cpp). Both by the same rules, so that a release changes nothing where nothing has to make room.

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>

#include "pq/views/project_patch/project_patch.h"

namespace pq::views::project_patch {

inline constexpr float kIslandNameRoom = 26.0f;  // from a name in its island to the line around it
inline constexpr float kIslandBack = 24.0f;      // how far a cable that comes back swings out
inline constexpr float kIslandTolerance = 0.12f;  // of the outlines, in world units (the ground thins them out further)

struct IslandShape {
  float distance;
  std::array<float, 3> outer;
  float k;    // smoothing 2.2 k, ease 2.33 k
  float gap;  // more than the rows in it are apart
  float level;
};
constexpr IslandShape shapeOf(Island::Look look) {
  using enum Island::Look;
  switch (look) {
    case Track: return {44.0f, {62.0f, 82.0f, 0.0f}, 30.0f, 200.0f, 24.0f};
    case Instrument:
    case Effects: return {24.0f, {38.0f, 0.0f, 0.0f}, 16.0f, 140.0f, 16.0f};
    case Nested: return {16.0f, {0.0f, 0.0f, 0.0f}, 11.0f, 140.0f, 16.0f};
    case Group: return {44.0f, {64.0f, 86.0f, 0.0f}, 42.0f, 400.0f, 44.0f};
    case Master: return {74.0f, {104.0f, 136.0f, 0.0f}, 64.0f, 900.0f, 44.0f};
  }
  return {};
}
// `g` times as wide (Island::grow).
inline IslandShape grown(IslandShape s, float g) noexcept {
  s.distance *= g, s.k *= g, s.gap *= g, s.level *= g;
  for (float& o : s.outer) o *= g;
  return s;
}
// The ground draws the names in the UI's bold face; about this wide without asking it (the place has room to spare).
inline float islandNameWidth(std::string_view s, float size) noexcept {
  size_t n = 0;
  for (const char c : s) n += (static_cast<uint8_t>(c) & 0xC0) != 0x80 ? 1u : 0u;
  return 0.62f * size * static_cast<float>(n);
}

// Where the row of track `band` begins: the left edge of its node (or Σ), at the height its cable leaves at. What the user has put
// somewhere on the island (doc::PlacePart::Block, Mixer) is measured from there: its top left corner.
inline graph::Point2 rowStart(const ProjectPatch& pp, uint32_t band) noexcept {
  const uint32_t s = band < pp.bands.size() ? pp.bands[band].source : kNone;
  if (s >= pp.nodes.size()) return {0.0f, 0.0f};
  return {pp.nodes[s].x, outPortPoint(pp.nodes[s], 0).y};
}

// How far `held`, all of it alike, goes along one axis (the shorter way) to be `gap` off all of `there`; nothing where none of it
// comes nearer than `near`. `left`: that way too.
inline graph::Point2 wayOff(std::span<const IslandRect> held, std::span<const IslandRect> there, float near, float gap, bool left = true) noexcept {
  graph::Point2 best{0.0f, 0.0f};
  float least = 1e30f;
  for (const graph::Point2 to : {graph::Point2{0.0f, 1.0f}, graph::Point2{0.0f, -1.0f}, graph::Point2{1.0f, 0.0f}, graph::Point2{-1.0f, 0.0f}}) {
    if (to.x < 0.0f && !left) continue;
    float by = 0.0f;
    bool again = true;
    for (size_t guard = 0; again && guard <= held.size() * there.size(); ++guard) {  // (each step takes one of them past one of those)
      again = false;
      for (const IslandRect& h : held)
        for (const IslandRect& s : there) {
          const float x0 = h.x0 + to.x * by, x1 = h.x1 + to.x * by, y0 = h.y0 + to.y * by, y1 = h.y1 + to.y * by;
          if (x0 >= s.x1 + near || s.x0 >= x1 + near || y0 >= s.y1 + near || s.y0 >= y1 + near) continue;
          by += std::ceil(to.x > 0.0f ? s.x1 + gap - x0 : to.x < 0.0f ? x1 + gap - s.x0 : to.y > 0.0f ? s.y1 + gap - y0 : y1 + gap - s.y0);
          again = true;
        }
    }
    if (by < least) least = by, best = {to.x * by, to.y * by};
  }
  return best;
}

// What is in the island being built: its blocks, their cables, the islands inside it. build() empties it again.
struct IslandParts {
  // Whether a cable between two blocks of an island shapes it. (A frame's sockets are on its outline: a cable from one to a block
  // inside does not.)
  static bool holds(const Node& a, const Node& b) noexcept {
    using enum NodeKind;
    const auto off = [](NodeKind k) { return k == Terminal || k == Strip || k == Output || k == AudioIn; };
    return !off(a.kind) && !off(b.kind);
  }

  IslandBuilder outlines;
  std::vector<IslandRect> members;
  std::vector<IslandCable> cables;
  std::vector<const IslandOutline*> inside;

  void addMember(const Node& n, graph::Point2 by = {}) { members.push_back({n.x + by.x, n.y + by.y, n.x + by.x + n.w, n.y + by.y + n.h, 0.0f}); }
  // A cable from s to t, from under a block's bottom `y0` to one at `y1`; `signal`: one that comes back goes round under its two
  // blocks (ortho.h).
  void addCable(graph::Point2 s, graph::Point2 t, float y0, float y1, bool signal) {
    if (signal && t.x < s.x) members.push_back({t.x - kIslandBack, std::min(s.y, t.y), s.x + kIslandBack, std::max(y0, y1) + kIslandBack, 0.0f});
    else cables.push_back({s, t, 0.0f});
  }
  // Island `is`'s name as something to go round, at kIslandNameRoom.
  void addName(const Island& is, const Island& in, graph::Point2 by = {}) {
    if (is.nameSize <= 0.0f) return;
    const float w = 0.5f * islandNameWidth(is.name, is.nameSize), h = 0.5f * is.nameSize, less = in.grow * (shapeOf(in.look).distance - kIslandNameRoom);
    const float cx = is.nameX + by.x + w, hw = std::max(w - less, 1.0f), hh = std::max(h - less, 1.0f);
    members.push_back({cx - hw, is.nameY + by.y - hh, cx + hw, is.nameY + by.y + hh, 0.0f});
  }
  void build(Island& into) { build(into, into.outline); }
  void build(const Island& as, IslandOutline& into) {
    const IslandShape s = grown(shapeOf(as.look), as.grow);
    IslandParams to;
    to.distance = s.distance;
    to.outer = s.outer;
    to.smoothing = 2.2f * s.k;
    to.ease = 2.33f * s.k;
    to.gap = s.gap;
    to.tolerance = kIslandTolerance * as.grow;
    to.level = s.level;
    to.cable = std::min(44.0f * as.grow, s.distance * 1.5f);
    outlines.build(members, cables, inside, to, into);
    members.clear();
    cables.clear();
    inside.clear();
  }

  // What a group track or the master goes round: its own row with the name over it, in one box; and one box round all that is in it
  // (the islands, their names, the ways from them to the Σ), a little less, so that the largest of them show in the line as gentle
  // bends. A calm shape whatever they are like; the box is free anyway (island_arrange.h). What the user has put left of its row,
  // among the islands, is in the second one.
  // IS.16: with Island::corner no two boxes but all of it, and round that without the corners in which there is nothing (cutCorners):
  // the row may stand anywhere, and a block of islands seldom fills its rect.
  //   outlineOf(region)   its outline, or null: it is not there
  //   nameBy(band)        how far that island's name is from where the model has it
  //   wayOf(band)         the points of its way to the Σ
  //   by(node)            how far a block of the row is from where the model has it
  template <class OutlineOf, class NameBy, class WayOf, class By>
  void addAround(const ProjectPatch& pp, uint32_t bi, const OutlineOf& outlineOf, const NameBy& nameBy, const WayOf& wayOf, const By& by) {
    const Island& own = pp.islands[bi];
    if (own.corner > 0.0f) return addAll(pp, bi, outlineOf, nameBy, wayOf, by);
    const Band& b = pp.bands[bi];
    const float distance = own.grow * shapeOf(own.look).distance;
    IslandRect row = kNothing, all = kNothing;
    addName(own, own);
    for (const IslandRect& n : members) add(row, n);
    members.clear();
    const float left = b.source < pp.nodes.size() ? pp.nodes[b.source].x : -1e30f;
    const auto block = [&](uint32_t n) {
      if (n >= pp.nodes.size()) return;
      const Node& nd = pp.nodes[n];
      const graph::Point2 at = by(n);
      add(nd.x + at.x < left ? all : row, {nd.x + at.x, nd.y + at.y, nd.x + at.x + nd.w, nd.y + at.y + nd.h, 0.0f});
    };
    for (const uint32_t n : {b.source, b.tuning, b.groove, b.audioIn, b.mixer}) block(n);
    for (const uint32_t d : b.devices) block(d);
    if (!(row.x1 < row.x0)) members.push_back(row);
    for (uint32_t c = 0; c < pp.bands.size(); ++c) {
      if (c == bi || (c == pp.master ? kNone : pp.bands[c].parent >= 0 ? static_cast<uint32_t>(pp.bands[c].parent) : pp.master) != bi) continue;
      const IslandOutline* o = outlineOf(c);
      if (o == nullptr || o->empty()) continue;
      const IslandRect& r = o->bounds;
      const float less = std::min({0.9f * distance, 0.25f * (r.x1 - r.x0), 0.25f * (r.y1 - r.y0)});
      add(all, {r.x0 + less, r.y0 + less, r.x1 - less, r.y1 - less, 0.0f});
      inside.push_back(o);
      if (pp.islands[c].nameSize > 0.0f) {  // (it stands on its island's line)
        addName(pp.islands[c], own, nameBy(c));
        add(all, members.back());
        members.pop_back();
      }
      for (const graph::Point2 q : wayOf(c)) add(all, {q.x, q.y, q.x, q.y, 0.0f});
    }
    if (!(all.x1 < all.x0)) {
      if (b.source < pp.nodes.size()) {
        const Node& s = pp.nodes[b.source];
        add(all, {s.x, s.y, s.x, s.y + s.h, 0.0f});
      }
      members.push_back(all);
    }
  }

private:
  static constexpr IslandRect kNothing{1e30f, 1e30f, -1e30f, -1e30f, 0.0f};
  static void add(IslandRect& a, const IslandRect& r) noexcept {
    a.x0 = std::min(a.x0, r.x0), a.y0 = std::min(a.y0, r.y0), a.x1 = std::max(a.x1, r.x1), a.y1 = std::max(a.y1, r.y1);
  }

  template <class OutlineOf, class NameBy, class WayOf, class By>
  void addAll(const ProjectPatch& pp, uint32_t bi, const OutlineOf& outlineOf, const NameBy& nameBy, const WayOf& wayOf, const By& by) {
    const Band& b = pp.bands[bi];
    const Island& own = pp.islands[bi];
    const float inset = 1.35f * own.grow * shapeOf(own.look).distance;  // (the islands in it bring lines of their own)
    full_.clear();
    const auto block = [&](uint32_t n) {
      if (n >= pp.nodes.size()) return;
      addMember(pp.nodes[n], by(n));
      full_.push_back(members.back());
    };
    for (const uint32_t n : {b.source, b.tuning, b.groove, b.audioIn, b.mixer}) block(n);
    for (const uint32_t d : b.devices) block(d);
    const auto cable = [&](std::span<const graph::Point2> way, float half) {
      for (size_t k = 0; k + 1 < way.size(); ++k)
        full_.push_back({std::min(way[k].x, way[k + 1].x) - half, std::min(way[k].y, way[k + 1].y) - half, std::max(way[k].x, way[k + 1].x) + half, std::max(way[k].y, way[k + 1].y) + half, 0.0f});
    };
    for (uint32_t c = 0; c < pp.bands.size(); ++c) {
      if (c == bi || (c == pp.master ? kNone : pp.bands[c].parent >= 0 ? static_cast<uint32_t>(pp.bands[c].parent) : pp.master) != bi) continue;
      const IslandOutline* o = outlineOf(c);
      if (o == nullptr || o->empty()) continue;
      const IslandRect& r = o->outerBounds;
      const float x = std::min(inset, 0.3f * (r.x1 - r.x0)), y = std::min(inset, 0.3f * (r.y1 - r.y0));
      full_.push_back({r.x0 + x, r.y0 + y, r.x1 - x, r.y1 - y, 0.0f});
      inside.push_back(o);
      addName(pp.islands[c], own, nameBy(c));
      cable(wayOf(c), 0.0f);
    }
    const graph::Point2 name = b.source < pp.nodes.size() ? by(b.source) : graph::Point2{};  // (it stands over the row)
    addName(own, own, name);
    if (own.nameSize > 0.0f) {
      const float h = 0.38f * own.nameSize, x = own.nameX + name.x, y = own.nameY + name.y;
      full_.push_back({x, y - h, x + islandNameWidth(own.name, own.nameSize), y + h, 0.0f});
    }
    if (full_.empty()) return;
    IslandRect all = kNothing;
    for (const IslandRect& r : full_) add(all, r);
    if (bi == pp.master) {  // (its cable leaves it: no corner is cut out there)
      const size_t from = full_.size();
      cable(wayOf(bi), 30.0f);
      for (size_t k = from; k < full_.size(); ++k) {
        IslandRect& r = full_[k];
        r = {std::clamp(r.x0, all.x0, all.x1), std::clamp(r.y0, all.y0, all.y1), std::clamp(r.x1, all.x0, all.x1), std::clamp(r.y1, all.y0, all.y1), 0.0f};
      }
    }
    cutCorners(all, own.corner * (all.x1 - all.x0) * (all.y1 - all.y0), 0.35f * inset);
  }
  // `all` without the largest empty rect in each corner (`full_` is what there is) that is at least `least` large, `off` less of it.
  void cutCorners(const IslandRect& all, float least, float off) {
    const float w = all.x1 - all.x0, h = all.y1 - all.y0;
    float nx[4] = {}, ny[4] = {};  // corner k: 1 right, 2 bottom
    for (int k = 0; k < 4; ++k) {
      near_.clear();
      for (const IslandRect& r : full_) near_.push_back({(k & 1) != 0 ? all.x1 - r.x1 : r.x0 - all.x0, (k & 2) != 0 ? all.y1 - r.y1 : r.y0 - all.y0});
      std::sort(near_.begin(), near_.end(), [](graph::Point2 a, graph::Point2 b) { return a.x < b.x; });
      float y = 1e30f, best = least;
      for (const graph::Point2 q : near_) {  // (as far as the next one's edge, as deep as those before it leave)
        if (y < 1e29f && q.x * y > best && q.x > 0.1f * w && y > 0.12f * h) best = q.x * y, nx[k] = q.x, ny[k] = y;
        y = std::min(y, q.y);
      }
      nx[k] = std::max(0.0f, nx[k] - off), ny[k] = std::max(0.0f, ny[k] - off);
    }
    const auto less = [&](int a, int b) { (nx[a] * ny[a] < nx[b] * ny[b] ? nx[a] : nx[b]) = 0.0f; };
    for (const auto& [a, b] : {std::pair{0, 1}, std::pair{2, 3}, std::pair{0, 2}, std::pair{1, 3}})  // (both of a side: what is between them would jut out)
      if (nx[a] > 0.0f && nx[b] > 0.0f) less(a, b);
    for (const auto& [a, b] : {std::pair{0, 3}, std::pair{1, 2}})  // (two that reach over each other)
      if (nx[a] + nx[b] > w && ny[a] + ny[b] > h) less(a, b);
    float ys[6] = {0.0f, nx[0] > 0.0f ? ny[0] : 0.0f, nx[1] > 0.0f ? ny[1] : 0.0f, nx[2] > 0.0f ? h - ny[2] : h, nx[3] > 0.0f ? h - ny[3] : h, h};
    std::sort(std::begin(ys), std::end(ys));
    for (int k = 0; k + 1 < 6; ++k) {
      if (ys[k + 1] - ys[k] < 0.5f) continue;
      const float y = 0.5f * (ys[k] + ys[k + 1]);
      const float x0 = std::max(y < ny[0] ? nx[0] : 0.0f, y > h - ny[2] ? nx[2] : 0.0f), x1 = std::max(y < ny[1] ? nx[1] : 0.0f, y > h - ny[3] ? nx[3] : 0.0f);
      if (x0 + x1 < w) members.push_back({all.x0 + x0, all.y0 + ys[k], all.x1 - x1, all.y0 + ys[k + 1], 0.0f});
    }
  }
  std::vector<IslandRect> full_;
  std::vector<graph::Point2> near_;
};

}  // namespace pq::views::project_patch
