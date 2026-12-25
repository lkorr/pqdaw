// IS.4: where the islands of the circuit view lie (island_arrange.h).

#include "pq/views/project_patch/island_arrange.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pq::views::project_patch {
namespace {

using Item = IslandArrangement::Item;
using Rect = IslandArrangement::Rect;

constexpr float kFar = 1.0e30f;
constexpr float kWide = 4.0f;           // times the middle width among its siblings: such a child lies across the columns
constexpr float kColumnsWorth = 1.2f;   // several columns must show the whole this much larger than one to be worth their buses …
constexpr float kColumnWorth = 1.04f;   // … and one more than there are, this much
constexpr float kRowPlay = 1.0f / 6.0f;  // of the outputs' range: how far off their middle a Σ stays where it was
constexpr float kFanIn = 0.3f, kFanInMax = 3.5f;   // room before a new Σ: of the outputs' range, at most (gutters)
constexpr float kBandsWorth = 1.1f;    // no band for a wide one only if that shows it this much larger
constexpr size_t kMostBands = 16;       // … and so many ways of it are looked at
constexpr float kSteep = 6.0f;          // a curve this many times higher than wide is an upright instead
constexpr float kTogether = 0.35f;      // of the way up or down to the Σ, at its end: a curve may run into a bus there …
constexpr float kStep = 12.0f;           // … and where it is as good as level
constexpr float kMinLevel = 8.0f;       // a gap between islands less high than this takes no bus

constexpr float kMost = 1.0e7f;         // no size or place is beyond this (a damaged file: it counts as none)

float number(float v) noexcept { return std::fabs(v) < kMost ? v : 0.0f; }  // (NaN: 0)
float size(float v) noexcept { return std::max(0.0f, number(v)); }

bool overlap(const Rect& a, const Rect& b) noexcept { return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1; }
void unite(Rect& a, const Rect& b) noexcept {
  a.x0 = std::min(a.x0, b.x0), a.y0 = std::min(a.y0, b.y0), a.x1 = std::max(a.x1, b.x1), a.y1 = std::max(a.y1, b.y1);
}
Rect rectOf(const Item& i) noexcept { return {i.x + i.x0, i.y + i.y0, i.x + i.x1, i.y + i.y1}; }
float widthOf(const Item& i) noexcept { return i.x1 - i.x0; }
float heightOf(const Item& i) noexcept { return i.y1 - i.y0; }

class Arranger {
public:
  Arranger(std::span<const IslandBox> boxes, const IslandArrangeParams& p, IslandArrangement& out, std::span<const IslandLoose> loose) noexcept
      : boxes_(boxes), loose_(loose), p_(p), out_(out), s_(out.scratch), root_(static_cast<uint32_t>(boxes.size())) {
    p_.aspect = std::isfinite(p.aspect) && p.aspect > 0.0f ? std::clamp(p.aspect, 0.1f, 10.0f) : 1.6f;
    p_.pad = size(p.pad), p_.gap = size(p.gap), p_.topGap = size(p.topGap), p_.gutter = size(p.gutter);
    all_ = p_;
  }

  void run() {
    const auto n = static_cast<uint32_t>(boxes_.size());
    out_.places.assign(n, {});
    out_.homes.clear();
    out_.loose.assign(loose_.size(), 0.0f);
    if (n == 0) return;
    for (uint32_t i = 0; i < n && root_ == n; ++i)
      if (boxes_[i].kind == IslandKind::Master) root_ = i;
    s_.first.assign(n + 1, kNoIsland);
    s_.next.assign(n + 1, kNoIsland);
    for (uint32_t i = n; i-- > 0;) {
      if (i == root_) continue;
      const uint32_t up = boxes_[i].parent < i ? boxes_[i].parent : root_;
      s_.next[i] = s_.first[up];
      s_.first[up] = i;
    }
    for (uint32_t i = n; i-- > 0;)  // children come after their parents: from the innermost out
      if (i != root_) island(i, boxes_[i], out_.places[i]);
    IslandPlace nowhere;  // (no master: arranged as if there were one with an empty row)
    island(root_, root_ < n ? boxes_[root_] : IslandBox{}, root_ < n ? out_.places[root_] : nowhere);
  }

private:
  // What more columns are weighed against: the rest of the island beside them (w), under or over them (h), and a height it
  // has anyway.
  struct Rest {
    float w = 0.0f, h = 0.0f, least = 0.0f;
  };
  struct Row {
    float w = 0.0f, h = 0.0f, inY = 0.0f;
    float hx = 0.0f, hy = 0.0f;  // home
    float x = 0.0f, sum = 0.0f;  // place: the Σ's input
    bool fresh = true, made = false, user = false;  // no home yet; made now
    Rect rect() const noexcept { return {x, sum - inY, x + w, sum - inY + h}; }
  };

