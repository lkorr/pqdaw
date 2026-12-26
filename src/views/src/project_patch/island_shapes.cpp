// IS.16: see island_shapes.h.

#include "island_shapes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <tuple>
#include <utility>

namespace pq::views::project_patch {
namespace {

using doc::RowSide;
using graph::Point2;

struct Rect {
  float x0, y0, x1, y1;
};

constexpr float kFar = 1.0e30f;
constexpr float kMost = 1.0e7f;

float number(float v) noexcept { return std::fabs(v) < kMost ? v : 0.0f; }
float size(float v) noexcept { return std::max(0.0f, number(v)); }
bool overlap(const Rect& a, const Rect& b) noexcept { return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1; }
void unite(Rect& a, const Rect& b) noexcept {
  a.x0 = std::min(a.x0, b.x0), a.y0 = std::min(a.y0, b.y0), a.x1 = std::max(a.x1, b.x1), a.y1 = std::max(a.y1, b.y1);
}
Rect moved(const Rect& r, float dx, float dy) noexcept { return {r.x0 + dx, r.y0 + dy, r.x1 + dx, r.y1 + dy}; }
Rect wider(const Rect& r, float dx, float dy) noexcept { return {r.x0 - dx, r.y0 - dy, r.x1 + dx, r.y1 + dy}; }
Rect wider(const Rect& r, float d) noexcept { return wider(r, d, d); }
Rect along(Point2 a, Point2 b) noexcept { return {std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)}; }
constexpr Rect kNothing{kFar, kFar, -kFar, -kFar};
bool nothing(const Rect& r) noexcept { return r.x1 < r.x0; }

enum Dir : uint8_t { East, South, West, North };
constexpr int kDx[4] = {1, 0, -1, 0}, kDy[4] = {0, 1, 0, -1};

constexpr float kNear = 7.0f;     // what the user has put somewhere is let stand this near (island_places.cpp roomFor leaves 8)
constexpr int32_t kRank = 4096;   // between two neighbours in the order: what comes in between later has room for its own
constexpr int32_t kStands = 4;    // in the band of a row's home: the others make room for it

// The ways of one island's cables: a grid of lines through its free room, and the tree that grows on it.
class Router {
public:
  // Lines nearer to each other than that are one.
  void begin(float closeX, float closeY) { xs_.clear(), ys_.clear(), rects_.clear(), closeX_ = closeX, closeY_ = closeY; }
  // A line cables may run along; `cost`: of its length (1: down the middle of a gutter); `room`: how far it may be from there without
  // being in a box (it is no other one's then, however near).
  void x(float at, float cost = 1.0f, bool fixed = false, float room = kFar) { xs_.push_back({at, cost, room, fixed}); }
  void y(float at, float cost = 1.0f, bool fixed = false, float room = kFar) { ys_.push_back({at, cost, room, fixed}); }
  void block(const Rect& r) { rects_.push_back(r); }
  // No line outside `r`.
  void within(const Rect& r) {
    std::erase_if(xs_, [&](const Line& l) { return l.at < r.x0 || l.at > r.x1; });
    std::erase_if(ys_, [&](const Line& l) { return l.at < r.y0 || l.at > r.y1; });
  }

  void ready() {
    for (std::vector<Line>* v : {&xs_, &ys_}) {
      std::sort(v->begin(), v->end(), [](const Line& a, const Line& b) { return a.at != b.at ? a.at < b.at : a.fixed != b.fixed ? a.fixed : a.cost < b.cost; });
      v->erase(std::unique(v->begin(), v->end(), [](const Line& a, const Line& b) { return b.at - a.at < 0.01f && (a.fixed || !b.fixed); }), v->end());
      // (Two gutters' middles that are nearly the same are one; a line an island's cable leaves on stays.)
      const float close = v == &xs_ ? closeX_ : closeY_;
      size_t to = 0;
      for (size_t k = 0; k < v->size(); ++k) {
        const Line l = (*v)[k];
        if (to > 0 && !l.fixed && l.at - (*v)[to - 1].at < std::min(close, l.room) && (*v)[to - 1].cost <= l.cost) continue;
        if (to > 0 && !(*v)[to - 1].fixed && l.at - (*v)[to - 1].at < std::min(close, (*v)[to - 1].room) && l.cost <= (*v)[to - 1].cost) --to;
        (*v)[to++] = l;
      }
      v->resize(to);
    }
    nx_ = static_cast<int>(xs_.size()), ny_ = static_cast<int>(ys_.size());
    const size_t n = xs_.size() * ys_.size();
    shut_.assign(n, 0);
    for (const Rect& r : rects_) {
      const int i0 = first(xs_, r.x0), i1 = first(xs_, r.x1), j0 = first(ys_, r.y0), j1 = first(ys_, r.y1);  // (lines strictly inside: i0 … i1 − 1)
      for (int j = j0; j < j1; ++j)
        if (ys_[static_cast<size_t>(j)].at < r.y1)
          for (int i = std::max(0, i0 - 1); i < std::min(i1 + (i1 < nx_ && xs_[static_cast<size_t>(i1)].at < r.x1 ? 1 : 0), nx_); ++i) shut_[at(i, j)] |= 1;  // east of i
      for (int i = i0; i < i1; ++i)
        if (xs_[static_cast<size_t>(i)].at < r.x1)
          for (int j = std::max(0, j0 - 1); j < std::min(j1, ny_); ++j) shut_[at(i, j)] |= 2;  // south of j
    }
    next_.assign(n, -1), rest_.assign(n, 0.0f), taken_.assign(n, 0);
    if (cost_.size() < 4 * n) cost_.resize(4 * n), from_.resize(4 * n), stamp_.resize(4 * n, 0), shut2_.resize(4 * n, 0);
  }
  void clearTree() {
    std::fill(next_.begin(), next_.end(), -1);
    std::fill(rest_.begin(), rest_.end(), 0.0f);
  }
  // An end of ways: the node at (x, y), which are lines. `cost`: what an end there costs.
  bool root(float x, float y, float cost = 0.0f) {
    const int i = lineAt(xs_, x), j = lineAt(ys_, y);
    if (i < 0 || j < 0) return false;
    const size_t n = at(i, j);
    next_[n] = static_cast<int32_t>(n), rest_[n] = cost;
    aim_ = {x, y}, aimed_ = 0.95f;
    return true;
  }
  // Every node on the edge of `in` that is not in a box; each costs what is left from there to `goal`.
  void rootsAround(const Rect& in, Point2 goal) {
    rootsAt(true, in.x0, goal, 0.3f), rootsAt(true, in.x1, goal, 0.0f), rootsAt(false, in.y0, goal, 0.0f), rootsAt(false, in.y1, goal, 0.0f);
  }
  void rootsAt(bool upright, float v, Point2 goal, float more) {
    aimed_ = 0.0f;
    const int k = lineAt(upright ? xs_ : ys_, v);
    if (k < 0) return;
    for (int o = 0; o < (upright ? ny_ : nx_); ++o) {
      const size_t n = upright ? at(k, o) : at(o, k);
      const Point2 q{xs_[n % static_cast<size_t>(nx_)].at, ys_[n / static_cast<size_t>(nx_)].at};
      if (free({q.x, q.y, q.x, q.y})) next_[n] = static_cast<int32_t>(n), rest_[n] = (0.7f + more) * (std::fabs(q.x - goal.x) + std::fabs(q.y - goal.y));
    }
  }
  bool free(const Rect& r) const noexcept {
    return std::none_of(rects_.begin(), rects_.end(), [&](const Rect& o) { return overlap(r, o); });
  }
  bool freeLine(float x0, float y0, float x1, float y1) const noexcept {
    return free({std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1)});
  }

  struct Start {
    Point2 at;
    Dir dir;
    float cost;
  };
  // The cheapest way from one of `starts` into the tree, which it joins. `corners`: where it turns, and its end. Which start; -1: no way.
  int route(std::span<const Start> starts, float bend, std::vector<Point2>& corners) {
    ++run_;
    heap_.clear();
    entry_.clear();
    best_ = kFar, end_ = -1;
    for (size_t s = 0; s < starts.size(); ++s) {
      const Start& a = starts[s];
      const bool level = a.dir == East || a.dir == West;
      const int line = level ? lineAt(ys_, a.at.y) : lineAt(xs_, a.at.x);
      if (line < 0) continue;
      const std::vector<Line>& v = level ? xs_ : ys_;
      const float from = level ? a.at.x : a.at.y;
      int k = first(v, from);
      if (a.dir == West || a.dir == North) k = (k < static_cast<int>(v.size()) && v[static_cast<size_t>(k)].at == from ? k : k - 1);
      else if (k > 0 && v[static_cast<size_t>(k - 1)].at == from) --k;
      if (k < 0 || k >= static_cast<int>(v.size())) continue;
      const float to = v[static_cast<size_t>(k)].at;
      if (level ? !freeLine(from, a.at.y, to, a.at.y) : !freeLine(a.at.x, from, a.at.x, to)) continue;
      const size_t n = level ? at(k, line) : at(line, k);
      entry_.push_back({static_cast<int32_t>(4 * n + a.dir), static_cast<int32_t>(s)});
      reach(4 * n + a.dir, a.cost + std::fabs(to - from), -1, bend);
    }
    while (!heap_.empty()) {
      std::pop_heap(heap_.begin(), heap_.end(), std::greater<>());
      const auto [all, s] = heap_.back();
      heap_.pop_back();
      if (all >= best_) break;
      if (shut2_[s] == run_) continue;
      shut2_[s] = run_;
      const float c = cost_[s];
      const size_t n = s / 4;
      const auto d = static_cast<int>(s % 4);
      const int i = static_cast<int>(n) % nx_, j = static_cast<int>(n) / nx_;
      for (int t = 0; t < 4; ++t) {
        if (t == ((d + 2) & 3)) continue;
        const int a = i + kDx[t], b = j + kDy[t];
        if (a < 0 || b < 0 || a >= nx_ || b >= ny_) continue;
        const size_t m = at(a, b), e = t == East || t == South ? n : m;
        if ((shut_[e] & (t == East || t == West ? 1 : 2)) != 0) continue;
        const bool level = t == East || t == West;
        const float len = level ? std::fabs(xs_[static_cast<size_t>(a)].at - xs_[static_cast<size_t>(i)].at) * ys_[static_cast<size_t>(j)].cost
                                : std::fabs(ys_[static_cast<size_t>(b)].at - ys_[static_cast<size_t>(j)].at) * xs_[static_cast<size_t>(i)].cost;
        reach(4 * m + static_cast<size_t>(t), c + len + (t != d ? bend : 0.0f), static_cast<int32_t>(s), bend);
      }
    }
    if (end_ < 0) return -1;
    // Back to the start; every node on the way is the tree's now.
    path_.clear();
    int32_t s = end_;
    for (; s >= 0; s = from_[static_cast<size_t>(s)]) path_.push_back(s);
    std::reverse(path_.begin(), path_.end());
    int start = -1;
    for (const auto& [state, which] : entry_)
      if (state == path_.front()) start = which;
    corners.clear();
    auto pointOf = [&](size_t n) { return Point2{xs_[n % static_cast<size_t>(nx_)].at, ys_[n / static_cast<size_t>(nx_)].at}; };
    int dir = path_.front() % 4;
    float rest = rest_[static_cast<size_t>(path_.back() / 4)];
    for (size_t k = path_.size(); k-- > 1;) {
      const auto n = static_cast<size_t>(path_[k - 1] / 4), m = static_cast<size_t>(path_[k] / 4);
      const Point2 p = pointOf(n), q = pointOf(m);
      rest += std::fabs(p.x - q.x) + std::fabs(p.y - q.y);
      next_[n] = static_cast<int32_t>(m), rest_[n] = rest;
    }
    for (size_t k = 1; k < path_.size(); ++k)
      if (const int d = path_[k] % 4; d != dir) corners.push_back(pointOf(static_cast<size_t>(path_[k - 1] / 4))), dir = d;
    auto end = static_cast<size_t>(path_.back() / 4);
    own_ = corners.size(), join_ = pointOf(end), joins_ = taken_[end] != 0;
    for (const int32_t q : path_) taken_[static_cast<size_t>(q / 4)] = 1;
    for (size_t n = end;; end = n) {
      const auto m = static_cast<size_t>(next_[n]);
      if (m == n) break;
      const Point2 p = pointOf(n), q = pointOf(m);
      const int d = q.x > p.x ? East : q.x < p.x ? West : q.y > p.y ? South : North;
      if (d != dir) corners.push_back(p), dir = d;
      n = m;
    }
    corners.push_back(pointOf(end));
    return start;
  }
  // Of the last route: how many of its corners are its own, where they end, whether another one's way goes on from there.
  size_t own() const noexcept { return own_; }
  Point2 join() const noexcept { return join_; }
  bool joins() const noexcept { return joins_; }

private:
  struct Line {
    float at, cost, room;
    bool fixed;
  };
  static int first(const std::vector<Line>& v, float at) noexcept {  // the first line right of `at`
    return static_cast<int>(std::upper_bound(v.begin(), v.end(), at, [](float a, const Line& l) { return a < l.at; }) - v.begin());
  }
  static int lineAt(const std::vector<Line>& v, float at) noexcept {
    const int k = first(v, at - 0.02f);
    return k < static_cast<int>(v.size()) && std::fabs(v[static_cast<size_t>(k)].at - at) < 0.02f ? k : -1;
  }
  size_t at(int i, int j) const noexcept { return static_cast<size_t>(j) * static_cast<size_t>(nx_) + static_cast<size_t>(i); }
  void reach(size_t s, float c, int32_t from, float bend) {
    const size_t n = s / 4;
    if (next_[n] >= 0) {  // the tree: here it joins, unless it would run against it
      float more = rest_[n];
      if (static_cast<size_t>(next_[n]) != n) {
        const auto m = static_cast<size_t>(next_[n]);
        const int i = static_cast<int>(n) % nx_, j = static_cast<int>(n) / nx_, a = static_cast<int>(m) % nx_, b = static_cast<int>(m) / nx_;
        const int d = a > i ? East : a < i ? West : b > j ? South : North;
        if (d == ((static_cast<int>(s % 4) + 2) & 3)) return;
        more = kTogether * rest_[n] + (d != static_cast<int>(s % 4) ? 0.6f * bend : 0.0f);
      }
      if (c + more < best_) best_ = c + more, end_ = static_cast<int32_t>(s), mark(s, c, from);
      return;
    }
    if (stamp_[s] == run_ && c >= cost_[s]) return;
    mark(s, c, from);
    const float left = kTogether * (std::fabs(xs_[n % static_cast<size_t>(nx_)].at - aim_.x) + std::fabs(ys_[n / static_cast<size_t>(nx_)].at - aim_.y)) * aimed_;
    heap_.push_back({c + left, s});
    std::push_heap(heap_.begin(), heap_.end(), std::greater<>());
  }
  void mark(size_t s, float c, int32_t from) noexcept { stamp_[s] = run_, cost_[s] = c, from_[s] = from; }