  void island(uint32_t self, const IslandBox& b, IslandPlace& at) {
    const float label = size(b.label), room = std::max(1.0f, number(b.room));
    p_.pad = b.pad > 0.0f ? size(b.pad) : all_.pad, p_.gutter = all_.gutter * room;
    row_ = {.w = size(b.w), .h = size(b.h), .inY = number(b.inY)};
    if (s_.first[self] == kNoIsland) {
      const float up = std::round(p_.pad + label + row_.inY), left = std::max(0.0f, number(b.over));  // (whole: what stands beside it does)
      at.x0 = -left, at.y0 = -up;
      row_.x = p_.pad - left, row_.sum = p_.pad + label + row_.inY - up;
      at.x1 = row_.w + 2.0f * p_.pad - left, at.y1 = row_.h + 2.0f * p_.pad + label - up;
      at.busX = row_.x;
    } else {
      gap_ = (self == root_ ? p_.topGap : p_.gap) * room;
      const bool kept = collect(self, b);
      placeUsers();
      dropMoved(s_.kids);
      dropMoved(s_.returns);
      makeHomes(!kept, label);
      place();
      Rect all = row_.rect();
      cables(all);
      for (size_t i = 0; i < loose_.size(); ++i)
        if (loose_[i].box == self) unite(all, letIn(i));
      for (const Rect& r : s_.all) unite(all, r);
      at.x0 = all.x0 - p_.pad, at.y0 = all.y0 - p_.pad - label, at.x1 = all.x1 + p_.pad, at.y1 = all.y1 + p_.pad;
      at.busX = busX_;
      tellHomes(self, b);
    }
    const Rect row = row_.rect();
    at.rowX = at.sumX = row.x0, at.rowY = row.y0, at.sumY = row_.sum;
    at.outX = row.x0 + number(b.outX), at.outY = row.y0 + number(b.outY);
  }

  // The children of `self`, in track order. Whether any of them, or the row, has a home.
  bool collect(uint32_t self, const IslandBox& b) {
    s_.kids.clear(), s_.returns.clear(), s_.users.clear();
    auto valid = [&](const IslandHome& h) { return h.by != HomeBy::None && h.parent == b.id && std::fabs(h.x) < kMost && std::fabs(h.y) < kMost; };
    bool kept = false;
    for (uint32_t c = s_.first[self]; c != kNoIsland; c = s_.next[c]) {
      const IslandPlace& q = out_.places[c];
      const IslandHome& h = boxes_[c].home;
      Item i{};
      i.box = c, i.x0 = q.x0, i.y0 = q.y0, i.x1 = q.x1, i.y1 = q.y1;
      i.fresh = !valid(h);
      if (!i.fresh) i.hx = h.x, i.hy = h.y, i.band = h.band;
      kept |= !i.fresh;
      (!i.fresh && h.by == HomeBy::User ? s_.users : boxes_[c].kind == IslandKind::Return ? s_.returns : s_.kids).push_back(i);
    }
    if (valid(b.row)) row_.hx = b.row.x, row_.hy = b.row.y, row_.fresh = false, row_.user = b.row.by == HomeBy::User, kept = true;
    return kept;
  }

  // What the user has placed stands there. Two of those that have come to overlap (one has grown): the one further right and
  // down gives way, right or down, whichever is less.
  void placeUsers() {
    s_.fixed.clear();
    std::sort(s_.users.begin(), s_.users.end(), [](const Item& a, const Item& b) {
      const float da = a.hx + a.hy, db = b.hx + b.hy;
      return da != db ? da < db : a.box < b.box;
    });
    if (row_.user) {
      row_.x = row_.hx, row_.sum = row_.hy;
      s_.fixed.push_back(row_.rect());
    }
    for (Item& i : s_.users) {
      Rect r{i.hx + i.x0, i.hy + i.y0, i.hx + i.x1, i.hy + i.y1};
      const float w = widthOf(i), h = heightOf(i);
      i.x = i.hx, i.y = i.hy;
      bool again = true;
      for (size_t n = 0; again && n <= s_.fixed.size(); ++n) {  // (each step takes it past one of them for good)
        again = false;
        for (const Rect& o : s_.fixed) {
          if (!overlap(r, o)) continue;
          if (o.x1 - r.x0 < o.y1 - r.y0) r.x0 = o.x1 + gap_, r.x1 = r.x0 + w, i.x = r.x0 - i.x0;
          else r.y0 = o.y1 + gap_, r.y1 = r.y0 + h, i.y = r.y0 - i.y0;
          again = true;
        }
      }
      i.gx = r.x1 + 0.5f * p_.gutter;
      s_.fixed.push_back(r);
    }
  }

  // A track moved in the list: its home is no longer where the track order has it. The fewest of them lose their home (the
  // longest run in order keeps its own: bands, in each columns from left to right, in each from the top).
  void dropMoved(std::vector<Item>& v) {
    auto before = [](const Item& a, const Item& b) { return a.band != b.band ? a.band < b.band : a.hx != b.hx ? a.hx < b.hx : a.hy < b.hy; };
    const Item* last = nullptr;
    bool sorted = true;
    for (const Item& i : v) {
      if (i.fresh) continue;
      sorted = sorted && !(last != nullptr && before(i, *last));
      last = &i;
    }
    if (sorted) return;
    s_.tail.clear();
    s_.back.assign(v.size(), kNoIsland);
    for (uint32_t i = 0; i < v.size(); ++i) {
      if (v[i].fresh) continue;
      const auto t = std::upper_bound(s_.tail.begin(), s_.tail.end(), i, [&](uint32_t x, uint32_t y) { return before(v[x], v[y]); });
      if (t != s_.tail.begin()) s_.back[i] = *(t - 1);
      if (t == s_.tail.end()) s_.tail.push_back(i);
      else *t = i;
      v[i].fresh = true;
    }
    for (uint32_t i = s_.tail.back(); i != kNoIsland; i = s_.back[i]) v[i].fresh = false;
  }