  static constexpr float kTogether = 0.4f;  // the way along with others counts this much of its length
  std::vector<Line> xs_, ys_;
  std::vector<Rect> rects_;
  std::vector<uint8_t> shut_, taken_;
  size_t own_ = 0;
  Point2 join_{};
  bool joins_ = false;
  std::vector<int32_t> next_, from_, path_;
  std::vector<float> rest_, cost_;
  std::vector<uint32_t> stamp_, shut2_;  // reached, done: in which run
  std::vector<std::pair<float, size_t>> heap_;
  std::vector<std::pair<int32_t, int32_t>> entry_;
  uint32_t run_ = 0;
  float closeX_ = 0.0f, closeY_ = 0.0f;
  Point2 aim_{};
  float aimed_ = 0.0f;  // 1: there is one end only, at `aim_`
  int nx_ = 0, ny_ = 0;
  float best_ = kFar;
  int32_t end_ = -1;
};

struct Item {
  uint32_t box = 0;
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // from its origin
  float hx = 0, hy = 0, x = 0, y = 0;    // home, place
  int32_t rank = 0;
  bool line = false;                     // a send that stands in the row's line (its rank's sign)
  bool fresh = true, user = false;
  Rect rect() const noexcept { return {x + x0, y + y0, x + x1, y + y1}; }
  Rect home() const noexcept { return {hx + x0, hy + y0, hx + x1, hy + y1}; }
  float w() const noexcept { return x1 - x0; }
  float h() const noexcept { return y1 - y0; }
};

// The middle of a gutter; `room`: how far a line may be off it.
struct Gutter {
  float at, room;
};

// A way out of an island: where it crosses its box, and the corners on the way there from its mixer (from its origin).
struct Exit {
  Dir dir = East;
  Point2 at{};
  std::vector<Point2> inner;
};

// ---- the floor plan of a block ---------------------------------------------------------------------------------------------
// Its islands in order, cut again and again in two: beside each other or under each other. For every run of them the smallest plan of
// each of kBins proportions is kept, so a plan is found whatever the room around it is like, and there are other good ones (`seed`).

constexpr int kBins = 7;
struct Cut {
  float w = 0.0f, h = 0.0f, cost = kFar;
  uint16_t at = 0;        // the last one of the first part (a leaf: which shape of that island)
  uint8_t a = 0, b = 0;   // the parts' proportions
  bool beside = false;
};
int binOf(float w, float h) noexcept {
  static constexpr float kEdge[kBins - 1] = {0.45f, 0.8f, 1.3f, 2.0f, 3.2f, 5.5f};
  int k = 0;
  while (k < kBins - 1 && w > kEdge[k] * h) ++k;
  return k;
}
uint32_t mix(uint64_t x) noexcept {
  x ^= x >> 30, x *= 0xbf58476d1ce4e5b9ull, x ^= x >> 27, x *= 0x94d049bb133111ebull, x ^= x >> 31;
  return static_cast<uint32_t>(x);
}
float chance(uint64_t x) noexcept { return static_cast<float>(mix(x) & 0xFFFFFF) / 16777216.0f; }

struct Plan {
  uint32_t n = 0;
  std::vector<Cut> cuts;
  Cut& at(uint32_t i, uint32_t j, int bin) noexcept { return cuts[(i * n + j) * kBins + static_cast<uint32_t>(bin)]; }
  const Cut& at(uint32_t i, uint32_t j, int bin) const noexcept { return cuts[(i * n + j) * kBins + static_cast<uint32_t>(bin)]; }
  void begin(uint32_t count) { n = count, cuts.assign(static_cast<size_t>(n) * n * kBins, {}); }
  void leaf(uint32_t i, uint32_t shape, float w, float h) {
    Cut& c = at(i, i, binOf(w, h));
    if (w * h < c.cost) c = {w, h, w * h, static_cast<uint16_t>(shape), 0, 0, false};
  }
  void grow(float gap, float gutter, uint64_t seed, float play) {
    for (uint32_t len = 2; len <= n; ++len)
      for (uint32_t i = 0; i + len <= n; ++i) {
        const uint32_t j = i + len - 1;
        least_ = kFar;
        for (uint32_t m = i; m < j; ++m) {
          const float under = play > 0.0f ? 1.0f + play * chance(seed ^ (uint64_t{i} << 40 | uint64_t{j} << 20 | m)) : 1.0f;
          const float beside = play > 0.0f ? 1.0f + play * chance(~seed ^ (uint64_t{i} << 40 | uint64_t{j} << 20 | m)) : 1.0f;
          for (int a = 0; a < kBins; ++a) {
            const Cut& p = at(i, m, a);
            if (p.cost >= kFar) continue;
            for (int b = 0; b < kBins; ++b) {
              const Cut& q = at(m + 1, j, b);
              if (q.cost >= kFar) continue;
              // (What stands under each other is as wide, beside each other as high as it can be: the rest is empty.)
              put(i, j, {std::max(p.w, q.w), p.h + q.h + gap, under, static_cast<uint16_t>(m), static_cast<uint8_t>(a), static_cast<uint8_t>(b), false});
              put(i, j, {p.w + q.w + gutter, std::max(p.h, q.h), beside, static_cast<uint16_t>(m), static_cast<uint8_t>(a), static_cast<uint8_t>(b), true});
            }
          }
        }
        for (int b = 0; b < kBins; ++b)
          if (at(i, j, b).cost > kPoor * least_ && len < n) at(i, j, b).cost = kFar;
      }
  }

private:
  float least_ = kFar;
  static constexpr float kPoor = 1.5f;  // a plan so much larger than the best one of the same islands is not looked at again
  void put(uint32_t i, uint32_t j, Cut c) noexcept {
    c.cost *= c.w * c.h;
    if (c.cost > kPoor * least_ && i + n > j + 1) return;
    least_ = std::min(least_, c.cost);
    if (Cut& o = at(i, j, binOf(c.w, c.h)); c.cost < o.cost) o = c;
  }
};

class Shaper {
public:
  // `seed`: 0: the fullest plans; else others nearly as good.
  Shaper(std::span<const ShapeBox> boxes, const ShapeParams& p, uint64_t seed, ShapeArrangement& out, std::span<const ShapeSend> sends, std::span<const IslandLoose> loose)
      : boxes_(boxes), sends_(sends), loose_(loose), p_(p), seed_(seed), out_(out), root_(static_cast<uint32_t>(boxes.size())) {
    p_.aspect = std::isfinite(p.aspect) && p.aspect > 0.0f ? std::clamp(p.aspect, 0.1f, 10.0f) : 1.6f;
  }