  // ---- places from homes ----------------------------------------------------------------------------------------------

  // Down until nothing the user has placed is in the way.
  float under(const Item& i, float x, float y) const noexcept {
    bool again = !s_.fixed.empty();
    for (size_t n = 0; again && n <= s_.fixed.size(); ++n) {
      again = false;
      for (const Rect& o : s_.fixed)
        if (overlap({x + i.x0, y + i.y0, x + i.x1, y + i.y1}, o)) y = o.y1 + gap_ - i.y0, again = true;
    }
    return y;
  }

  // Bands under `top`, their columns right of `left`; a column is a run with the same home x. Each island at its home or,
  // where that is taken, right under the one before it; each column at its home or right of those before it.
  void columns(std::span<Item> v, float left, float top) const noexcept {
    float right = left, bottom = top, ceiling = top;
    for (size_t a = 0; a < v.size();) {
      if (a > 0 && v[a].band != v[a - 1].band) ceiling = bottom, right = left;
      size_t b = a;
      float x0 = kFar;
      for (; b < v.size() && v[b].hx == v[a].hx && v[b].band == v[a].band; ++b) x0 = std::min(x0, v[b].x0);
      const float x = std::max(v[a].hx, right + p_.gutter - x0);
      float y1 = ceiling;
      for (size_t k = a; k < b; ++k) {
        Item& i = v[k];
        i.x = x;
        i.y = under(i, x, std::max(i.hy, y1 + gap_ - i.y0));
        y1 = i.y + i.y1;
        right = std::max(right, x + i.x1);
      }
      bottom = std::max(bottom, y1);
      for (; a < b; ++a) v[a].gx = right + 0.5f * p_.gutter;
    }
  }

  static Rect around(std::span<const Item> v) noexcept {
    Rect r{kFar, kFar, -kFar, -kFar};
    for (const Item& i : v) unite(r, rectOf(i));
    return r;
  }

  float outputOf(const Item& i) const noexcept { return i.y + out_.places[i.box].outY; }

  // The Σ's height: its home while that is near the middle of what comes in, else as near as that allows; level with one of
  // the outputs if there is one (its cable is a straight line).
  void levelRow() {
    if (row_.user) return;
    float lo = kFar, hi = -kFar;
    auto each = [&](auto&& f) {
      for (const Item& i : s_.kids) f(outputOf(i));
      for (const Item& i : s_.users)
        if (boxes_[i.box].kind != IslandKind::Return) f(outputOf(i));
    };
    each([&](float y) { lo = std::min(lo, y), hi = std::max(hi, y); });
    range_ = hi > lo ? hi - lo : 0.0f;
    if (lo > hi) {  // sends only
      row_.sum = row_.fresh ? 0.0f : row_.hy;
      return;
    }
    const float mid = 0.5f * (lo + hi), a = mid - range_ * kRowPlay, b = mid + range_ * kRowPlay;
    const float want = row_.fresh ? mid : std::clamp(row_.hy, a, b);
    row_.sum = want;
    if (!row_.fresh && want == row_.hy) return;
    float best = kFar;
    each([&](float y) {
      if (y >= a && y <= b && std::fabs(y - want) < best) best = std::fabs(y - want), row_.sum = y;
    });
  }

  float rowBottom() const noexcept { return row_.sum - row_.inY + row_.h; }

  void place() {
    columns(s_.kids, -kFar, -kFar);
    levelRow();
    const float right = around(s_.kids).x1;
    columns(s_.returns, right, row_.user ? -kFar : rowBottom());
    busX_ = right + 0.5f * p_.gutter;
    if (row_.user) return;
    const float end = std::max(right, around(s_.returns).x1);
    row_.x = std::max(row_.hx, end + p_.gutter);
    clearRow();
  }

  // Up or down, whichever is less, until nothing is in its way.
  Rect letIn(size_t i) {
    const IslandLoose& l = loose_[i];
    const float x0 = row_.x + number(l.x0), x1 = row_.x + number(l.x1), y0 = row_.sum + number(l.y0), h = size(l.y1 - l.y0);
    float to[2] = {y0, y0};
    for (int down = 0; down < 2; ++down) {
      bool again = true;
      for (size_t n = 0; again && n <= s_.all.size(); ++n) {
        again = false;
        for (const Rect& r : s_.all) {
          if (!overlap({x0 - gap_, to[down] - gap_, x1 + gap_, to[down] + h + gap_}, r)) continue;
          to[down] = down != 0 ? r.y1 + gap_ : r.y0 - gap_ - h, again = true;
        }
      }
    }
    const float y = y0 - to[0] < to[1] - y0 ? to[0] : to[1];
    out_.loose[i] = y - y0;
    s_.all.push_back({x0, y, x1, y + h});  // (what comes after it keeps off it)
    return s_.all.back();
  }

  void clearRow() {
    bool again = row_.w > 0.0f;
    for (size_t n = 0; again && n <= s_.fixed.size(); ++n) {
      again = false;
      for (const Rect& o : s_.fixed)
        if (overlap(row_.rect(), o)) row_.x = o.x1 + p_.gutter, again = true;
    }
  }

  // ---- homes ------------------------------------------------------------------------------------------------------------

  void makeHomes(bool all, float label) {
    auto fresh = [](const std::vector<Item>& v) { return std::any_of(v.begin(), v.end(), [](const Item& i) { return i.fresh; }); };
    if (!row_.fresh && !fresh(s_.kids) && !fresh(s_.returns)) return;
    // The sends count as one column beside the others; they take more only when the rest is there.
    Rest rest{.w = row_.w + 2.0f * p_.pad + p_.gutter, .h = 2.0f * p_.pad + label, .least = row_.h + 2.0f * p_.pad + label};
    float sends = 0.0f;
    for (const Item& i : s_.returns) sends = std::max(sends, widthOf(i) + p_.gutter);
    rest.w += sends;
    homesFor(s_.kids, 0.0f, 0.0f, -kFar, -kFar, -kFar, rest);
    columns(s_.kids, -kFar, -kFar);
    levelRow();
    if (row_.fresh) row_.hy = row_.sum;
    Rect kids = around(s_.kids);
    if (s_.kids.empty()) kids = {0.0f, row_.sum, 0.0f, row_.sum};
    const float under = row_.user ? row_.hy - row_.inY + row_.h : rowBottom(), wall = s_.kids.empty() ? -kFar : kids.x1;
    rest.w += kids.x1 - kids.x0 + p_.gutter - sends;
    rest.h += under + gap_ - kids.y0, rest.least = std::max(rest.least, kids.y1 - kids.y0 + 2.0f * p_.pad + label);
    homesFor(s_.returns, s_.kids.empty() ? 0.0f : kids.x1 + p_.gutter, under + gap_, kids.y1, wall, row_.user ? -kFar : under, rest);
    if (row_.fresh) {
      columns(s_.returns, wall, under);
      const float fan = std::clamp(range_ * kFanIn, p_.gutter, p_.gutter * kFanInMax);
      row_.hx = std::ceil(std::max(kids.x1 + fan, around(s_.returns).x1 + p_.gutter));
    }
    row_.made = row_.fresh, row_.fresh = false;
    if (!all) return;
    // All of it is new: from the island's own corner.
    row_.x = row_.hx;
    Rect box = row_.rect();
    unite(box, kids);
    unite(box, around(s_.returns));
    const float dx = std::ceil(p_.pad - box.x0), dy = std::ceil(p_.pad + label - box.y0);
    for (std::vector<Item>* v : {&s_.kids, &s_.returns})
      for (Item& i : *v) i.hx += dx, i.hy += dy;
    row_.hx += dx, row_.hy += dy;
  }

  // Homes for those of `v` that have none. All: columns from (left, top), or higher up from `level` if that is under it (the
  // sends end level with the tracks). Some: each beside the one before it in the track order.
  void homesFor(std::vector<Item>& v, float left, float top, float level, float wallLeft, float wallTop, const Rest& rest) {
    if (v.empty()) return;
    if (std::all_of(v.begin(), v.end(), [](const Item& i) { return i.fresh; })) return firstHomes(v, left, top, level, rest);
    if (v.size() >= 3) {
      const float wide = 0.5f * kWide * middleWidth(v);  // (firstHomes' least)
      for (size_t i = 0; i < v.size(); ++i) {
        auto shares = [&](size_t k) { return !v[k].fresh && v[k].band == v[i].band; };
        v[i].wide = !v[i].fresh && widthOf(v[i]) > wide && !(i > 0 && shares(i - 1)) && !(i + 1 < v.size() && shares(i + 1));
      }
    }
    size_t next = 0;  // the first after i that has a home
    for (size_t i = 0; i < v.size(); ++i) {
      if (!v[i].fresh) continue;
      for (next = std::max(next, i + 1); next < v.size() && v[next].fresh;) ++next;
      homeAfter(v, i, next < v.size() ? &v[next] : nullptr, wallLeft, wallTop, rest);
    }
  }

  float seen(float w, float h, const Rest& r) const noexcept { return std::max((w + r.w) / p_.aspect, std::max(h + r.h, r.least)); }

  float middleWidth(std::span<const Item> v) {
    s_.widths.clear();
    for (const Item& i : v) s_.widths.push_back(widthOf(i));
    const auto mid = s_.widths.begin() + static_cast<std::ptrdiff_t>((s_.widths.size() - 1) / 2);
    std::nth_element(s_.widths.begin(), mid, s_.widths.end());
    return *mid;
  }