  void run() {
    const auto n = static_cast<uint32_t>(boxes_.size());
    out_.places.assign(n, {});
    out_.sends.assign(sends_.size(), {0, 0}), out_.seen.assign(sends_.size(), {0, 0}), out_.loose.assign(loose_.size(), 0.0f);
    out_.points.clear(), out_.homes.clear(), out_.sendPoints.clear();
    out_.lost = out_.lostSends = 0;
    for (uint32_t i = 0; i < n && root_ == n; ++i)
      if (boxes_[i].box.kind == IslandKind::Master) root_ = i;
    if (root_ == n) return;  // (a project has one)
    first_.assign(n, kNoIsland), next_.assign(n, kNoIsland), up_.assign(n, kNoIsland), done_.assign(n, 0);
    for (uint32_t i = n; i-- > 0;) {
      if (i == root_) continue;
      const uint32_t up = boxes_[i].box.parent < i ? boxes_[i].box.parent : root_;
      up_[i] = up, next_[i] = first_[up], first_[up] = i;
    }
    exits_.assign(n, {}), held_.assign(n, {}), pending_.assign(n, {}), parts_.assign(sends_.size(), {});
    // The shapes each island can have, from the innermost out; from the outermost in which one it gets; then where all of it lies.
    for (uint32_t i = n; i-- > 0;)
      if (i != root_) shapes(i);
    shapes(root_);
    choose(root_);
    lay(root_);
    origin_.assign(n, {0.0f, 0.0f});
    for (uint32_t i = 0; i < n; ++i)
      if (i != root_) origin_[i] = {origin_[up_[i]].x + out_.places[i].x, origin_[up_[i]].y + out_.places[i].y};
    // The sends' cables, when it is known where each goes to: from the innermost out.
    if (sends_.empty()) return;
    for (uint32_t i = n; i-- > 0;)
      if (i != root_) sendsOf(i);
    sendsOf(root_);
    joinSends();
  }

private:
  struct Strip {  // a row with its name over it, from its Σ's input
    Rect chain = kNothing, name = kNothing, all = kNothing;  // `all`: with the rim
  };
  enum class Form : uint8_t {
    Foot,    // the row under the block
    Head,    // over it
    Street,  // through the middle: half of the block above, half below
    Corner,  // right, as the last one in the block
    Beside,  // right, halfway up: some of the islands over it, some under it
  };
  struct Shape {
    float w = 0.0f, h = 0.0f;
    float good = 1.0f;                // how much worse it is than its size (>= 1)
    Form form = Form::Foot;
    uint16_t from = 0, under = 0;     // Street: the first under it; Beside: the first in the column of the row, the first under it
    int8_t a = -1, b = -1, c = -1;    // the proportions of the block (of its half over the street, under it; left of the column, in it over the row, under it)
  };
  struct Held {  // of an island that holds others
    std::vector<uint32_t> kids, users;  // those that are arranged, in this order, sends last; those the user has put somewhere
    uint32_t tracks = 0;                // … how many are no sends
    Plan plan;                          // (right: the row is the last of it)
    std::vector<Shape> shapes;
    std::vector<uint8_t> which;         // by kid: its shape
    uint32_t picked = 0;
    bool kept = false;                  // from homes
    // Where all of it came to lie, for the sends.
    std::vector<Item> items;
    std::vector<Rect> loose;
    std::vector<Gutter> upright, level;
    Strip strip;
    Point2 sum{};
  };

  void scale(uint32_t self) noexcept {
    const IslandBox& b = boxes_[self].box;
    const float room = std::max(1.0f, number(b.room));
    pad_ = b.pad > 0.0f ? size(b.pad) : p_.pad, gutter_ = p_.gutter * room, gap_ = (self == root_ ? p_.topGap : p_.gap) * room;
    lane_ = 0.8f * gutter_, aside_ = 3.0f * std::min(20.0f * room, 0.13f * gutter_);
  }
  // How large the window shows it (less is larger), the smaller of two that are the same there.
  float seen(float w, float h) const noexcept { return std::max(w / p_.aspect, h) + 0.12f * std::min(w / p_.aspect, h); }

  // ---- shapes ------------------------------------------------------------------------------------------------------------

  void trackBox(uint32_t self) {
    const ShapeBox& sb = boxes_[self];
    const IslandBox& b = sb.box;
    ShapePlace& at = out_.places[self];
    const float up = std::round(pad_ + number(b.inY)), left = std::max(0.0f, number(b.over));
    at.x0 = -left, at.y0 = -up;
    at.rowX = at.sumX = pad_ - left, at.rowY = pad_ - up, at.sumY = at.rowY + number(b.inY);
    at.x1 = at.rowX + size(b.w) + pad_, at.y1 = at.rowY + size(b.h) + pad_;
    at.outX = at.rowX + number(b.outX), at.outY = at.rowY + number(b.outY);
    exits_[self].assign(1, {East, {at.x1, at.outY}, {}});
    for (uint32_t k = 0; k < sends_.size(); ++k)
      if (sends_[k].from == self && sends_[k].to < boxes_.size() && sends_[k].to != self) pending_[self].push_back({k, {at.x1, at.outY + sends_[k].fromY}, East});
    done_[self] = 1;
  }

  static bool holdsIn(const IslandHome& h, uint32_t in) noexcept { return h.by != HomeBy::None && h.parent == in && std::fabs(h.x) < kMost && std::fabs(h.y) < kMost; }
  bool homeOf(uint32_t c, IslandHome& h) const noexcept {
    h = boxes_[c].box.home;
    return holdsIn(h, boxes_[up_[c]].box.id);
  }
  bool holds(uint32_t self) const noexcept { return boxes_[self].box.kind == IslandKind::Group || boxes_[self].box.kind == IslandKind::Master; }
  bool isSend(uint32_t c) const noexcept { return boxes_[c].box.kind == IslandKind::Return; }

  void shapes(uint32_t self) {
    scale(self);
    if (first_[self] == kNoIsland && !holds(self)) return trackBox(self);
    Held& h = held_[self];
    uint32_t homes = 0;
    for (uint32_t c = first_[self]; c != kNoIsland; c = next_[c]) {
      IslandHome home;
      const bool has = homeOf(c, home);
      if (has && home.by == HomeBy::User) h.users.push_back(c);
      else h.kids.push_back(c), homes += has, h.tracks += !isSend(c);
    }
    std::stable_sort(h.kids.begin(), h.kids.end(), [&](uint32_t a, uint32_t b) {
      return std::tuple(isSend(a), isSend(a) ? a : boxes_[a].order) < std::tuple(isSend(b), isSend(b) ? b : boxes_[b].order);
    });
    const auto n = static_cast<uint32_t>(h.kids.size()), nt = h.tracks;
    // (With more that is new than what has a home, all of it is arranged.)
    h.kept = n == 0 || (homes > 0 && n <= 2 * homes + h.users.size());
    if (h.kept) {  // it lies as it lay: how large it is, is known
      choose(self);
      lay(self);
      h.shapes.push_back({out_.places[self].x1 - out_.places[self].x0, out_.places[self].y1 - out_.places[self].y0});
      return;
    }
    // A shuffle may go through them backwards and from another one on: who stands beside whom stays.
    const uint64_t seed = seed_ * 0x9E3779B97F4A7C15ull ^ boxes_[self].box.id;
    if (p_.turns && p_.shuffle != 0 && seed_ != 0 && nt > 1) {
      const uint32_t r = mix(seed_ * 0x2545F4914F6CDD1Dull ^ boxes_[self].box.id);
      const auto end = h.kids.begin() + nt;
      if ((r & 1u) != 0) std::reverse(h.kids.begin(), end);
      if ((r & 2u) != 0) std::rotate(h.kids.begin(), h.kids.begin() + static_cast<std::ptrdiff_t>((r >> 2) % nt), end);
    }
    h.which.assign(n, 0);
    const RowSide side = boxes_[self].side;
    const bool right = side == RowSide::Right;
    const float play = seed_ != 0 ? kPlay : 0.0f;
    const Rect s = strip(self).all;
    const float sw = s.x1 - s.x0, sh = s.y1 - s.y0, more = 2.0f * pad_, way = kSide * gutter_;  // `way`: down beside the block
    const uint32_t planned = right ? n : nt;
    h.plan.begin(planned + right);
    for (uint32_t i = 0; i < planned; ++i) {
      const uint32_t c = h.kids[i];
      if (held_[c].shapes.empty()) h.plan.leaf(i, 0, out_.places[c].x1 - out_.places[c].x0, out_.places[c].y1 - out_.places[c].y0);
      else
        for (uint32_t k = 0; k < held_[c].shapes.size(); ++k) h.plan.leaf(i, k, held_[c].shapes[k].w, held_[c].shapes[k].h);
    }
    if (right) h.plan.leaf(n, 0, sw, sh);
    h.plan.grow(gap_, gutter_, seed, play);
    // One of each form and proportion: the best.
    auto add = [&](Shape t, uint64_t noise) {  // (how good the best one is now)
      t.w += more, t.h += more;
      if (play > 0.0f) t.good *= 1.0f + play * chance(seed ^ noise);
      const float all = t.w * t.h * t.good;
      for (Shape& o : h.shapes)
        if (o.form == t.form && binOf(o.w, o.h) == binOf(t.w, t.h)) {
          const float least = o.w * o.h * o.good;
          if (all >= least) return least;
          o = t;
          return all;
        }
      h.shapes.push_back(t);
      return all;
    };
    if (right) {
      for (int a = 0; a < kBins; ++a)
        if (const Cut& c = h.plan.at(0, n, a); c.cost < kFar) add({c.w + way, c.h, kCorner, Form::Corner, 0, 0, static_cast<int8_t>(a)}, 0);
      besides(h, n, sw, sh, more, add);
      if (h.shapes.empty()) add({0.0f, 0.0f, 1.0f, Form::Beside, static_cast<uint16_t>(n), static_cast<uint16_t>(n)}, 0);
      return;
    }
    const Rect l = lineOf(self);
    const float lw = l.x1 - l.x0, lh = l.y1 - l.y0;
    if (nt == 0) return (void)add({lw, lh, 1.0f, side == RowSide::Top ? Form::Head : Form::Foot}, 0);
    for (int a = 0; a < kBins; ++a) {
      const Cut& c = h.plan.at(0, nt - 1, a);
      if (side != RowSide::Middle) {
        if (c.cost < kFar) add({std::max(c.w + way, lw), c.h + lane_ + lh, 1.0f, side == RowSide::Top ? Form::Head : Form::Foot, 0, 0, static_cast<int8_t>(a)}, 0);
        continue;
      }
      for (uint32_t cut = 1; cut < std::max(2u, nt); ++cut)
        for (int b = 0; b < kBins; ++b) {
          const Cut& u = h.plan.at(0, cut - 1, a);
          if (u.cost >= kFar || (nt > 1 && h.plan.at(cut, nt - 1, b).cost >= kFar) || (nt == 1 && b > 0)) continue;
          const Cut d = nt > 1 ? h.plan.at(cut, nt - 1, b) : Cut{0.0f, 0.0f, 0.0f};
          // (Halves alike in width, and none much higher than the other.)
          const float uneven = 1.0f + 0.15f * std::fabs(u.w - d.w) / std::max(u.w, d.w) + 0.06f * std::fabs(u.h - d.h) / std::max(u.h, d.h);
          add({std::max(std::max(u.w, d.w) + way, lw), u.h + d.h + (nt > 1 ? 2.0f : 1.0f) * lane_ + lh, uneven, Form::Street, 0, static_cast<uint16_t>(cut), static_cast<int8_t>(a), static_cast<int8_t>(b)},
              cut * 977u + static_cast<uint32_t>(a * 8 + b));
        }
    }
  }
  // The row right, halfway up: those left of its column, over it, under it. What is empty in the column, and the row off the middle,
  // count against it: it should look full.
  template <class Add>
  void besides(const Held& h, uint32_t n, float sw, float sh, float more, const Add& add) const {
    std::array<float, kBins> least;  // the best one so far: nearly all of them are none (add's noise only makes them worse)
    least.fill(kFar);
    const auto cut = [&](uint32_t from, uint32_t to, int bin) -> Cut {
      if (from == to) return bin == 0 ? Cut{0.0f, 0.0f, 0.0f} : Cut{};
      return h.plan.at(from, to - 1, bin);
    };
    for (uint32_t i = 1; i <= n; ++i)
      for (int a = 0; a < kBins; ++a) {
        const Cut l = cut(0, i, a);
        if (l.cost >= kFar) continue;
        for (uint32_t m = i; m <= n; ++m)
          for (int b = 0; b < kBins; ++b) {
            const Cut u = cut(i, m, b);
            if (u.cost >= kFar) continue;
            for (int c = 0; c < kBins; ++c) {
              const Cut d = cut(m, n, c);
              if (d.cost >= kFar) continue;
              const float over = m > i ? u.h + lane_ : 0.0f, under = n > m ? d.h + lane_ : 0.0f, column = over + sh + under, wide = std::max({u.w, d.w, sw}), high = std::max(l.h, column);
              const float off = std::fabs(over + 0.5f * (high - over - under) - 0.5f * high) / high;
              const float empty = (wide * (high - column) + (m > i ? (wide - u.w) * u.h : 0.0f) + (n > m ? (wide - d.w) * d.h : 0.0f) + l.w * (high - l.h)) / ((l.w + wide) * high);
              const float w = l.w + gutter_ + wide, good = 1.0f + 0.5f * empty + 0.3f * off;
              float& best = least[static_cast<size_t>(binOf(w + more, high + more))];
              if ((w + more) * (high + more) * good >= best) continue;
              best = add({w, high, good, Form::Beside, static_cast<uint16_t>(i), static_cast<uint16_t>(m), static_cast<int8_t>(a), static_cast<int8_t>(b), static_cast<int8_t>(c)},
                         i * 7919u + m * 977u + static_cast<uint32_t>(a * 64 + b * 8 + c));
            }
          }
      }
  }