  // The least height that `k` columns hold `v` in, in order.
  float leastHeight(std::span<const Item> v, uint32_t k) const noexcept {
    float lo = 0.0f, hi = -gap_;
    for (const Item& i : v) lo = std::max(lo, heightOf(i)), hi += heightOf(i) + gap_;
    if (k <= 1) return hi;
    lo = std::max(lo, hi / static_cast<float>(k) - gap_);
    while (hi - lo > std::max(1.0f, 0.004f * hi)) {
      const float h = 0.5f * (lo + hi);
      uint32_t n = 1;
      float y = -gap_;
      for (const Item& i : v) {
        y += gap_ + heightOf(i);
        if (y > h) ++n, y = heightOf(i);
      }
      (n <= k ? hi : lo) = h;
    }
    return hi;
  }

  // Columns no higher than `h` from (left, top): how wide and high they come out. `write`: as homes (whole units, so that
  // what is computed from them later comes out no larger).
  Rect fill(std::span<Item> v, float h, float left, float top, bool write) const noexcept {
    Rect all{left, top, left, top};
    float x = left;
    for (size_t a = 0; a < v.size();) {
      float y = top, x0 = kFar, w = 0.0f;
      size_t b = a;
      for (; b < v.size() && (b == a || y + heightOf(v[b]) <= top + h); ++b) {
        const float hy = std::ceil(y - v[b].y0);
        if (write) v[b].hy = hy;
        all.y1 = std::max(all.y1, hy + v[b].y1);
        y = hy + v[b].y1 + gap_;
        x0 = std::min(x0, v[b].x0), w = std::max(w, v[b].x1);
      }
      const float hx = std::ceil(x - x0);
      for (; a < b; ++a)
        if (write) v[a].hx = hx;
      all.x1 = std::max(all.x1, hx + w);
      x = hx + w + p_.gutter;
    }
    return all;
  }

  // A band for each wide one and each run between them, that one in at most `k` columns.
  Rect runs(std::vector<Item>& v, uint32_t k, float left, float top, bool write) const noexcept {
    Rect all{left, top, left, top};
    float y = top;
    int32_t band = 0;
    for (size_t a = 0; a < v.size(); ++band) {
      size_t b = a;
      while (b < v.size() && !v[b].wide) ++b;
      if (b > a) {
        const std::span<Item> run(v.data() + a, b - a);
        unite(all, fill(run, leastHeight(run, k) + static_cast<float>(b - a), left, y, write));  // (+: whole units)
      } else {
        const float hy = std::ceil(y - v[b].y0);
        if (write) v[b].hx = std::ceil(left - v[b].x0), v[b].hy = hy;
        all.y1 = hy + v[b].y1;  // (its width does not count)
        ++b;
      }
      y = all.y1 + gap_;
      for (; a < b; ++a)
        if (write) v[a].band = band;
    }
    return all;
  }

  void firstHomes(std::vector<Item>& v, float left, float top, float level, const Rest& rest) {
    // The widest across the columns (one of them, two … all those far wider than the others), or all in columns: what shows it
    // largest. (The sends always in columns: their cables go up right of their own, past none of the others.)
    const float least = v.size() >= 3 && &v != &s_.returns ? 0.5f * kWide * middleWidth(v) : kFar;
    float widest = 0.0f, best = kFar, wide = kFar;
    for (const Item& i : v) widest = std::max(widest, widthOf(i));
    s_.limits.assign(1, kFar);
    if (widest > least) s_.limits.push_back(least);
    for (const Item& i : v)
      if (widthOf(i) > least && widthOf(i) < widest) s_.limits.push_back(widthOf(i));
    std::sort(s_.limits.begin(), s_.limits.end());
    s_.limits.erase(std::unique(s_.limits.begin(), s_.limits.end()), s_.limits.end());
    if (s_.limits.size() > kMostBands) s_.limits.erase(s_.limits.begin(), s_.limits.end() - kMostBands);
    uint32_t columns = 1;
    for (const float limit : s_.limits) {
      float across = 0.0f;  // the widest of those that are alone in their band
      for (Item& i : v)
        if ((i.wide = widthOf(i) > limit)) across = std::max(across, widthOf(i));
      const uint32_t k = columnsFor(v, across, rest);
      const Rect r = runs(v, k, 0.0f, 0.0f, false);
      const float score = seen(std::max(r.x1, across), r.y1, rest) * (limit < kFar ? 1.0f : kBandsWorth);
      if (score < best) best = score, wide = limit, columns = k;
    }
    for (Item& i : v) i.wide = widthOf(i) > wide;
    if (level > top) top = std::max(top, level - runs(v, columns, 0.0f, 0.0f, false).y1);
    runs(v, columns, left, top, true);
  }