  // Which shape it gets, and those in it.
  void choose(uint32_t self) {
    Held& h = held_[self];
    if (done_[self] != 0 || !holds(self)) return;
    const auto n = static_cast<uint32_t>(h.kids.size()), nt = h.tracks;
    if (h.kept) {
      for (const uint32_t c : h.kids) held_[c].picked = best(c), choose(c);
    } else {
      if (self == root_) h.picked = best(self);
      const Shape s = h.shapes[h.picked];
      for (uint32_t i = 0; i < n; ++i) held_[h.kids[i]].picked = best(h.kids[i]);
      const auto take = [&](uint32_t from, uint32_t to, int bin) {
        if (from < to && bin >= 0) pick(h, from, to - 1, bin);
      };
      if (s.form == Form::Corner) take(0, n + 1, s.a);
      else if (s.form == Form::Beside) take(0, s.from, s.a), take(s.from, s.under, s.b), take(s.under, n, s.c);
      else if (s.form == Form::Street) take(0, s.under, s.a), take(s.under, nt, s.b);
      else take(0, nt, s.a);
      for (const uint32_t c : h.kids) choose(c);
    }
    for (const uint32_t c : h.users) held_[c].picked = best(c), choose(c);
  }
  uint32_t best(uint32_t self) const noexcept {  // what the window shows largest
    const Held& h = held_[self];
    uint32_t k = 0;
    float least = kFar;
    for (uint32_t i = 0; i < h.shapes.size(); ++i)
      if (const float score = seen(h.shapes[i].w, h.shapes[i].h) * h.shapes[i].good; score < least) least = score, k = i;
    return k;
  }
  void pick(Held& h, uint32_t i, uint32_t j, int bin) {
    const Cut& c = h.plan.at(i, j, bin);
    if (i == j) {
      if (i < h.kids.size() && !held_[h.kids[i]].shapes.empty()) held_[h.kids[i]].picked = c.at;
      return;
    }
    pick(h, i, c.at, c.a), pick(h, c.at + 1u, j, c.b);
  }

  // ---- places --------------------------------------------------------------------------------------------------------------

  void lay(uint32_t self) {  // it, after all in it
    for (uint32_t c = first_[self]; c != kNoIsland; c = next_[c])
      if (done_[c] == 0) lay(c);
    if (done_[self] == 0) island(self);
    done_[self] = 1;
  }

  void island(uint32_t self) {
    scale(self);
    Held& h = held_[self];
    const ShapeBox& sb = boxes_[self];
    items_.clear(), upright_.clear(), level_.clear();
    for (const std::vector<uint32_t>* v : {&h.kids, &h.users})
      for (const uint32_t c : *v) {
        const ShapePlace& q = out_.places[c];
        Item& i = items_.emplace_back();
        i.box = c, i.x0 = q.x0, i.y0 = q.y0, i.x1 = q.x1, i.y1 = q.y1;
        if (v == &h.kids) continue;
        i.user = true, i.fresh = false, i.hx = sb.box.id != 0 ? boxes_[c].box.home.x : 0.0f, i.hy = boxes_[c].box.home.y;
      }
    count_ = static_cast<uint32_t>(h.kids.size());
    strip_ = strip(self);
    // Where the row stands: where the user has put it; its home on the side the user wants it on; a new one there.
    fixed_ = sb.box.row.by == HomeBy::User && holdsIn(sb.box.row, sb.box.id);
    bool known = holdsIn(sb.box.row, sb.box.id) && doc::sideOfRow(sb.box.row.band) == sb.side;
    fixed_ = fixed_ && known;
    if (!h.kept) arrange(self, h), known = true;
    if (h.kept) takeHomes(h);
    if (h.kept && !known) findRow(self, sb.side);
    if (fixed_ || (h.kept && known)) row_ = sb.box.row;
    stands_ = fixed_ || (row_.band & kStands) != 0;
    if (h.kept) newHomes(self, h);
    stand(self);
    fitLoose(self);
    const IslandBox& b = sb.box;
    mixer_ = {number(b.outX), number(b.outY) - number(b.inY)};
    for (size_t k = 0; k < loose_.size() && mixer_.x < 0.0f; ++k)  // (put left of the row: it is one of those)
      if (loose_[k].box == self && loose_[k].x0 < mixer_.x + 1.0f && loose_[k].x1 > mixer_.x - 1.0f && loose_[k].y0 < mixer_.y && loose_[k].y1 > mixer_.y) {
        mixer_.y += out_.loose[k];
        break;
      }
    blocks_.clear();
    for (const Item& i : items_) blocks_.push_back(i.rect());
    blocks_.push_back(moved(strip_.all, sum_.x, sum_.y));
    gutters(0, blocks_.size());
    findOut(self);
    cables();
    finish(self);
    if (sends_.empty()) return;
    h.items = items_, h.loose = looseAt_, h.upright = upright_, h.level = level_, h.strip = strip_, h.sum = sum_;
  }

  Strip strip(uint32_t self) const {
    const ShapeBox& sb = boxes_[self];
    const IslandBox& b = sb.box;
    Strip s;
    s.chain = {0.0f, -number(b.inY), size(b.w), size(b.h) - number(b.inY)};
    s.all = wider(s.chain, sb.rim);
    if (sb.nameH <= 0.0f) return s;
    const float x = 0.5f * p_.sum + 0.75f * sb.nameH, y = s.chain.y0 - sb.nameGap;
    s.name = {x, y - sb.nameH, x + sb.nameW, y};
    unite(s.all, wider(s.name, 0.35f * sb.rim));
    return s;
  }
  // The row's line where it is under, over or between the others: its sends before the Σ, their mixers under each other, in columns no
  // higher than the row. From the Σ's input; `items`: puts them there.
  Rect lineOf(uint32_t self, bool items = false) {
    const Held& h = held_[self];
    Rect all = strip(self).all;
    const std::span<const uint32_t> rs(h.kids.data() + h.tracks, h.kids.size() - h.tracks);
    auto hOf = [&](size_t k) { return out_.places[rs[k]].y1 - out_.places[rs[k]].y0; };
    auto wOf = [&](size_t k) { return out_.places[rs[k]].x1 - out_.places[rs[k]].x0; };
    float tall = size(boxes_[self].box.h);
    for (size_t k = 0; k < rs.size(); ++k) tall = std::max(tall, hOf(k));
    const float room = 0.5f * gap_;
    float x = -lane_;
    for (size_t e = rs.size(); e > 0;) {  // (from the Σ to the left)
      size_t a = e;
      float high = 0.0f, wide = 0.0f;
      for (; a > 0 && (a == e || high + room + hOf(a - 1) <= tall + 1.0f); --a) high += (a < e ? room : 0.0f) + hOf(a - 1), wide = std::max(wide, wOf(a - 1));
      // Level with the Σ: the output nearest to the middle of its column.
      float off = kFar, y = 0.0f;
      for (size_t k = a; k < e; ++k) {
        const ShapePlace& q = out_.places[rs[k]];
        if (const float o = y - q.y0 + q.outY; std::fabs(o - 0.5f * high) < std::fabs(off - 0.5f * high)) off = o;
        y += hOf(k) + room;
      }
      y = -off;
      for (size_t k = a; k < e; ++k) {
        const ShapePlace& q = out_.places[rs[k]];
        const float px = std::round(x - q.x1), py = std::round(y - q.y0);
        if (items) items_[h.tracks + k].hx = px, items_[h.tracks + k].hy = py, items_[h.tracks + k].line = true;
        unite(all, {px + q.x0, py + q.y0, px + q.x1, py + q.y1});
        y += hOf(k) + room;
      }
      x -= wide + lane_;
      e = a;
    }
    return all;
  }

  // Sizes with what is really there, and places. `low`: things beside each other stand on one line at the bottom.
  Point2 measure(const Plan& p, uint32_t i, uint32_t j, int bin) const {
    if (i == j) return i < count_ ? Point2{items_[i].w(), items_[i].h()} : Point2{strip_.all.x1 - strip_.all.x0, strip_.all.y1 - strip_.all.y0};
    const Cut& c = p.at(i, j, bin);
    const Point2 a = measure(p, i, c.at, c.a), b = measure(p, c.at + 1u, j, c.b);
    return c.beside ? Point2{a.x + b.x + gutter_, std::max(a.y, b.y)} : Point2{std::max(a.x, b.x), a.y + b.y + gap_};
  }
  void put(const Plan& p, uint32_t i, uint32_t j, int bin, float x, float y, bool low, float right) {
    if (i == j) {
      if (i < count_) items_[i].hx = std::round(x - items_[i].x0), items_[i].hy = std::round(y - items_[i].y0);
      else sum_ = {(right > -kFar ? std::max(x, right - (strip_.all.x1 - strip_.all.x0)) : x) - strip_.all.x0, y - strip_.all.y0};
      return;
    }
    const Cut& c = p.at(i, j, bin);
    const Point2 a = measure(p, i, c.at, c.a), b = measure(p, c.at + 1u, j, c.b);
    if (c.beside) {
      const float high = std::max(a.y, b.y);
      put(p, i, c.at, c.a, x, low ? y + high - a.y : y, low, x + a.x);
      put(p, c.at + 1u, j, c.b, x + a.x + gutter_, low || j == count_ ? y + high - b.y : y, low, right);  // (what the row is in: down in the corner)
    } else {
      put(p, i, c.at, c.a, x, y, low, right), put(p, c.at + 1u, j, c.b, x, y + a.y + gap_, low, right);
    }
  }