  // In how many columns the runs between the bands stand; `across`: how wide the widest band is.
  uint32_t columnsFor(std::vector<Item>& v, float across, const Rest& rest) {
    // One column more at a time while height is what holds the picture small; then the fewest that show it (nearly) as large
    // as any number does.
    s_.scores.clear();
    float best = kFar;
    for (uint32_t k = 1; k <= v.size(); ++k) {
      const Rect r = runs(v, k, 0.0f, 0.0f, false);
      s_.scores.push_back(seen(r.x1, r.y1, rest));
      best = std::min(best, s_.scores.back());
      if ((r.x1 + rest.w) / p_.aspect >= std::max(r.y1 + rest.h, rest.least)) break;
    }
    uint32_t k = 1;
    while (s_.scores[k - 1] > best * (k == 1 ? kColumnsWorth : kColumnWorth)) ++k;
    // Beside each other they take no room where a wide one does already: what is around this island gets the height.
    for (Rect at = runs(v, k, 0.0f, 0.0f, false); across > 0.0f && k < v.size();) {
      const Rect more = runs(v, k + 1, 0.0f, 0.0f, false);
      if (more.x1 > across || more.y1 > 0.9f * at.y1) break;
      ++k, at = more;
    }
    return k;
  }

  // v[i] is new, all before it have homes, `next` is the first after it that has one. In home space throughout: what is
  // pushed at the moment does not count.
  void homeAfter(std::vector<Item>& v, size_t i, const Item* next, float wallLeft, float wallTop, const Rest& rest) {
    Item& it = v[i];
    auto at = [&it](const Item& o, float y) { it.band = o.band, it.hx = o.hx, it.hy = y; };
    if (i == 0) {  // before all others: at the first one's place, which makes room (at the same height the track order counts)
      at(*next, next->hy);
      if (next->wide) --it.band;
      return;
    }
    const Item& prev = v[i - 1];
    const float below = std::ceil(prev.hy + prev.y1 + gap_ - it.y0);
    if (next != nullptr) {
      const bool beside = next->band == prev.band && next->hx == prev.hx;
      if (beside || (prev.wide && !next->wide)) at(*next, std::min(below, next->hy));
      else at(prev, below);  // the end of a column with others after it: that one grows
      return;
    }
    // The last of all: under the one before it, or first of a new column. One far wider, or after such a one: a band.
    at(prev, below);
    if (prev.wide) return void(++it.band);
    const std::span<Item> old(v.data(), i);
    if (i >= 3 && &v != &s_.returns && widthOf(it) > kWide * middleWidth(old)) {
      float bottom = -kFar;
      for (const Item& o : old) bottom = std::max(bottom, o.hy + o.y1);
      it.wide = true, it.band = prev.band + 1, it.hx = v[0].hx, it.hy = std::ceil(bottom + gap_ - it.y0);
      return;
    }
    columns(old, wallLeft, wallTop);
    size_t run = i;
    while (run > 0 && v[run - 1].band == prev.band) --run;
    Rect all{kFar, kFar, -kFar, -kFar}, homes = all, last = all;
    for (size_t k = 0; k < i; ++k) {
      const Item& o = v[k];
      Rect r = rectOf(o);
      if (o.wide) r.x1 = r.x0;
      unite(all, r);
      if (k >= run) unite(last, r), unite(homes, {o.hx + o.x0, o.hy + o.y0, o.hx + o.x1, o.hy + o.y1});
    }
    // A new column as soon as it shows the song no smaller than going on down would (a second one: clearly not smaller).
    const float w = widthOf(it), h = heightOf(it), wide = std::max(all.x1, last.x1 + p_.gutter + w) - all.x0;
    const float down = seen(std::max(all.x1, prev.x + w) - all.x0, std::max(all.y1, prev.y + prev.y1 + gap_ + h) - all.y0, rest);
    const float worth = v[run].hx == prev.hx ? kColumnsWorth : 1.0f;
    if (wide > (down * p_.aspect - rest.w) / worth || seen(wide, std::max(all.y1, last.y0 + h) - all.y0, rest) >= down) return;
    it.hx = std::ceil(homes.x1 + p_.gutter - it.x0), it.hy = std::ceil(homes.y0 - it.y0);
  }

  void tellHomes(uint32_t self, const IslandBox& b) {
    for (const std::vector<Item>* v : {&s_.kids, &s_.returns})
      for (const Item& i : *v)
        if (i.fresh) out_.homes.push_back({i.box, false, {i.hx, i.hy, b.id, HomeBy::Arranger, i.band}});
    if (row_.made && self < boxes_.size()) out_.homes.push_back({self, true, {row_.hx, row_.hy, b.id, HomeBy::Arranger, 0}});
  }

  // ---- cables -----------------------------------------------------------------------------------------------------------