  // Homes for all of it, by the plan. (It begins at 0, 0 in every form: what the user has put top left is top left after a shuffle too.)
  void arrange(uint32_t self, Held& h) {
    const Shape s = h.shapes[h.picked];
    const auto n = static_cast<uint32_t>(h.kids.size()), nt = h.tracks;
    const auto sized = [&](uint32_t from, uint32_t to, int bin) { return from < to ? measure(h.plan, from, to - 1, bin) : Point2{0.0f, 0.0f}; };
    const auto lay = [&](uint32_t from, uint32_t to, int bin, float x, float y, bool low = false) {
      if (from < to) put(h.plan, from, to - 1, bin, x, y, low, -kFar);
    };
    const Rect& r = strip_.all;
    if (s.form == Form::Corner) {
      put(h.plan, 0, n, s.a, 0.0f, 0.0f, false, measure(h.plan, 0, n, s.a).x);
    } else if (s.form == Form::Beside) {
      const Point2 l = sized(0, s.from, s.a), u = sized(s.from, s.under, s.b), d = sized(s.under, n, s.c);
      const float over = u.y > 0.0f ? u.y + lane_ + 1.0f : 0.0f, under = d.y > 0.0f ? d.y + lane_ + 1.0f : 0.0f;
      const float wide = std::max({u.x, d.x, r.x1 - r.x0}), high = std::max(l.y, over + r.y1 - r.y0 + under), x = l.x > 0.0f ? l.x + gutter_ : 0.0f;
      lay(0, s.from, s.a, 0.0f, 0.0f), lay(s.from, s.under, s.b, x, 0.0f), lay(s.under, n, s.c, x, high - d.y);
      // Where its cables come from, if that is where there is nothing over and under it; else in the middle of what is free.
      sum_ = {x + wide - r.x1, over + 0.5f * (high - over - under) - 0.5f * (r.y0 + r.y1)};
    } else {
      const Rect line = lineOf(self, true);
      const float lw = line.x1 - line.x0;
      const Point2 a = sized(0, s.form == Form::Street ? s.under : nt, s.a), b = s.form == Form::Street ? sized(s.under, nt, s.b) : Point2{0.0f, 0.0f};
      const float block = std::max(a.x, b.x), width = block + kSide * gutter_;
      if (s.form == Form::Street) {
        lay(0, s.under, s.a, 0.5f * (block - a.x), 0.0f, true);
        sum_.y = std::ceil(a.y + 1.0f + lane_ - line.y0);
        lay(s.under, nt, s.b, 0.5f * (block - b.x), std::ceil(sum_.y + line.y1 + lane_ + 1.0f));
      } else {
        const bool head = s.form == Form::Head;
        sum_.y = nt == 0 || head ? std::ceil(-line.y0) : std::ceil(a.y + 1.0f + lane_ - line.y0);
        lay(0, nt, s.a, 0.0f, head ? std::ceil(sum_.y + line.y1 + lane_ + 1.0f) : 0.0f, !head);
      }
      // Across: under the middle of the song; a group's to the right, where its mixer's cable is on its way.
      sum_.x = lw >= width ? -line.x0 : self == root_ ? 0.5f * (width - lw) - line.x0 : width - line.x1;
    }
    sum_ = {std::round(sum_.x), std::round(sum_.y)};
    for (Item& i : items_)
      if (i.line) i.hx += sum_.x, i.hy += sum_.y;
    tellRow(self, false);
    // (From here on in their order, whichever way a shuffle went through it.)
    std::stable_sort(items_.begin(), items_.begin() + count_, [&](const Item& a, const Item& b) { return before(a, b); });
    int32_t rank = 0;
    for (uint32_t k = 0; k < count_; ++k) items_[k].rank = rank += kRank, items_[k].fresh = false, tellHome(self, items_[k]);
  }
  bool before(const Item& a, const Item& b) const noexcept {
    return std::tuple(isSend(a.box), isSend(a.box) ? a.box : boxes_[a.box].order) < std::tuple(isSend(b.box), isSend(b.box) ? b.box : boxes_[b.box].order);
  }
  void tellHome(uint32_t self, const Item& i) {
    out_.homes.push_back({i.box, false, {i.hx, i.hy, boxes_[self].box.id, HomeBy::Arranger, i.line ? -i.rank : i.rank}});
  }
  void tellRow(uint32_t self, bool stands) {
    row_ = {sum_.x, sum_.y, boxes_[self].box.id, HomeBy::Arranger, doc::rowBand(boxes_[self].side) | (stands ? kStands : 0)};
    out_.homes.push_back({self, true, row_});
  }

  // The homes kept from before; what has another place in the order now is new.
  void takeHomes(const Held&) {
    for (uint32_t k = 0; k < count_; ++k) {
      Item& i = items_[k];
      IslandHome h;
      i.fresh = !homeOf(i.box, h);
      if (!i.fresh) i.hx = h.x, i.hy = h.y, i.rank = std::abs(h.band), i.line = h.band < 0;
    }
    if (p_.ranks) dropMoved();
  }
  // Of those with a home the most that are still in the order they were in; the others are new where they are now.
  void dropMoved() {
    tail_.clear(), back_.assign(count_, kNoIsland);
    for (uint32_t k = 0; k < count_; ++k) {
      if (items_[k].fresh) continue;
      const auto at = std::upper_bound(tail_.begin(), tail_.end(), items_[k].rank, [&](int32_t r, uint32_t t) { return r < items_[t].rank; });
      if (at != tail_.begin()) back_[k] = *(at - 1);
      if (at == tail_.end()) tail_.push_back(k);
      else *at = k;
    }
    uint32_t stays = tail_.empty() ? kNoIsland : tail_.back();
    for (uint32_t k = count_; k-- > 0;) {
      if (items_[k].fresh) continue;
      if (k == stays) stays = back_[k];
      else items_[k].fresh = true;
    }
  }
  // … under the one before it; the first send left of the row.
  void newHomes(uint32_t self, const Held& h) {
    for (uint32_t k = 0; k < count_; ++k) {
      Item& i = items_[k];
      if (!i.fresh) continue;
      const Item* before = k > 0 && !(k == h.tracks && k > 0) ? &items_[k - 1] : nullptr;
      const Item* after = nullptr;
      for (uint32_t a = k + 1; a < count_ && after == nullptr; ++a)
        if (!items_[a].fresh) after = &items_[a];
      const int32_t from = k > 0 ? items_[k - 1].rank : 0;
      i.rank = after != nullptr && after->rank >= from ? from + (after->rank - from) / 2 : from + kRank;
      i.line = false;
      if (const Item* by = before != nullptr ? before : after; by != nullptr && (k != h.tracks || after != nullptr)) {
        i.hx = std::round(by->hx + by->x0 - i.x0);
        i.hy = std::ceil(by->hy + by->y1 + gap_ - i.y0);
        i.line = by->line;
      } else if (k == h.tracks && k > 0) {
        i.hx = std::floor(row_.x - lane_ - i.x1), i.hy = std::round(row_.y - out_.places[i.box].outY);
      } else {
        i.hx = std::round(-i.x0), i.hy = std::round(-i.y0);
      }
      i.fresh = false;
      tellHome(self, i);
    }
  }
  // A place for the row on `side` of what stands here, all of which stays: next to it; right in the free corner if there is one; in the
  // middle where the least of it has to make room.
  void findRow(uint32_t self, RowSide side) {
    const Rect& r = strip_.all;
    const float w = r.x1 - r.x0, h = r.y1 - r.y0;
    Rect block = kNothing;
    blocks_.clear();
    for (const Item& i : items_)
      if (!i.fresh) unite(block, i.home()), blocks_.push_back(i.home());
    if (nothing(block)) {
      sum_ = {-r.x0, -r.y0};
      return tellRow(self, false);
    }
    const float middle = 0.5f * (block.y0 + block.y1 - h);
    const auto inWay = [&](float x, float y) {  // how far what would be under it has to go, all in all (the user's: nowhere)
      float all = 0.0f;
      for (const Item& i : items_)
        if (const Rect o = i.home(); !i.fresh && overlap(wider({x, y, x + w, y + h}, 0.5f * gutter_, 0.5f * gap_), o)) all += i.user ? 1.0e6f : std::min(o.y1 - y, y + h - o.y0) + 0.5f * gap_;
      return all;
    };
    Point2 at{self == root_ ? 0.5f * (block.x0 + block.x1 - w) : block.x1 - w, side == RowSide::Top ? std::floor(block.y0 - lane_ - h) : std::ceil(block.y1 + lane_)};
    if (side == RowSide::Middle || side == RowSide::Right) {
      std::vector<float> xs{at.x}, ys{middle, block.y0, block.y1 - h};
      if (side == RowSide::Right) {  // nothing is right of it: in their width, next to one of those that end there, next to all
        xs = {block.x1 - w, block.x1 + gutter_};
        for (const Rect& o : blocks_)
          if (const float x = o.x1 + gutter_; x > xs[0] && x < xs[1]) xs.push_back(x);
      }
      for (const Rect& o : blocks_) ys.push_back(o.y1 + lane_), ys.push_back(o.y0 - lane_ - h);
      float least = kFar;
      for (const float x : xs)
        for (const float y : ys) {
          const bool out = y < block.y0 || y + h > block.y1 + 1.0f;  // (over all of it, under it: only if there is nothing else)
          const float all = inWay(x, y) + (out ? 1.0e5f : 0.0f);
          if (side == RowSide::Right && all > 0.0f) continue;
          if (const float c = all + 0.5f * std::fabs(y - middle) + (side == RowSide::Right ? 4.0f * (x + w - block.x1) : 0.0f); c < least) least = c, at = {x, y};
        }
      if (least >= kFar) at = {block.x1 + gutter_, middle};  // (lower than the row, all of it)
    }
    sum_ = {std::round(at.x - r.x0), std::round(at.y - r.y0)};
    tellRow(self, side == RowSide::Middle);
  }

  // From the homes to the places: nothing on anything.
  void stand(uint32_t self) {
    for (Item& i : items_) i.x = i.hx, i.y = i.hy;
    sum_ = {row_.x, row_.y};
    order_.clear();
    for (Item& i : items_)
      if (i.user) order_.push_back(&i);
    users_ = order_.size();
    const RowSide side = boxes_[self].side;
    Item row;
    row.box = kNoIsland;
    row.x0 = strip_.all.x0, row.y0 = strip_.all.y0, row.x1 = strip_.all.x1 + kOutRoom, row.y1 = strip_.all.y1;
    row.x = sum_.x, row.y = sum_.y;
    if (stands_) {  // what lies where it is goes up or down, whichever is nearer, or to the right
      order_.push_back(&row);
      const float middle = 0.5f * (row.rect().y0 + row.rect().y1);
      const auto over = [&](const Item& i) { return i.home().y0 + i.home().y1 < 2.0f * middle; };
      settle([&](const Item& i) { return over(i); }, true);
      settle([&](const Item& i) { return !over(i); }, false);
      return;
    }
    if (side == RowSide::Right) {
      settle([](const Item&) { return true; }, false, &row);
      sum_ = {row.x, row.y};
      return;
    }
    const auto over = [&](const Item& i) { return !i.line && i.hy < row_.y; };
    const auto boxOf = [&](const auto& which) {
      Rect all = kNothing;
      for (const Item& i : items_)
        if (!i.user && which(i)) unite(all, i.rect());
      return all;
    };
    settle(over, side == RowSide::Middle);
    Rect line = boxOf([](const Item& i) { return i.line; });
    unite(line, moved(strip_.all, sum_.x, sum_.y));
    float by = 0.0f;
    if (const Rect u = boxOf(over); !nothing(u)) by = std::max(0.0f, std::ceil(u.y1 + lane_ - line.y0));
    // (The row off what the user has put where it stands.)
    const float dir = side == RowSide::Top ? -1.0f : 1.0f;
    const Rect chain{strip_.chain.x0, strip_.chain.y0, strip_.chain.x1 + kOutRoom, strip_.chain.y1};
    for (size_t again = 0; again <= users_; ++again) {
      float more = 0.0f;
      for (size_t k = 0; k < users_; ++k)
        for (const Rect& s : {chain, strip_.name})
          if (const Rect o = order_[k]->rect(); !nothing(s) && overlap(wider(moved(s, sum_.x, sum_.y + by), kNear), o))
            more = std::max(more, dir > 0.0f ? o.y1 + gap_ - (sum_.y + by + s.y0) : sum_.y + by + s.y1 + gap_ - o.y0);
      if (more <= 0.0f) break;
      by += dir * std::ceil(more);
    }
    sum_.y += by, row.y = sum_.y;
    line = moved(line, 0.0f, by);
    order_.push_back(&row);
    for (Item& i : items_)
      if (!i.user && i.line) i.y += by;
    settle([](const Item& i) { return i.line; }, false);
    const auto under = [&](const Item& i) { return !i.line && !over(i); };
    if (const Rect d = boxOf(under); !nothing(d))
      if (const float down = std::ceil(line.y1 + lane_ - d.y0); down > 0.0f)
        for (Item& i : items_)
          if (!i.user && under(i)) i.y += down;
    settle(under, false);
  }
  // Those of `in` off what stands in order_ and off each other, from the start on: right or down (`up`: up), whichever is less. (Homes
  // are farther from each other than that, so nothing moves for a little.)
  template <class In>
  void settle(const In& in, bool up, Item* row = nullptr) {
    const size_t stands = order_.size();
    for (Item& i : items_)
      if (!i.user && in(i)) order_.push_back(&i);
    if (row != nullptr) order_.push_back(row);
    auto key = [&](const Item* i) { return i->x + i->x0 + (up ? -(i->y + i->y1) : i->y + i->y0); };
    std::stable_sort(order_.begin() + static_cast<std::ptrdiff_t>(stands), order_.end(), [&](const Item* a, const Item* b) { return key(a) < key(b); });
    for (size_t k = stands; k < order_.size(); ++k) {
      Item& i = *order_[k];
      for (size_t again = 0; again <= 4 * k + 4; ++again) {
        const Rect r = i.rect();
        const Item* o = nullptr;
        float cx = 0.0f, cy = 0.0f;
        for (size_t a = 0; a < k && o == nullptr; ++a) {
          cx = a < users_ ? kNear : 0.5f * gutter_, cy = a < users_ ? kNear : 0.5f * gap_;
          if (const Rect q = order_[a]->rect(); overlap(wider(r, 0.0f, cy - 0.5f), q) || overlap(wider(r, cx - 0.5f, 0.0f), q)) o = order_[a];
        }
        if (o == nullptr) break;
        const Rect q = o->rect();
        const float right = q.x1 + cx - r.x0, far = up ? r.y1 + cy - q.y0 : q.y1 + cy - r.y0;
        if (right < far) i.x += std::ceil(right);
        else i.y += up ? -std::ceil(far) : std::ceil(far);
      }
    }
  }

  // What the user has put left of the row, among the islands: at the nearest free height.
  void fitLoose(uint32_t self) {
    looseAt_.clear();
    for (size_t k = 0; k < loose_.size(); ++k) {
      if (loose_[k].box != self) continue;
      const Rect at{sum_.x + loose_[k].x0, sum_.y + loose_[k].y0, sum_.x + loose_[k].x1, sum_.y + loose_[k].y1};
      there_ = looseAt_;
      for (const Item& i : items_) there_.push_back(i.rect());
      there_.push_back(moved(strip_.chain, sum_.x, sum_.y));
      if (!nothing(strip_.name)) there_.push_back(moved(strip_.name, sum_.x, sum_.y));
      float best = kFar;
      for (const float dir : {1.0f, -1.0f}) {
        float by = 0.0f;
        for (size_t again = 0; again <= there_.size(); ++again) {
          const Rect r = wider(moved(at, 0.0f, dir * by), kLoose);
          float more = 0.0f;
          for (const Rect& o : there_)
            if (overlap(r, o)) more = std::max(more, dir > 0.0f ? o.y1 - r.y0 : r.y1 - o.y0);
          if (more <= 0.0f) break;
          by += std::ceil(more);
        }
        if (by < std::fabs(best)) best = dir * by;
      }
      out_.loose[k] = best;
      looseAt_.push_back(moved(at, 0.0f, best));
    }
  }

  // The gutters between them: cut in two where a line goes through between them all, and each part again. (From the places alone:
  // the same whether a plan or what is kept gave them.) Those no line parts: beside and under each of them.
  void gutters(size_t from, size_t to) {
    if (to - from < 2) return;
    for (const bool upright : {true, false}) {
      std::sort(blocks_.begin() + static_cast<std::ptrdiff_t>(from), blocks_.begin() + static_cast<std::ptrdiff_t>(to), [&](const Rect& a, const Rect& b) {
        return upright ? std::tuple(a.x0, a.y0) < std::tuple(b.x0, b.y0) : std::tuple(a.y0, a.x0) < std::tuple(b.y0, b.x0);
      });
      size_t part = from;
      float end = upright ? blocks_[from].x1 : blocks_[from].y1;
      std::vector<size_t> parts;
      for (size_t k = from + 1; k < to; ++k) {
        const float at = upright ? blocks_[k].x0 : blocks_[k].y0;
        if (at > end + 1.0f) {
          const float half = 0.5f * (upright ? gutter_ : gap_), room = std::min(half, 0.5f * (at - end));
          (upright ? upright_ : level_).push_back({end + room, 0.8f * room});
          if (at - end > 3.0f * half) (upright ? upright_ : level_).push_back({at - half, 0.8f * half});
          parts.push_back(k);
        }
        end = std::max(end, upright ? blocks_[k].x1 : blocks_[k].y1);
      }
      if (parts.empty()) continue;
      parts.push_back(to);
      // (Sorting a part leaves the others where they are.)
      for (const size_t k : parts) gutters(part, k), part = k;
      return;
    }
    for (size_t k = from; k < to; ++k) {
      const Rect r = blocks_[k];
      for (const float f : {0.5f, 0.22f})  // (… and nearer: they may have come as near to each other as they can)
        upright_.push_back({r.x1 + f * gutter_, 0.8f * f * gutter_}), upright_.push_back({r.x0 - f * gutter_, 0.8f * f * gutter_}),
            level_.push_back({r.y1 + f * gap_, 0.8f * f * gap_}), level_.push_back({r.y0 - f * gap_, 0.8f * f * gap_});
    }
  }

  // ---- cables --------------------------------------------------------------------------------------------------------------

  // The room of this island as lines and boxes. `shift`: the lines that far off the middle of the gutters (sends beside the others).
  void grid(float shift, bool sends, const Rect* inside) {
    router_.begin(0.12f * gutter_, std::min(0.12f * gutter_, 0.3f * gap_));
    const float down = shift * std::min(1.0f, 0.38f * gap_ / aside_);  // (between two under each other there is less room)
    Rect all = kNothing;
    for (const Item& i : items_) {
      const Rect r = i.rect();
      unite(all, r);
      router_.block(r);
      if (sends) continue;
      for (const Exit& e : exits_[i.box]) {
        if (e.dir == East || e.dir == West) router_.y(i.y + e.at.y, 1.02f, true);
        else router_.x(i.x + e.at.x, 1.02f, true);
      }
    }
    for (const Rect& r : looseAt_) {
      unite(all, r), router_.block(wider(r, 8.0f));
      router_.x(r.x1 + 0.5f * gutter_ + shift, 1.2f), router_.x(r.x0 - 0.5f * gutter_ + shift, 1.3f);
      router_.y(r.y1 + 0.25f * gap_ + down, 1.15f), router_.y(r.y0 - 0.25f * gap_ + down, 1.15f);
    }
    for (const Gutter& g : upright_) router_.x(g.at + std::clamp(shift, -g.room, g.room), 1.0f, false, g.room - std::min(std::fabs(shift), 0.9f * g.room));
    for (const Gutter& g : level_) router_.y(g.at + std::clamp(down, -g.room, g.room), 1.0f, false, g.room - std::min(std::fabs(down), 0.9f * g.room));
    router_.block({sum_.x + p_.sum + 0.5f, sum_.y + strip_.chain.y0 - 10.0f, sum_.x + strip_.chain.x1 + 10.0f, sum_.y + strip_.chain.y1 + 10.0f});
    if (sends) router_.block({sum_.x - 6.0f, sum_.y - 0.5f * p_.sum - 6.0f, sum_.x + p_.sum + 6.0f, sum_.y + 0.5f * p_.sum + 6.0f});
    if (!nothing(strip_.name)) router_.block(wider(moved(strip_.name, sum_.x, sum_.y), 6.0f));
    if (!sends)
      for (const Rect& r : mine_) router_.block(wider(r, 2.0f));  // (its own way out)
    const Rect st = moved(strip_.all, sum_.x, sum_.y);
    unite(all, st);
    const float out = std::min(0.35f * gutter_, 0.7f * pad_);
    const float edge = shift * std::min(1.0f, 0.3f * pad_ / aside_);  // (a send's stays inside the island)
    router_.x(all.x0 - out + edge, 1.4f), router_.x(all.x1 + (sends ? std::min(0.35f * gutter_, 0.6f * pad_) : 0.35f * gutter_) + edge, 1.3f);
    router_.y(all.y0 - out + edge, 1.4f), router_.y(all.y1 + out + edge, 1.4f);
    router_.x(st.x0 - 0.4f * gutter_ + shift, 1.05f), router_.y(st.y0 - 0.3f * gutter_ + down, 1.05f), router_.y(st.y1 + 0.3f * gutter_ + down, 1.05f);
    if (!sends) router_.x(sum_.x + 0.5f * p_.sum, 1.0f, true), router_.y(sum_.y, 1.0f, true);
    if (inside != nullptr) router_.within(*inside);
  }

  // Its own way out, which the others go round: from its mixer to the right; on the side of the island its row stands on; where neither
  // is free, the shortest there is.
  void findOut(uint32_t self) {
    const ShapeBox& sb = boxes_[self];
    all_ = moved(strip_.all, sum_.x, sum_.y);
    there_ = looseAt_;
    for (const Item& i : items_) there_.push_back(i.rect());
    for (const Rect& r : there_) unite(all_, r);
    if (mixer_.x < 0.0f) there_.push_back(moved(strip_.all, sum_.x, sum_.y));
    outX_ = sum_.x + mixer_.x, outY_ = sum_.y + mixer_.y;
    end_ = mixer_.x < 0.0f ? outX_ : std::max(outX_, sum_.x + strip_.chain.x1);
    turn_ = end_ + std::max(0.5f * sb.rim, 40.0f) + 24.0f;
    const float past = pad_ + 4.0f * gutter_;  // (over its edge, wherever that comes to lie)
    for (const Rect& r : there_)  // (what is near: halfway to it)
      if (r.x0 > end_ && r.y0 < outY_ + 8.0f && r.y1 > outY_ - 8.0f) turn_ = std::min(turn_, std::max(end_ + 14.0f, 0.5f * (end_ + r.x0)));
    const auto open = [&](const Rect& way) { return std::none_of(there_.begin(), there_.end(), [&](const Rect& r) { return overlap(wider(way, 8.0f), r); }); };
    over_ = nothing(strip_.name) ? turn_ : std::max(turn_, sum_.x + strip_.name.x1 + 0.3f * sb.nameH);
    const Rect right = along({end_ + 12.0f, outY_}, {all_.x1 + past, outY_}), down = along({turn_, outY_}, {turn_, all_.y1 + past}), up = along({over_, all_.y0 - past}, {over_, outY_});
    const bool bends = open(along({end_ + 12.0f, outY_}, {turn_, outY_})), wide = bends && open(along({end_ + 12.0f, outY_}, {over_, outY_}));
    outs_.clear(), mine_.clear();
    const auto keep = [&](Dir d) { outs_.push_back({d, {}, d == East ? std::vector<Point2>{} : std::vector<Point2>{{d == North ? over_ : turn_, outY_}}}), mine_.push_back(d == East ? right : d == South ? down : up); };
    const RowSide side = sb.side;
    if (self == root_) {  // (one cable, to the Out)
      if (side == RowSide::Bottom && bends && open(down)) keep(South);
      else if (side == RowSide::Top && wide && open(up)) keep(North);
      else if (open(right)) keep(East);
      else if (bends && open(down)) keep(South);
      else if (wide && open(up)) keep(North);
    } else {
      if (open(right)) keep(East);
      if (side != RowSide::Top && bends && open(down) && (side == RowSide::Bottom || outs_.empty())) keep(South);
      if (side != RowSide::Bottom && wide && open(up) && (side == RowSide::Top || outs_.empty())) keep(North);
    }
    if (!outs_.empty()) return;
    const Rect in = wider(all_, pad_);
    const Point2 goal{in.x1, outY_};
    starts_.assign(1, {{end_ + 12.0f, outY_}, East, 0.0f});
    int way = -1;
    for (const bool polite : {true, false}) {  // (not close by where another one's cable has to come out)
      grid(0.0f, true, &in);
      for (const Item& i : items_)
        if (const std::vector<Exit>& e = exits_[i.box]; polite && e.size() == 1 && e[0].dir == East) router_.block({i.x + e[0].at.x - 1.0f, i.y + e[0].at.y - 8.0f, i.x + e[0].at.x + 0.3f * gutter_, i.y + e[0].at.y + 8.0f});
      router_.x(in.x1, 1.0f, true), router_.y(in.y0, 1.0f, true), router_.y(in.y1, 1.0f, true), router_.y(outY_, 1.2f, true), router_.x(turn_, 1.1f, true);
      router_.ready();
      router_.rootsAt(true, in.x1, goal, 0.0f), router_.rootsAt(false, in.y0, goal, 0.3f), router_.rootsAt(false, in.y1, goal, 0.3f);
      if (way = router_.route(starts_, 0.6f * gutter_, corners_); way >= 0) break;
    }
    if (way < 0) return;
    const Point2 e = corners_.back();
    corners_.pop_back();
    Point2 from{end_ + 12.0f, outY_};
    for (const Point2 c : corners_) mine_.push_back(along(from, c)), from = c;
    mine_.push_back(along(from, e));
    outs_.push_back({std::fabs(e.x - in.x1) < 0.05f ? East : std::fabs(e.y - in.y0) < 0.05f ? North : South, e, corners_});
  }