  // Each child's place is final: written out, with its cable's way to the Σ. `all` takes in the buses.
  void cables(Rect& all) {
    s_.all.clear();
    for (const std::vector<Item>* v : {&s_.kids, &s_.returns, &s_.users})
      for (const Item& i : *v) s_.all.push_back(rectOf(i));
    std::sort(s_.all.begin(), s_.all.end(), [](const Rect& a, const Rect& b) { return a.y0 != b.y0 ? a.y0 < b.y0 : a.x0 < b.x0; });
    if (s_.kids.empty()) busX_ = row_.x - 0.5f * p_.gutter;
    const float sum = row_.sum;
    // From the end of the buses into the Σ: only something the user has placed can be in the way.
    float up = -kFar, down = kFar;  // how far the last upright is free
    bool in = busX_ <= row_.x;
    for (const Rect& r : s_.fixed) {
      if (r.x0 < row_.x && r.x1 > busX_ && r.y0 < sum && r.y1 > sum) in = false;
      if (r.x0 < busX_ && r.x1 > busX_) r.y1 <= sum ? up = std::max(up, r.y1) : down = std::min(down, r.y0);
    }
    s_.buses.clear();
    for (const std::vector<Item>* v : {&s_.kids, &s_.returns, &s_.users})
      for (size_t a = 0; a < v->size();) {
        const float gx = (*v)[a].gx;
        size_t b = a;
        float mean = 0.0f;
        for (; b < v->size() && (*v)[b].gx == gx; ++b) mean += outputOf((*v)[b]);
        mean /= static_cast<float>(b - a);
        look(gx);
        bool trunk[2] = {false, false};  // over the Σ, under it
        for (size_t k = a; k < b; ++k) {
          const Item& i = (*v)[k];
          IslandPlace& at = out_.places[i.box];
          at.x = i.x, at.y = i.y;
          at.cableX = gx, at.cableY = sum;
          at.way = inTheWay(i) ? CableWay::Loose : way(outputOf(i), mean, gx, in, up, down, at.cableY);
          if (at.way == CableWay::Trunk) trunk[outputOf(i) > sum] = true;
          if (at.way == CableWay::Bus) all.y0 = std::min(all.y0, at.cableY), all.y1 = std::max(all.y1, at.cableY);
        }
        for (; a < b; ++a)  // one look for a column's cables on the same side
          if (CableWay& w = out_.places[(*v)[a].box].way; w == CableWay::Curve && trunk[outputOf((*v)[a]) > sum]) w = CableWay::Trunk;
      }
    // A cable that would cross a bus goes along it instead, and those of its column on the same side do as it does. (One that
    // joins a bus may make it longer: looked at again. None goes back to a way of its own.)
    for (bool again = !s_.buses.empty(); again;) {
      again = false;
      for (const std::vector<Item>* v : {&s_.kids, &s_.returns, &s_.users})
        for (size_t a = 0, b = 0; a < v->size(); a = b) {
          bool cross[2] = {false, false};
          for (b = a; b < v->size() && (*v)[b].gx == (*v)[a].gx; ++b) cross[outputOf((*v)[b]) > sum] |= crossesBus((*v)[b]);
          for (size_t k = a; k < b; ++k)
            if (cross[outputOf((*v)[k]) > sum]) again |= joinBus((*v)[k]);
        }
    }
  }

  // How far left bus `u` begins.
  float busFrom(float u) const noexcept {
    float x = kFar;
    for (const std::vector<Item>* v : {&s_.kids, &s_.returns, &s_.users})
      for (const Item& i : *v)
        if (const IslandPlace& at = out_.places[i.box]; at.way == CableWay::Bus && at.cableY == u) x = std::min(x, i.gx);
    return x;
  }
  // The height at `x` of the curve from (gx, y) into the Σ, as it is drawn (IslandCable::handle). It goes right all the way.
  float curveAt(float gx, float y, float x) const noexcept {
    const float dx = row_.x - gx, h = std::max(80.0f, 0.55f * dx), to = x - gx;
    float a = 0.0f, b = 1.0f, t = 0.5f;
    for (int k = 0; k < 16; ++k, t = 0.5f * (a + b)) {
      const float n = 1.0f - t, at = 3.0f * n * n * t * h + 3.0f * n * t * t * (dx - h) + t * t * t * dx;
      (at < to ? a : b) = t;
    }
    const float n = 1.0f - t, c = n * n * n + 3.0f * n * n * t;
    return c * y + (1.0f - c) * row_.sum;
  }
  bool crossesBus(const Item& i) const noexcept {
    const CableWay w = out_.places[i.box].way;
    const float sum = row_.sum, y = outputOf(i), gx = i.gx;
    if ((w != CableWay::Curve && w != CableWay::Trunk) || gx >= busX_) return false;
    const float end = w == CableWay::Curve ? curveAt(gx, y, busX_) : sum;
    for (const float u : s_.buses) {
      if ((u > sum) != (y > sum) || u == sum) continue;
      const float from = busFrom(u);
      if (from >= busX_) continue;
      if (w == CableWay::Trunk) {
        if (std::fabs(u - sum) < std::fabs(y - sum) && gx > from) return true;
        continue;
      }
      // Its run, its upright: close to the Σ they may run together.
      if ((curveAt(gx, y, std::max(gx, from)) - u) * (end - u) < 0.0f) return true;
      const float off = std::fabs(end - sum);
      if (off < std::fabs(u - sum) && off > std::max(kStep, kTogether * std::min(std::fabs(u - sum), std::fabs(y - sum)))) return true;
    }
    if (w == CableWay::Curve)  // what goes up or down to a bus on the way there
      for (const std::vector<Item>* v : {&s_.kids, &s_.returns, &s_.users})
        for (const Item& o : *v) {
          const IslandPlace& at = out_.places[o.box];
          if (at.way != CableWay::Bus || o.gx <= gx || o.gx >= busX_) continue;
          const float here = curveAt(gx, y, o.gx);
          if ((outputOf(o) - here) * (at.cableY - here) < 0.0f) return true;
        }
    return false;
  }
  // Up or down its gutter to the first bus on the way to the Σ, else to the Σ's height. Whether that is another way than it had.
  bool joinBus(const Item& i) {
    IslandPlace& at = out_.places[i.box];
    if (at.way != CableWay::Curve && at.way != CableWay::Trunk) return false;
    const float sum = row_.sum, y = outputOf(i);
    float far = 0.0f, level = sum;
    for (const float u : s_.buses) {
      const float off = std::fabs(u - sum);
      if ((u > sum) != (y > sum) || off >= std::fabs(y - sum) || off <= far) continue;
      if (std::any_of(s_.all.begin(), s_.all.end(), [&](const Rect& r) { return r.x1 > i.gx && r.x0 < busX_ && r.y0 < u + 0.25f * kMinLevel && r.y1 > u - 0.25f * kMinLevel; })) continue;
      far = off, level = u;
    }
    const CableWay was = std::exchange(at.way, far > 0.0f ? CableWay::Bus : CableWay::Trunk);
    at.cableY = level;
    return at.way != was;
  }