  void cables() {
    grid(0.0f, false, nullptr);
    router_.ready();
    const float cx = sum_.x + 0.5f * p_.sum;
    router_.root(cx, sum_.y);
    order_.clear();
    for (Item& i : items_) order_.push_back(&i);
    auto far = [&](const Item* i) {
      float d = kFar;
      for (const Exit& e : exits_[i->box]) d = std::min(d, std::fabs(i->x + e.at.x - cx) + std::fabs(i->y + e.at.y - sum_.y));
      return d;
    };
    std::stable_sort(order_.begin(), order_.end(), [&](const Item* a, const Item* b) { return far(a) < far(b); });
    const auto first = static_cast<uint32_t>(out_.points.size());
    const uint32_t lost = out_.lost;
    float cost = grow();
    // One that found no line of the others near may have gone round everything, and a nearer one came to be after it. So where one goes
    // much farther than it is away: all of them again, those with the shorter ways first. That tree is taken if it is clearly less.
    for (int again = 0; again < 2; ++again) {
      bool round = false;
      far_.assign(boxes_.size(), 0.0f);
      for (const Item* i : order_) {
        const ShapePlace& q = out_.places[i->box];
        float& way = far_[i->box];
        for (uint32_t k = q.cable; k + 1 < q.cableEnd; ++k) way += std::fabs(out_.points[k].x - out_.points[k + 1].x) + std::fabs(out_.points[k].y - out_.points[k + 1].y);
        round = round || way > 1.5f * far(i) + 2.0f * gutter_;
      }
      if (!round) return;
      const auto shorter = [&](const Item* a, const Item* b) { return far_[a->box] < far_[b->box]; };
      if (std::is_sorted(order_.begin(), order_.end(), shorter)) return;
      std::stable_sort(order_.begin(), order_.end(), shorter);
      const auto here = static_cast<uint32_t>(out_.points.size());
      const uint32_t left = out_.lost - lost;
      cables_.clear();
      for (const Item& i : items_) cables_.push_back({out_.places[i.box].cable, out_.places[i.box].cableEnd});
      were_.swap(used_);
      out_.lost = lost;
      router_.clearTree();
      router_.root(cx, sum_.y);
      const float now = grow();
      const uint32_t missing = out_.lost - lost;
      if (missing < left || (missing == left && now < 0.92f * cost)) {
        out_.points.erase(out_.points.begin() + first, out_.points.begin() + here);
        for (const Item& i : items_) out_.places[i.box].cable -= here - first, out_.places[i.box].cableEnd -= here - first;
        cost = now;
        continue;
      }
      out_.points.resize(here), out_.lost = lost + left;
      for (size_t k = 0; k < items_.size(); ++k) out_.places[items_[k].box].cable = cables_[k].first, out_.places[items_[k].box].cableEnd = cables_[k].second;
      were_.swap(used_);
      return;
    }
  }
  // The tree of them in this order, each from there to what is there already. What it takes: their lengths and bends, those they share once.
  float grow() {
    float cost = 0.0f;
    used_.clear();
    const float bend = 0.6f * gutter_;
    for (const Item* i : order_) {
      ShapePlace& q = out_.places[i->box];
      starts_.clear();
      for (const Exit& e : exits_[i->box]) starts_.push_back({{i->x + e.at.x, i->y + e.at.y}, e.dir, 0.3f * bend * static_cast<float>(e.inner.size())});
      q.x = i->x, q.y = i->y;
      q.cable = static_cast<uint32_t>(out_.points.size());
      const int s = router_.route(starts_, bend, corners_);
      out_.points.push_back({i->x + q.outX, i->y + q.outY});
      if (s >= 0) {
        for (const Point2 c : exits_[i->box][static_cast<size_t>(s)].inner) out_.points.push_back({i->x + c.x, i->y + c.y});
        for (const Point2 c : corners_) out_.points.push_back(c);
        Point2 at = starts_[static_cast<size_t>(s)].at;
        for (size_t k = 0; k <= router_.own(); ++k) {
          const Point2 to = k < router_.own() ? corners_[k] : router_.join();
          cost += std::fabs(to.x - at.x) + std::fabs(to.y - at.y) + bend, at = to;
        }
        const Point2 before = out_.points[out_.points.size() - 2];  // (it ends at the ring)
        Point2& end = out_.points.back();
        const float r = 0.5f * p_.sum;
        if (before.x < end.x - 0.5f) end.x -= r;
        else if (before.y < end.y - 0.5f) end.y -= r;
        else if (before.y > end.y + 0.5f) end.y += r;
        for (size_t k = q.cable; k + 1 < out_.points.size(); ++k) used_.push_back(along(out_.points[k], out_.points[k + 1]));
      } else {
        ++out_.lost;
        out_.points.push_back({sum_.x, sum_.y});
      }
      q.cableEnd = static_cast<uint32_t>(out_.points.size());
    }
    return cost;
  }

  // Its box, and the ways out of it: those kept free, and what else is.
  void finish(uint32_t self) {
    const ShapeBox& sb = boxes_[self];
    ShapePlace& at = out_.places[self];
    Rect all = moved(strip_.all, sum_.x, sum_.y);
    for (const Item& i : items_) unite(all, i.rect());
    for (const Rect& r : looseAt_) unite(all, wider(r, sb.rim));
    const float half = self == root_ ? 0.3f * gutter_ : 0.0f, more = std::max(0.0f, sb.reach - pad_);
    for (const Rect& u : used_) unite(all, wider(u, more));
    // (Of its own as far as it is inside; a straight one ends at the edge.)
    for (const Exit& e : outs_) {
      Point2 a{outX_, outY_};
      for (const Point2 c : e.inner) unite(all, wider(along(a, c), std::max(half, more))), a = c;
      if (self == root_ && e.dir == East) all.y0 = std::min(all.y0, a.y - half), all.y1 = std::max(all.y1, a.y + half);
      else if (self == root_) all.x0 = std::min(all.x0, a.x - half), all.x1 = std::max(all.x1, a.x + half);
    }
    at.x0 = std::floor(all.x0 - pad_), at.y0 = std::floor(all.y0 - pad_), at.x1 = std::ceil(all.x1 + pad_), at.y1 = std::ceil(all.y1 + pad_);
    at.rowX = at.sumX = sum_.x, at.rowY = sum_.y - number(sb.box.inY), at.sumY = sum_.y;
    at.outX = outX_, at.outY = outY_;
    if (!nothing(strip_.name)) at.nameX = sum_.x + strip_.name.x0, at.nameY = sum_.y + 0.5f * (strip_.name.y0 + strip_.name.y1);
    const auto toEdge = [&](Exit& e) {
      const Point2 a = e.inner.empty() ? Point2{outX_, outY_} : e.inner.back();
      e.at = e.dir == East ? Point2{at.x1, a.y} : e.dir == South ? Point2{a.x, at.y1} : e.dir == North ? Point2{a.x, at.y0} : Point2{at.x0, a.y};
    };
    std::vector<Exit>& e = exits_[self];
    e = outs_;
    if (self == root_) {
      if (e.empty()) e.push_back({East, {}, {}}), ++out_.lost;
      toEdge(e[0]);
      at.cable = static_cast<uint32_t>(out_.points.size());
      out_.points.push_back({outX_, outY_});
      for (const Point2 c : e[0].inner) out_.points.push_back(c);
      out_.points.push_back(e[0].at);
      at.cableEnd = static_cast<uint32_t>(out_.points.size());
      return;
    }
    const auto has = [&](Dir d) { return std::any_of(e.begin(), e.end(), [&](const Exit& o) { return o.dir == d; }); };
    const auto open = [&](Point2 a, Point2 b) {
      const Rect r = wider(along(a, b), 6.0f);
      return std::none_of(there_.begin(), there_.end(), [&](const Rect& o) { return overlap(wider(r, 2.0f), o); }) && std::none_of(used_.begin(), used_.end(), [&](const Rect& u) { return overlap(r, wider(u, 0.1f)); });
    };
    const Point2 corner{turn_, outY_}, past{over_, outY_};
    const bool bends = open({end_ + 12.0f, outY_}, corner);
    if (!has(East) && open({end_ + 12.0f, outY_}, {at.x1, outY_})) e.push_back({East, {}, {}});
    if (!has(South) && bends && open(corner, {turn_, at.y1})) e.push_back({South, {}, {corner}});
    if (!has(North) && bends && over_ < at.x1 - 1.0f && open(corner, past) && open(past, {over_, at.y0})) e.push_back({North, {}, {past}});
    if (e.empty()) e.push_back({East, {}, {}}), ++out_.lost;
    for (Exit& o : e) toEdge(o);
  }

  // ---- the sends' cables ---------------------------------------------------------------------------------------------------