  // Between an island and its gutter: only with places of the user's.
  bool inTheWay(const Item& i) const noexcept {
    if (s_.fixed.empty()) return false;
    const float x = i.x + i.x1, y = outputOf(i);
    return std::any_of(s_.all.begin(), s_.all.end(), [&](const Rect& r) { return r.x0 < i.gx && r.x1 > x && r.y0 < y && r.y1 > y; });
  }

  // What is right of the gutter at `gx`: what stands on it, what lies before the Σ, whether the Σ's height is free from here,
  // the free heights up to the end of the buses.
  void look(float gx) {
    s_.cross.clear(), s_.ahead.clear(), s_.levels.clear();
    direct_ = gx <= row_.x;
    float end = -kFar;
    for (const Rect& r : s_.all) {
      if (r.x1 <= gx) continue;
      if (r.x0 < gx) s_.cross.push_back(r);
      if (r.x0 < row_.x) {
        s_.ahead.push_back(r);
        if (r.y0 < row_.sum && r.y1 > row_.sum) direct_ = false;
      }
      if (r.x0 < busX_) {
        if (r.y0 > end) s_.levels.push_back({0.0f, end, 0.0f, r.y0});
        end = std::max(end, r.y1);
      }
    }
    s_.levels.push_back({0.0f, end, 0.0f, kFar});
  }

  CableWay way(float y, float mean, float gx, bool in, float up, float down, float& level) {
    const float sum = row_.sum;
    float lo = -kFar, hi = kFar;  // how far the gutter is free from here
    for (const Rect& r : s_.cross) {
      if (r.y1 <= y) lo = std::max(lo, r.y1);
      else if (r.y0 >= y) hi = std::min(hi, r.y0);
      else return CableWay::Loose;
    }
    if (direct_ && sum > lo && sum < hi) {
      const float a = std::min(y, sum), b = std::max(y, sum);
      if (b - a > kSteep * (row_.x - gx)) return CableWay::Trunk;
      for (const Rect& r : s_.ahead)
        if (r.y0 < b && r.y1 > a) return CableWay::Trunk;
      return CableWay::Curve;
    }
    if (!in || gx > busX_) return CableWay::Loose;
    // A height another cable's bus has, if one can be reached (one bus for all, where there can be); else the nearest.
    float best = kFar, bus = kFar, fresh = 0.0f;
    for (const Rect& f : s_.levels) {
      if (f.y1 - f.y0 < kMinLevel) continue;
      const float m = std::min(std::max(0.5f * gap_, 0.5f * kMinLevel), 0.5f * (f.y1 - f.y0));
      const float a = std::max({f.y0 + m, lo, up}), b = std::min({f.y1 - m, hi, down});
      if (a > b) continue;
      for (const float u : s_.buses)
        if (u >= a && u <= b && std::fabs(u - y) + std::fabs(u - sum) < bus) bus = std::fabs(u - y) + std::fabs(u - sum), level = u;
      const float at = std::clamp(sum, a, b), far = std::fabs(at - mean) + std::fabs(at - sum);
      if (far < best) best = far, fresh = at;
    }
    if (bus < kFar) return CableWay::Bus;
    if (best == kFar) return CableWay::Loose;
    s_.buses.push_back(level = fresh);
    return CableWay::Bus;
  }

  std::span<const IslandBox> boxes_;
  std::span<const IslandLoose> loose_;
  IslandArrangeParams p_, all_;  // (pad, gutter: the island's at hand; every island's)
  IslandArrangement& out_;
  IslandArrangement::Scratch& s_;
  uint32_t root_;
  // The island at hand.
  Row row_;
  float gap_ = 0.0f, busX_ = 0.0f, range_ = 0.0f;
  bool direct_ = false;
};

}  // namespace

void arrangeIslands(std::span<const IslandBox> boxes, const IslandArrangeParams& params, IslandArrangement& out, std::span<const IslandLoose> loose) {
  Arranger(boxes, params, out, loose).run();
}

}  // namespace pq::views::project_patch