  struct Pending {
    uint32_t send;
    Point2 at;  // on the island's box, from its origin
    Dir dir;
  };
  struct Part {
    uint32_t in;  // the island whose origin they count from
    std::vector<Point2> points, seen;  // `seen`: until it joins another one's way to the same send
    bool joins = false;
  };
  // Those of what is in here: to the send if it is in here, else out where it is the least way to it; one line for each send.
  void sendsOf(uint32_t self) {
    if (first_[self] == kNoIsland) return;
    // (A group's own: from its mixer.)
    own_.clear();
    for (uint32_t k = 0; k < sends_.size(); ++k)
      if (sends_[k].from == self && sends_[k].to < boxes_.size() && sends_[k].to != self) own_.push_back(k);
    targets_.clear();
    const Held& h = held_[self];
    auto want = [&](uint32_t to) {
      if (std::find(targets_.begin(), targets_.end(), to) == targets_.end()) targets_.push_back(to);
    };
    for (const uint32_t k : own_) want(sends_[k].to);
    for (const Item& i : h.items)
      for (const Pending& p : pending_[i.box]) want(sends_[p.send].to);
    if (targets_.empty()) return;
    std::sort(targets_.begin(), targets_.end());
    scale(self);
    items_ = h.items, looseAt_ = h.loose, upright_ = h.upright, level_ = h.level, strip_ = h.strip, sum_ = h.sum;
    const ShapePlace& at = out_.places[self];
    const Rect in{at.x0 + 1.0f, at.y0 + 1.0f, at.x1 - 1.0f, at.y1 - 1.0f};
    const float x1 = (at.outX < sum_.x ? at.outX : std::max(at.outX, sum_.x + strip_.chain.x1)) + 10.5f;
    for (size_t t = 0; t < targets_.size(); ++t) {
      const uint32_t to = targets_[t];
      const float step = aside_ / 3.0f, shift = step * static_cast<float>(1 + (t % 6) / 2) * (t % 2 == 0 ? 1.0f : -1.0f);
      const Item* aim = nullptr;
      for (const Item& i : items_)
        if (i.box == to) aim = &i;
      grid(shift, true, &in);
      Point2 end{};
      const Point2 goal{origin_[to].x + out_.places[to].sumX - origin_[self].x, origin_[to].y + out_.places[to].sumY - origin_[self].y};
      if (aim != nullptr) {
        const ShapePlace& q = out_.places[to];
        end = {aim->x + q.x0 - 0.12f * gutter_, aim->y + q.sumY};
        router_.x(end.x, 1.3f, true), router_.y(end.y, 1.1f, true);
      } else {
        router_.x(in.x0, 1.0f, true), router_.x(in.x1, 1.0f, true), router_.y(in.y0, 1.0f, true), router_.y(in.y1, 1.0f, true);
      }
      for (const Item& i : items_)
        for (const Pending& p : pending_[i.box])
          if (sends_[p.send].to == to) (p.dir == East || p.dir == West) ? router_.y(i.y + p.at.y, 1.2f, true) : router_.x(i.x + p.at.x, 1.2f, true);
      for (const uint32_t k : own_)
        if (sends_[k].to == to) router_.y(at.outY + sends_[k].fromY, 1.2f, true), router_.x(x1 + 0.2f * gutter_ + 0.5f * std::fabs(shift), 1.2f, true);
      router_.ready();
      if (aim != nullptr) router_.root(end.x, end.y);
      else router_.rootsAround(in, goal);
      auto go = [&](uint32_t send, Point2 from, Dir dir) {
        starts_.assign(1, {from, dir, 0.0f});
        if (router_.route(starts_, 0.5f * gutter_, corners_) < 0) {
          parts_[send].clear();
          ++out_.lostSends;
          return;
        }
        std::vector<Point2> pts{from}, seen;
        pts.insert(pts.end(), corners_.begin(), corners_.end());
        const bool joins = router_.joins();
        if (joins) {
          seen.assign(pts.begin(), pts.begin() + static_cast<std::ptrdiff_t>(1 + router_.own()));
          const Point2 q = router_.join();
          seen.push_back(q);
          for (size_t k = router_.own(); k < corners_.size(); ++k)  // (and a little along with it, for the bend)
            if (const float l = std::hypot(corners_[k].x - q.x, corners_[k].y - q.y); l > 1.0f) {
              const float t = std::min(1.0f, 0.5f * gutter_ / l);
              seen.push_back({q.x + t * (corners_[k].x - q.x), q.y + t * (corners_[k].y - q.y)});
              break;
            }
        }
        if (aim == nullptr) {
          Point2& e = pts.back();
          const Dir d = std::fabs(e.x - in.x1) < 0.05f ? East : std::fabs(e.x - in.x0) < 0.05f ? West : std::fabs(e.y - in.y0) < 0.05f ? North : South;
          (d == East || d == West ? e.x : e.y) = d == East ? at.x1 : d == West ? at.x0 : d == North ? at.y0 : at.y1;
          pending_[self].push_back({send, e, d});
        } else {
          pts.push_back({aim->x + out_.places[to].sumX, end.y});
        }
        if (!joins) seen = pts;
        parts_[send].push_back({self, std::move(pts), std::move(seen), joins});
      };
      for (const Item& i : items_)
        for (const Pending& p : pending_[i.box])
          if (sends_[p.send].to == to && i.box != to) go(p.send, {i.x + p.at.x, i.y + p.at.y}, p.dir);
      for (const uint32_t k : own_)
        if (sends_[k].to == to) go(k, {x1, at.outY + sends_[k].fromY}, East);
    }
  }
  void joinSends() {
    for (uint32_t k = 0; k < sends_.size(); ++k) {
      const uint32_t from = sends_[k].from, to = sends_[k].to;
      if (parts_[k].empty() || from >= boxes_.size() || to >= boxes_.size() || parts_[k].back().in != up_[to]) continue;
      for (const bool seen : {false, true}) {
        const auto a = static_cast<uint32_t>(out_.sendPoints.size());
        const ShapePlace& q = out_.places[from];
        auto add = [&](Point2 p) {
          std::vector<Point2>& v = out_.sendPoints;
          while (v.size() >= a + 2) {  // (no corners on a straight line)
            const Point2 b = v[v.size() - 2], c = v.back();
            if ((std::fabs(b.x - c.x) < 0.5f && std::fabs(c.x - p.x) < 0.5f) || (std::fabs(b.y - c.y) < 0.5f && std::fabs(c.y - p.y) < 0.5f)) v.pop_back();
            else break;
          }
          v.push_back(p);
        };
        add({origin_[from].x + q.outX, origin_[from].y + q.outY + sends_[k].fromY});
        for (const Part& p : parts_[k]) {
          for (const Point2 c : seen ? p.seen : p.points) add({origin_[p.in].x + c.x, origin_[p.in].y + c.y});
          if (seen && p.joins) break;
        }
        (seen ? out_.seen : out_.sends)[k] = {a, static_cast<uint32_t>(out_.sendPoints.size())};
      }
    }
  }

  static constexpr float kPlay = 0.14f;    // a shuffle may be so much larger than the best
  static constexpr float kSide = 0.55f;    // of a gutter: the way beside a block
  static constexpr float kLoose = 16.0f;   // round what the user has put among the islands
  static constexpr float kOutRoom = 56.0f; // right of a row: its cable
  static constexpr float kCorner = 1.0f;   // the row in the corner against halfway up

  std::span<const ShapeBox> boxes_;
  std::span<const ShapeSend> sends_;
  std::span<const IslandLoose> loose_;
  ShapeParams p_;
  uint64_t seed_;
  ShapeArrangement& out_;
  uint32_t root_;
  std::vector<uint32_t> first_, next_, up_, targets_, own_, tail_, back_;
  std::vector<uint8_t> done_;  // places_ has it
  std::vector<std::vector<Exit>> exits_;
  std::vector<Held> held_;
  std::vector<std::vector<Pending>> pending_;
  std::vector<std::vector<Part>> parts_;
  std::vector<Point2> origin_;
  // The island at hand.
  std::vector<Item> items_;  // (the first `count_`: arranged; then the user's)
  uint32_t count_ = 0;
  size_t users_ = 0;
  std::vector<Item*> order_;
  std::vector<Gutter> upright_, level_;
  std::vector<Rect> blocks_, looseAt_, there_, used_, mine_;  // used_: the cables' pieces; mine_: … of its own way out
  std::vector<Rect> were_;                                    // … and of the last round's, while there is another
  std::vector<std::pair<uint32_t, uint32_t>> cables_;
  std::vector<float> far_;  // by box: how long its cable's way is
  std::vector<Exit> outs_;                                    // … its ways out that are kept free
  std::vector<Point2> corners_;
  std::vector<Router::Start> starts_;
  Router router_;
  Strip strip_;
  Rect all_ = kNothing;
  IslandHome row_;
  bool fixed_ = false, stands_ = false;  // the user has put the row there; the others make room for it
  Point2 sum_{};                         // the Σ's input
  Point2 mixer_{};                       // … from there the mixer's output
  float outX_ = 0.0f, outY_ = 0.0f, end_ = 0.0f, turn_ = 0.0f, over_ = 0.0f;  // the mixer's output, the row's end, where its cable turns down, up (past its name)
  float pad_ = 0.0f, gutter_ = 0.0f, gap_ = 0.0f, lane_ = 0.0f, aside_ = 0.0f;  // aside_: the most a send's line is off the middle of a gutter
};

// How good an arrangement is: how large the window shows it, how far its cables go. Less is better.
float worth(std::span<const ShapeBox> boxes, const ShapeParams& p, const ShapeArrangement& a) noexcept {
  float w = 1.0f, h = 1.0f, way = 0.0f;
  for (size_t i = 0; i < boxes.size(); ++i) {
    const ShapePlace& q = a.places[i];
    if (boxes[i].box.kind == IslandKind::Master) {
      w = q.x1 - q.x0, h = q.y1 - q.y0;
      continue;
    }
    for (uint32_t k = q.cable; k + 1 < q.cableEnd; ++k) way += std::fabs(a.points[k].x - a.points[k + 1].x) + std::fabs(a.points[k].y - a.points[k + 1].y);
  }
  const float aspect = std::clamp(p.aspect, 0.1f, 10.0f), high = std::max(w / aspect, h);
  return high * (1.0f + 0.012f * way / high) * (1.0f + 0.05f * static_cast<float>(a.lost + a.lostSends));
}

}  // namespace

void arrangeShapes(std::span<const ShapeBox> boxes, const ShapeParams& p, ShapeArrangement& out, std::span<const ShapeSend> sends, std::span<const IslandLoose> loose) {
  const auto seedOf = [&](uint64_t k) { return p.shuffle == 0 && k == 0 ? uint64_t{0} : uint64_t{mix((uint64_t{p.shuffle} * 64 + k) * 0x9E3779B97F4A7C15ull)} | 1ull; };
  const auto run = [&](uint64_t seed, ShapeArrangement& to) { Shaper(boxes, p, seed, to, sends, loose).run(); };
  if (std::any_of(boxes.begin(), boxes.end(), [](const ShapeBox& b) { return b.box.home.by == HomeBy::Arranger; })) return run(seedOf(0), out);
  // All of it is new: the best of several plans (of a large song fewer: each takes longer, and is as good as the next).
  ShapeArrangement one;
  float best = kFar;
  for (uint32_t k = 0; k < (boxes.size() > 60 ? 3u : 8u); ++k) {
    run(seedOf(k), one);
    if (const float c = worth(boxes, p, one); c < best) best = c, std::swap(one, out);
  }
}

// ---- the last one kept -------------------------------------------------------------------------------------------------------

const ShapeArrangement& IslandArranger::shapes(std::span<const ShapeBox> boxes, const ShapeParams& params, std::span<const ShapeSend> sends, std::span<const IslandLoose> loose) {
  if (any_ && params_ == params && std::ranges::equal(sends_, sends) && std::ranges::equal(loose_, loose)) {
    if (std::ranges::equal(asked_, boxes)) return result_;
    if (std::ranges::equal(homed_, boxes)) {  // (they are kept: none is new)
      asked_ = homed_;
      result_.homes.clear();
      return result_;
    }
  }
  ++runs_;
  arrangeShapes(boxes, params, result_, sends, loose);
  any_ = true;
  asked_.assign(boxes.begin(), boxes.end()), homed_ = asked_;
  for (const NewIslandHome& h : result_.homes) {
    IslandBox& b = homed_[h.box].box;
    if (IslandHome& at = h.row ? b.row : b.home; at.by != HomeBy::User) at = h.home;
  }
  params_ = params;
  sends_.assign(sends.begin(), sends.end()), loose_.assign(loose.begin(), loose.end());
  return result_;
}

}  // namespace pq::views::project_patch
