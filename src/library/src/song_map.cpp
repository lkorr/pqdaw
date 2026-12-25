// Where the songs lie (SS.1): pq/library/song_map.h.

#include "pq/library/song_map.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <utility>

#include <nlohmann/json.hpp>

#include "key_util.h"
#include "win_util.h"

namespace pq::library {

namespace {

constexpr uint32_t kNone = SongMap::kNone;
constexpr float kFresh = 1e9f;  // sized, not placed yet
constexpr float kLying = -0.05f;  // boxes that touch do not lie on each other, whatever the rounding
constexpr double kTurn = 6.283185307179586;
constexpr double kWide = 1.4142135623730951;  // grown grounds are wider than tall, 2 : 1, as the circuit is over a whole window

uint64_t mixed(uint64_t h) noexcept {
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdull;
  h ^= h >> 33;
  h *= 0xc4ceb9fe1a85ec53ull;
  return h ^ (h >> 33);
}
uint64_t seedOf(const TagKey& k) {
  uint64_t h = 0xcbf29ce484222325ull;
  if (k.hasFileId()) for (const uint8_t b : k.fileId) h = (h ^ b) * 0x100000001b3ull;
  else for (const char c : foldedPathKey(k.path)) h = (h ^ static_cast<uint8_t>(c)) * 0x100000001b3ull;
  return mixed(h ^ k.volume);
}
double part(uint64_t seed, uint32_t n) noexcept {  // the n-th number of a seed, 0 … 1
  return static_cast<double>(mixed(seed + 0x9e3779b97f4a7c15ull * (n + 1)) >> 11) * 0x1p-53;
}

// A name as bytes that compare as the names do.
std::string sortKey(const std::string& name) {
  const std::wstring w = detail::toWide(name);
  constexpr DWORD kHow = LCMAP_SORTKEY | NORM_IGNORECASE | SORT_DIGITSASNUMBERS;
  std::string key;
  if (w.empty()) return key;
  const int n = LCMapStringEx(LOCALE_NAME_USER_DEFAULT, kHow, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr, 0);
  key.resize(static_cast<size_t>(std::max(n, 0)));
  if (n > 0) (void)LCMapStringEx(LOCALE_NAME_USER_DEFAULT, kHow, w.data(), static_cast<int>(w.size()), reinterpret_cast<LPWSTR>(key.data()), n, nullptr, nullptr, 0);
  return key;
}

std::vector<uint32_t> ordered(std::span<const SongItem> all, std::span<const uint32_t> which, bool byDate) {
  struct Row {
    std::string name;
    uint32_t item;
  };
  std::vector<Row> rows;
  rows.reserve(which.size());
  for (const uint32_t i : which) rows.push_back({sortKey(all[i].name), i});
  std::sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) {
    const SongItem &x = all[a.item], &y = all[b.item];
    if (const bool fx = x.kind == SongKind::Folder, fy = y.kind == SongKind::Folder; fx != fy) return fx;
    if (byDate && x.changed != y.changed) return x.changed > y.changed;
    if (const int c = a.name.compare(b.name); c != 0) return c < 0;
    if (x.changed != y.changed) return x.changed > y.changed;
    if (x.created != y.created) return x.created < y.created;
    if (x.key.fileId != y.key.fileId) return x.key.fileId < y.key.fileId;
    return x.key.path < y.key.path;
  });
  std::vector<uint32_t> out;
  out.reserve(rows.size());
  for (const Row& r : rows) out.push_back(r.item);
  return out;
}

struct Month {
  int year = 0, month = 0, day = 0;
};
Month monthOf(int64_t filetime) {
  FILETIME ft{static_cast<DWORD>(static_cast<uint64_t>(filetime)), static_cast<DWORD>(static_cast<uint64_t>(filetime) >> 32)};
  SYSTEMTIME utc{}, own{};
  if (filetime <= 0 || !FileTimeToSystemTime(&ft, &utc)) return {};
  if (!SystemTimeToTzSpecificLocalTime(nullptr, &utc, &own)) own = utc;
  return {own.wYear, own.wMonth, own.wDay};
}

std::string headingOf(Month m, bool months) {
  static constexpr const char* kNames[] = {"January", "February", "March", "April", "May", "June",
                                           "July", "August", "September", "October", "November", "December"};
  if (m.year == 0) return "No date";
  return months ? std::string(kNames[std::clamp(m.month, 1, 12) - 1]) + " " + std::to_string(m.year) : std::to_string(m.year);
}

float headingW(const std::string& text) { return 0.56f * SongMap::kHeadingH * static_cast<float>(text.size()); }

}  // namespace

std::string songDay(int64_t filetime) {
  const Month m = monthOf(filetime);
  return m.year == 0 ? std::string() : std::to_string(m.day) + " " + headingOf(m, true);
}

std::vector<uint32_t> songsByName(std::span<const SongItem> all, std::span<const uint32_t> which) { return ordered(all, which, false); }
std::vector<uint32_t> songsByDate(std::span<const SongItem> all, std::span<const uint32_t> which) { return ordered(all, which, true); }

// ---- What lies on a folder's ground, by squares ---------------------------------------------------------------------

class SongMap::Ground {
public:
  Ground() : squares_(kAcross * kAcross, -1) {}
  void put(const SongBox& b) {
    const auto n = static_cast<int32_t>(boxes_.size());
    boxes_.push_back(b);
    area_ += (double{b.w} + kGap) * (double{b.h} + kGap);
    const Squares q = squares(b, 0.0f);
    for (int y = q.y0; y <= q.y1; ++y)
      for (int x = q.x0; x <= q.x1; ++x) {
        int32_t& first = squares_[static_cast<size_t>(y * kAcross + x)];
        chain_.push_back({n, first});
        first = static_cast<int32_t>(chain_.size() - 1);
      }
  }
  double area() const noexcept { return area_; }

  // One of those `b` lies on or is nearer to than `gap`; null: it has room.
  const SongBox* on(const SongBox& b, float gap) const {
    const Squares q = squares(b, gap);
    for (int y = q.y0; y <= q.y1; ++y)
      for (int x = q.x0; x <= q.x1; ++x)
        for (int32_t k = squares_[static_cast<size_t>(y * kAcross + x)]; k >= 0; k = chain_[static_cast<size_t>(k)].next)
          if (const SongBox& c = boxes_[static_cast<size_t>(chain_[static_cast<size_t>(k)].box)]; !apart(c, b, gap)) return &c;
    return nullptr;
  }

  // Out from (cx, cy) in kWays directions, the first at `turn` (0 … 1): of the first free spot on each the one that is the least far out.
  // On its way it leaves each box it meets at that box's edge, so a way costs as many steps as there are islands on it.
  SongBox spot(SongBox b, float gap, double cx, double cy, double from, double turn, double wide) const {
    constexpr int kWays = 32;
    SongBox best = b;
    double least = 1e30;
    for (int k = 0; k < kWays; ++k) {
      const double a = kTurn * (turn + static_cast<double>(k) / kWays), dx = wide * std::cos(a), dy = std::sin(a) / wide;
      for (double r = from; r < least;) {
        b.x = static_cast<float>(cx + r * dx);
        b.y = static_cast<float>(cy + r * dy);
        const SongBox* lies = on(b, gap);
        if (lies == nullptr) {
          best = b;
          least = r;
          break;
        }
        const double hx = 0.5 * (double{lies->w} + b.w) + gap, hy = 0.5 * (double{lies->h} + b.h) + gap;
        const double tx = std::fabs(dx) < 1e-9 ? 1e30 : (lies->x + (dx > 0.0 ? hx : -hx) - b.x) / dx;
        const double ty = std::fabs(dy) < 1e-9 ? 1e30 : (lies->y + (dy > 0.0 ? hy : -hy) - b.y) / dy;
        r += std::max(std::min(tx, ty), 0.0) + 0.02;
      }
    }
    return best;
  }
  SongBox nearest(const SongBox& b, double turn) const { return spot(b, kGap, b.x, b.y, 0.0, turn, 1.0); }

private:
  static constexpr float kSquare = 128.0f;
  static constexpr int kAcross = 128;  // squares; what lies further out than those (8,000 units) shares the outermost
  struct Squares {
    int x0, y0, x1, y1;
  };
  static int square(float v) noexcept {
    return static_cast<int>(std::clamp(std::floor(v / kSquare) + 0.5f * kAcross, 0.0f, static_cast<float>(kAcross - 1)));
  }
  static Squares squares(const SongBox& b, float gap) noexcept {
    return {square(b.x - 0.5f * b.w - gap), square(b.y - 0.5f * b.h - gap), square(b.x + 0.5f * b.w + gap), square(b.y + 0.5f * b.h + gap)};
  }
  struct Link {
    int32_t box, next;
  };

  std::vector<SongBox> boxes_;
  std::vector<int32_t> squares_;  // the first link of each
  std::vector<Link> chain_;
  double area_ = 0.0;
};

// ---- Items ----------------------------------------------------------------------------------------------------------

uint32_t SongMap::add(SongItem item) {
  const auto i = static_cast<uint32_t>(items_.size());
  if (item.key.hasFileId()) byId_[{item.key.volume, item.key.fileId}] = i;
  if (!item.key.path.empty()) byPath_[foldedPathKey(item.key.path)] = i;
  items_.push_back(std::move(item));
  return i;
}

uint32_t SongMap::byKey(const TagKey& key) const {
  if (!key.hasFileId()) return kNone;
  const auto it = byId_.find({key.volume, key.fileId});
  return it == byId_.end() ? kNone : it->second;
}

uint32_t SongMap::find(const std::string& path) const {
  const auto it = byPath_.find(foldedPathKey(path));
  return it == byPath_.end() ? kNone : it->second;
}

void SongMap::rebuildMaps() {
  byId_.clear();
  byPath_.clear();
  // Of two with one path the one that is here has it: the other was renamed or is gone.
  for (const bool here : {false, true})
    for (uint32_t i = 0; i < items_.size(); ++i) {
      const TagKey& k = items_[i].key;
      if (items_[i].here != here) continue;
      if (k.hasFileId()) byId_[{k.volume, k.fileId}] = i;
      if (!k.path.empty()) byPath_[foldedPathKey(k.path)] = i;
    }
}

// Which items each folder holds, what is shown of them and how many songs that is.
void SongMap::recount() {
  for (SongItem& it : items_) {
    it.items.clear();
    it.shown = false;
    it.songs = 0;
  }
  for (uint32_t i = 0; i < items_.size(); ++i)
    if (items_[i].here && items_[i].parent != kNone) items_[items_[i].parent].items.push_back(i);
  if (root_ == kNone) return;
  struct Count {
    std::vector<SongItem>& all;
    bool sets;
    uint32_t operator()(uint32_t i) const {
      SongItem& it = all[i];
      if (it.kind != SongKind::Folder) {
        it.shown = it.kind == SongKind::Song || sets;
        return it.songs = it.shown ? 1u : 0u;
      }
      uint32_t n = 0;
      bool any = it.items.empty();
      for (const uint32_t c : it.items) {
        n += (*this)(c);
        any = any || all[c].shown;
      }
      it.shown = any;
      return it.songs = n;
    }
  };
  (void)Count{items_, liveSets_}(root_);
  items_[root_].shown = true;
}

void SongMap::size(uint32_t i) {
  SongItem& it = items_[i];
  if (it.kind != SongKind::Folder) {
    const double s = std::clamp(0.8 + 0.22 * std::log10(std::max<double>(static_cast<double>(it.key.size), 1.0) / 20000.0), 0.75, 1.5);
    const double wide = 0.92 + 0.18 * part(seedOf(it.key), 0);
    it.mine.w = static_cast<float>(kSongW * s * wide);
    it.mine.h = static_cast<float>(kSongH * s / wide);
    return;
  }
  const SongBox in = bounds(i);
  if (in.w <= 0.0f) {
    it.mine.w = 1.3f * kSongW;
    it.mine.h = 1.1f * kSongH;
    return;
  }
  const double w = kSongW * std::clamp(1.4 * std::pow(static_cast<double>(std::max(it.songs, 1u)), 0.25), 1.5, 10.0);
  const double tall = std::clamp((double{in.h} + 40.0) / (double{in.w} + 40.0), 0.4, 1.2);  // (+ the ground's margin)
  const double k = std::sqrt(0.62 / std::max(tall, 0.62));  // a tall one gets no more ground than a wide one
  it.mine.w = static_cast<float>(w * k);
  it.mine.h = static_cast<float>(w * k * tall);
}

SongBox SongMap::bounds(uint32_t folder) const {
  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
  const auto add = [&](float l, float t, float r, float b) {
    x0 = std::min(x0, l);
    y0 = std::min(y0, t);
    x1 = std::max(x1, r);
    y1 = std::max(y1, b);
  };
  for (const uint32_t c : items_[folder].items)
    if (const SongItem& it = items_[c]; it.shown && it.now.w > 0.0f)
      add(it.now.x - 0.5f * it.now.w, it.now.y - 0.5f * it.now.h, it.now.x + 0.5f * it.now.w, it.now.y + 0.5f * it.now.h);
  if (x1 < x0) return {};
  for (const SongHeading& h : items_[folder].headings) add(h.x, h.y - 0.6f * kHeadingH, h.x + headingW(h.text), h.y + 0.6f * kHeadingH);
  return {0.5f * (x0 + x1), 0.5f * (y0 + y1), x1 - x0, y1 - y0};
}

// ---- Places ---------------------------------------------------------------------------------------------------------

// A spot for each of `fresh`, the oldest first, among what has one already. now: the Shuffle's places, else My Places.
void SongMap::grow(uint32_t folder, std::span<const uint32_t> fresh, bool now, uint64_t seed) {
  Ground ground;
  for (const uint32_t i : fresh)
    if (SongItem& it = items_[i]; now) it.now = {};
    else it.mine.x = it.mine.y = kFresh;
  for (const uint32_t c : items_[folder].items)
    if (const SongBox& b = now ? items_[c].now : items_[c].mine; b.w > 0.0f && b.x != kFresh) ground.put(b);
  std::vector<std::pair<uint64_t, uint32_t>> order;
  order.reserve(fresh.size());
  for (const uint32_t i : fresh) order.push_back({seedOf(items_[i].key) ^ seed, i});
  std::sort(order.begin(), order.end(), [&](const auto& a, const auto& b) {
    const SongItem &x = items_[a.second], &y = items_[b.second];
    if (seed != 0) return mixed(a.first) < mixed(b.first);
    if (x.created != y.created) return x.created < y.created;
    return a.first != b.first ? a.first < b.first : x.key.path < y.key.path;
  });
  for (const auto& [own, i] : order) {
    SongItem& it = items_[i];
    SongBox b = it.mine;
    b.x = b.y = 0.0f;
    const auto gap = static_cast<float>(kGap + 9.0 * part(own, 1));
    b = ground.spot(b, gap, 0.0, 0.0, 0.55 * std::sqrt(ground.area() / 3.14159265), part(own, 2), kWide);  // (further in all is covered)
    ground.put(b);
    (now ? it.now : it.mine) = b;
  }
}

// In rows, read as a page is: left to right, the first at the top left; each island keeps its size, stands a little above or below its row
// and the rows begin a little apart, so it does not become a table. By date a new month or year begins with its heading, in the
// same row if all of it has room there.
void SongMap::rows(uint32_t folder) {
  SongItem& f = items_[folder];
  f.headings.clear();
  std::vector<uint32_t> shown;
  for (const uint32_t c : f.items)
    if (items_[c].shown) shown.push_back(c);
    else items_[c].now = items_[c].mine;
  if (shown.empty()) return;
  const bool byDate = f.arrange == SongArrange::Date;
  shown = ordered(items_, shown, byDate);

  // Runs: the folders, then the songs, those by date in months or years where each has enough of them.
  struct Run {
    size_t from = 0, to = 0;
    std::string heading;
  };
  std::vector<Run> runs;
  size_t songs = 0;
  while (songs < shown.size() && items_[shown[songs]].kind == SongKind::Folder) ++songs;
  if (songs > 0) runs.push_back({0, songs, {}});
  if (songs < shown.size()) {
    std::vector<Month> when(shown.size());
    size_t months = 0, years = 0;
    if (byDate)
      for (size_t i = songs; i < shown.size(); ++i) {
        when[i] = monthOf(items_[shown[i]].changed);
        const bool first = i == songs;
        if (first || when[i].year != when[i - 1].year) ++years;
        if (first || when[i].year != when[i - 1].year || when[i].month != when[i - 1].month) ++months;
      }
    const size_t n = shown.size() - songs;
    const bool byMonth = months > 1 && months <= 24 && n >= 3 * months, byYear = !byMonth && years > 1 && n >= 2 * years;
    for (size_t i = songs; i < shown.size(); ++i) {
      const bool begins = i == songs || (byMonth && (when[i].year != when[i - 1].year || when[i].month != when[i - 1].month)) ||
                          (byYear && when[i].year != when[i - 1].year);
      if (begins) runs.push_back({i, i, byMonth || byYear ? headingOf(when[i], byMonth) : std::string()});
      runs.back().to = i + 1;
    }
  }

  float area = 0.0f, widest = 0.0f;
  for (const uint32_t c : shown) {
    area += (items_[c].mine.w + 1.5f * kGap) * (items_[c].mine.h + 1.5f * kGap);
    widest = std::max(widest, items_[c].mine.w);
  }
  float across = std::max(widest, std::sqrt(1.7f * area));
  constexpr float kApart = 34.0f, kLift = 3.5f;  // between two months in one row; how far an island stands off its row
  for (int round = 0; round < 3; ++round) {
    f.headings.clear();
    float x = 0.0f, top = 0.0f, tall = 0.0f, right = 0.0f;
    size_t row = 0;  // its first island in `order`
    std::vector<std::pair<uint32_t, float>> line;  // the row's islands and their left ends
    bool headed = false;
    size_t heads = 0;
    const auto endRow = [&] {
      if (line.empty()) return;
      const float strip = headed ? 1.7f * kHeadingH : 0.0f;
      const float mid = top + strip + kLift + 0.5f * tall;
      for (const auto& [c, left] : line) {
        SongItem& it = items_[c];
        const double off = 2.0 * part(seedOf(it.key), 3) - 1.0;
        it.now = {left + 0.5f * it.mine.w, mid + static_cast<float>(off) * (kLift + 0.3f * (tall - it.mine.h)), it.mine.w, it.mine.h};
        right = std::max(right, left + it.mine.w);
      }
      for (; heads < f.headings.size(); ++heads) f.headings[heads].y = top + 0.5f * kHeadingH;
      top += strip + tall + 2.0f * kLift + kGap;
      line.clear();
      headed = false;
      tall = 0.0f;
      ++row;
    };
    const auto begin = [&] { x = static_cast<float>(0.16 * kSongW * part(row * 2654435761u + 17u, 4)); };
    begin();
    for (const Run& run : runs) {
      float all = 0.0f;
      for (size_t i = run.from; i < run.to; ++i) all += items_[shown[i]].mine.w + 1.5f * kGap;
      all = std::max(all, run.heading.empty() ? 0.0f : headingW(run.heading));
      if (!line.empty()) {
        if (!run.heading.empty() && headed && x + kApart + all <= across) x += kApart;
        else {
          endRow();
          begin();
        }
      }
      if (!run.heading.empty()) {
        f.headings.push_back({x, 0.0f, run.heading});
        headed = true;
      }
      for (size_t i = run.from; i < run.to; ++i) {
        const SongItem& it = items_[shown[i]];
        if (!line.empty() && x + it.mine.w > across && i > run.from) {
          endRow();
          begin();
        }
        line.push_back({shown[i], x});
        tall = std::max(tall, it.mine.h);
        x += it.mine.w + kGap + static_cast<float>(kGap * part(seedOf(it.key), 5));
      }
      if (!run.heading.empty()) x = std::max(x, f.headings.back().x + headingW(run.heading));
    }
    endRow();
    const float shape = right / std::max(top, 1.0f);
    if (shape > 1.25f || right >= 1e6f) break;  // breaks make it tall: wider rows, then
    across *= std::sqrt(1.6f / std::max(shape, 0.1f));
  }
  const SongBox b = bounds(folder);
  for (const uint32_t c : shown) {
    items_[c].now.x -= b.x;
    items_[c].now.y -= b.y;
  }
  for (SongHeading& h : f.headings) {
    h.x -= b.x;
    h.y -= b.y;
  }
}

// `now` of everything in the folder, from how it is arranged.
void SongMap::lay(uint32_t folder) {
  SongItem& f = items_[folder];
  if (f.arrange == SongArrange::Name || f.arrange == SongArrange::Date) return rows(folder);
  f.headings.clear();
  if (f.arrange == SongArrange::Mine) {
    for (const uint32_t c : f.items) items_[c].now = items_[c].mine;
    return;
  }
  std::vector<uint32_t> fresh;
  for (const uint32_t c : f.items)
    if (items_[c].now.w <= 0.0f) fresh.push_back(c);
  if (!fresh.empty()) grow(folder, fresh, true, 0);
}

// Whatever lies on another in My Places gets the nearest free spot; `held` stay, then those put by hand, then the rest in their order.
void SongMap::clear(uint32_t folder, std::span<const uint32_t> held) {
  const std::vector<uint32_t>& in = items_[folder].items;
  std::vector<uint8_t> rank(items_.size(), 2);
  for (const uint32_t c : in)
    if (items_[c].byHand) rank[c] = 1;
  for (const uint32_t c : held) rank[c] = 0;
  Ground ground;
  for (uint8_t r = 0; r < 3; ++r)
    for (const uint32_t c : in) {
      SongItem& it = items_[c];
      if (rank[c] != r || it.mine.w <= 0.0f) continue;
      if (r > 0 && ground.on(it.mine, kLying) != nullptr) it.mine = ground.nearest(it.mine, part(seedOf(it.key), 2));
      ground.put(it.mine);
    }
}

// ---- A scan ---------------------------------------------------------------------------------------------------------

bool SongMap::follow(const SongTree& tree) {
  if (!tree.found()) return false;
  const size_t n = tree.nodes.size(), known = items_.size();
  std::vector<uint32_t> of(n, kNone);
  std::vector<uint8_t> seen(known, 0);
  const auto keyOf = [](const SongNode& s) { return TagKey{s.volume, s.fileId, s.path, s.bytes}; };
  // By id first, for all of them: a song that was renamed is that song, even if another has its old name now.
  for (size_t i = 0; i < n; ++i)
    if (const uint32_t k = byKey(keyOf(tree.nodes[i])); k != kNone && seen[k] == 0) seen[of[i] = k] = 1;
  bool changed = false, linked = false, moved = false;
  for (size_t i = 0; i < n; ++i) {
    if (of[i] != kNone) continue;
    if (const uint32_t k = find(tree.nodes[i].path); k < known && seen[k] == 0) seen[of[i] = k] = 1;
  }
  std::vector<uint8_t> returned(items_.size() + n, 0);
  for (size_t i = 0; i < n; ++i) {
    const SongNode& s = tree.nodes[i];
    if (of[i] == kNone) {
      SongItem it;
      it.key = keyOf(s);
      it.kind = s.kind;
      of[i] = add(std::move(it));
    }
    SongItem& it = items_[of[i]];
    const TagKey key = keyOf(s);
    if (it.key.path != key.path || it.key.fileId != key.fileId || it.key.volume != key.volume) moved = true;
    if (it.name != s.name || it.kind != s.kind || it.changed != s.changed || it.created != s.created || it.key.size != key.size || it.read != s.read) changed = true;
    it.key = key;
    it.name = s.name;
    it.kind = s.kind;
    it.read = s.read;
    it.created = s.created;
    it.changed = s.changed;
    if (!it.here) {
      it.here = true;
      linked = true;
      returned[of[i]] = it.mine.w > 0.0f;
    }
    if (i == 0) continue;  // (its place in the folder above, which may be the songs folder again some day, stays)
    if (const uint32_t in = of[s.parent]; it.parent != in) {
      it.parent = in;
      it.byHand = false;
      it.mine = it.now = {};
      linked = true;
    }
  }
  seen.resize(items_.size(), 1);
  // The folders above the songs folder are not read. Should one of them lie in it now, it is not above it any more.
  for (uint32_t p = items_[of[0]].parent; p != kNone; p = items_[p].parent)
    if (seen[p] != 0) {
      items_[of[0]].parent = kNone;
      break;
    }
  // Gone: what lay in a folder that was read and is not there now.
  if (tree.whole)
    for (uint32_t i = 0; i < known; ++i) {
      if (!items_[i].here || seen[i] != 0) continue;
      uint32_t p = items_[i].parent;
      while (p != kNone && seen[p] == 0) p = items_[p].parent;
      if (p == kNone || !items_[p].read) continue;
      items_[i].here = false;
      linked = true;
    }
  if (root_ != of[0]) {
    root_ = of[0];
    linked = true;
  }
  if (moved) rebuildMaps();
  if (!changed && !linked && !moved) return false;
  recount();
  for (size_t i = n; i-- > 0;) {  // what is in a folder before the folder: its size follows from its ground
    if (tree.nodes[i].kind != SongKind::Folder) continue;
    std::vector<uint32_t> fresh;
    bool back = false;
    for (const uint32_t c : items_[of[i]].items) {
      if (items_[c].mine.w <= 0.0f) {
        size(c);
        fresh.push_back(c);
      } else if (returned[c] != 0) {
        back = true;
      }
    }
    if (!fresh.empty()) grow(of[i], fresh, false, 0);
    if (back) clear(of[i], {});
    lay(of[i]);
  }
  ++version_;
  return true;
}

bool SongMap::rootAt(const std::string& path) {
  root_ = find(path);
  if (root_ != kNone && (items_[root_].kind != SongKind::Folder || !items_[root_].here)) root_ = kNone;
  recount();
  for (uint32_t i = 0; i < items_.size(); ++i)
    if (items_[i].kind == SongKind::Folder && items_[i].here) lay(i);
  ++version_;
  return root_ != kNone;
}

void SongMap::showLiveSets(bool on) {
  if (liveSets_ == on) return;
  liveSets_ = on;
  recount();
  for (uint32_t i = 0; i < items_.size(); ++i)
    if (items_[i].arrange == SongArrange::Name || items_[i].arrange == SongArrange::Date) lay(i);
  ++version_;
}

// ---- By hand --------------------------------------------------------------------------------------------------------

std::vector<SongMap::Put> SongMap::tryMove(uint32_t i, float x, float y) const {
  const SongItem& it = items_[i];
  std::vector<Put> out;
  if (it.parent == kNone || i == root_) return out;
  const SongItem& f = items_[it.parent];
  const bool sorted = f.arrange == SongArrange::Name || f.arrange == SongArrange::Date;  // (those not shown have no place in the order)
  std::vector<Put> rest;
  rest.reserve(f.items.size());
  for (const uint32_t c : f.items)
    if (c != i && items_[c].now.w > 0.0f && (!sorted || items_[c].shown)) rest.push_back({c, items_[c].now});
  out.push_back({i, {x, y, it.now.w, it.now.h}});
  Ground ground;  // of those that have settled: made only when one has to move
  bool made = false;
  for (size_t p = 0; p < out.size(); ++p)  // whoever moved pushes on; each settles once, so it ends
    for (size_t k = 0; k < rest.size();) {
      const SongBox by = out[p].to;
      SongBox b = rest[k].to;
      if (apart(by, b, kLying)) {
        ++k;
        continue;
      }
      if (!made) {
        ground.put(out[0].to);
        made = true;
      }
      const float px = 0.5f * (by.w + b.w) + kGap - std::fabs(b.x - by.x), py = 0.5f * (by.h + b.h) + kGap - std::fabs(b.y - by.y);
      if (px < py) b.x += b.x < by.x ? -px : px;
      else b.y += b.y < by.y ? -py : py;
      if (ground.on(b, kLying) != nullptr) b = ground.nearest(rest[k].to, part(seedOf(items_[rest[k].item].key), 2));
      ground.put(b);
      out.push_back({rest[k].item, b});
      rest[k] = rest.back();
      rest.pop_back();
    }
  return out;
}

bool SongMap::move(uint32_t i, float x, float y) {
  if (items_[i].now.x == x && items_[i].now.y == y) return false;
  const std::vector<Put> put = tryMove(i, x, y);
  if (put.empty()) return false;
  const uint32_t folder = items_[i].parent;
  remember(folder);
  SongItem& f = items_[folder];
  const bool sorted = f.arrange == SongArrange::Name || f.arrange == SongArrange::Date;
  std::vector<uint32_t> held;
  if (f.arrange != SongArrange::Mine)  // what is seen becomes My Places
    for (const uint32_t c : f.items)
      if (!sorted || items_[c].shown) {
        items_[c].mine = items_[c].now;
        held.push_back(c);
      }
  for (const Put& p : put) items_[p.item].mine = p.to;
  items_[i].byHand = true;
  f.arrange = SongArrange::Mine;
  if (sorted) clear(folder, held);
  lay(folder);
  ++version_;
  return true;
}

bool SongMap::resetLayout(uint32_t folder) {
  SongItem& f = items_[folder];
  if (f.kind != SongKind::Folder || f.items.empty()) return false;
  remember(folder);
  f.arrange = SongArrange::Mine;
  for (const uint32_t c : f.items) {
    items_[c].byHand = false;
    items_[c].mine = {};
    size(c);
  }
  const std::vector<uint32_t> all = f.items;
  grow(folder, all, false, 0);
  lay(folder);
  ++version_;
  return true;
}

bool SongMap::arrange(uint32_t folder, SongArrange how, uint64_t seed) {
  SongItem& f = items_[folder];
  if (f.kind != SongKind::Folder || (f.arrange == how && how != SongArrange::Shuffle)) return false;
  remember(folder);
  f.arrange = how;
  if (how == SongArrange::Shuffle) {
    f.headings.clear();
    const std::vector<uint32_t> all = f.items;
    grow(folder, all, true, mixed(seed) | 1u);
  } else {
    lay(folder);
  }
  ++version_;
  return true;
}

SongMap::Step SongMap::stepOf(uint32_t folder) const {
  Step s{folder, items_[folder].arrange, {}};
  s.items.reserve(items_[folder].items.size());
  for (const uint32_t c : items_[folder].items) s.items.push_back({c, items_[c].byHand, items_[c].mine, items_[c].now});
  return s;
}

void SongMap::remember(uint32_t folder) {
  redo_.clear();
  if (undo_.size() >= kUndoSteps) undo_.erase(undo_.begin());
  undo_.push_back(stepOf(folder));
}

std::optional<uint32_t> SongMap::back(std::vector<Step>& from, std::vector<Step>& to) {
  if (from.empty()) return std::nullopt;
  const Step s = std::move(from.back());
  from.pop_back();
  to.push_back(stepOf(s.folder));
  items_[s.folder].arrange = s.arrange;
  std::vector<uint32_t> held;
  held.reserve(s.items.size());
  for (const Was& w : s.items) {
    SongItem& it = items_[w.item];
    if (it.parent != s.folder) continue;  // it went to another folder meanwhile
    it.byHand = w.byHand;
    it.mine = w.mine;
    it.now = w.now;
    held.push_back(w.item);
  }
  clear(s.folder, held);  // what came meanwhile may lie where these were
  lay(s.folder);
  ++version_;
  return s.folder;
}
std::optional<uint32_t> SongMap::undo() { return back(undo_, redo_); }
std::optional<uint32_t> SongMap::redo() { return back(redo_, undo_); }

// ---- songs.json -----------------------------------------------------------------------------------------------------
//
// {"version": 1, "liveSets": false (only when it is not the default), "items": [{"volume": "<16 hex>", "fileId": "<32 hex>", "path": "C:\\…", "size": 123, "kind": 1, "name": "…", "in": 0,
// "created": …, "changed": …, "at": [x, y, w, h], "now": [x, y] (in a shuffled folder), "hand": true, "arrange": 2, "gone": true}, …]}
// "in": the number of its folder, which stands before it.

Status SongMap::load() {
  items_.clear();
  undo_.clear();
  redo_.clear();
  root_ = kNone;
  ++version_;
  liveSets_ = kShowLiveSets;
  auto file = detail::loadJsonFile(file_, "songs", "places of songs", saveBlocked_);
  if (file && *file)
    if (const auto v = (*file)->find("liveSets"); v != (*file)->end() && v->is_boolean()) liveSets_ = v->get<bool>();
  if (file && *file)
    if (auto items = (*file)->find("items"); items != (*file)->end() && items->is_array())
      for (const nlohmann::json& j : *items) {
        SongItem it;  // (one that cannot be read stays as an empty one: the numbers of the others count on it)
        if (j.is_object()) {
          const auto number = [&](const char* name) -> int64_t {
            const auto v = j.find(name);
            return v != j.end() && v->is_number_integer() ? v->get<int64_t>() : 0;
          };
          const auto yes = [&](const char* name) {
            const auto v = j.find(name);
            return v != j.end() && v->is_boolean() && v->get<bool>();
          };
          const auto floats = [&](const char* name, std::span<float> to) {
            const auto v = j.find(name);
            if (v == j.end() || !v->is_array() || v->size() != to.size()) return false;
            for (size_t k = 0; k < to.size(); ++k) {
              if (!(*v)[k].is_number()) return false;
              to[k] = (*v)[k].get<float>();
              if (!(std::fabs(to[k]) < 1e7f)) return false;
            }
            return true;
          };
          it.key = detail::keyFromJson(j);
          if (const auto v = j.find("name"); v != j.end() && v->is_string()) it.name = v->get<std::string>();
          it.kind = static_cast<SongKind>(std::clamp<int64_t>(number("kind"), 0, 2));
          it.arrange = static_cast<SongArrange>(std::clamp<int64_t>(number("arrange"), 0, 3));
          it.created = number("created");
          it.changed = number("changed");
          it.byHand = yes("hand");
          if (const auto v = j.find("in"); v != j.end() && v->is_number_unsigned() && v->get<uint64_t>() < items_.size()) it.parent = v->get<uint32_t>();
          float at[4] = {}, now[2] = {};
          if (floats("at", at) && at[2] > 0.0f && at[3] > 0.0f) {
            it.mine = {at[0], at[1], at[2], at[3]};
            if (floats("now", now)) it.now = {now[0], now[1], at[2], at[3]};
          }
          it.here = !yes("gone") && !it.key.path.empty();
          if (it.parent != kNone && it.mine.w <= 0.0f) it.here = false;  // no place: the scan gives one
        }
        items_.push_back(std::move(it));
      }
  rebuildMaps();
  recount();
  if (!file) return std::move(file).error();
  return Ok{};
}

std::string SongMap::serialize() const {
  std::vector<std::vector<uint32_t>> in(items_.size());
  std::vector<uint32_t> order;
  for (uint32_t i = 0; i < items_.size(); ++i)
    if (items_[i].parent == kNone) order.push_back(i);
    else in[items_[i].parent].push_back(i);
  order.reserve(items_.size());
  for (size_t k = 0; k < order.size(); ++k) {
    const std::vector<uint32_t>& c = in[order[k]];
    order.insert(order.end(), c.begin(), c.end());
  }
  std::vector<uint32_t> number(items_.size(), 0);
  for (uint32_t k = 0; k < order.size(); ++k) number[order[k]] = k;
  nlohmann::json arr = nlohmann::json::array();
  for (const uint32_t i : order) {
    const SongItem& it = items_[i];
    nlohmann::json j;
    detail::keyToJson(j, it.key);
    j["name"] = it.name;
    j["kind"] = static_cast<int>(it.kind);
    j["created"] = it.created;
    j["changed"] = it.changed;
    if (it.parent != kNone) j["in"] = number[it.parent];
    if (it.mine.w > 0.0f) j["at"] = {it.mine.x, it.mine.y, it.mine.w, it.mine.h};
    if (it.parent != kNone && items_[it.parent].arrange == SongArrange::Shuffle && it.now.w > 0.0f) j["now"] = {it.now.x, it.now.y};
    if (it.byHand) j["hand"] = true;
    if (it.arrange != SongArrange::Mine) j["arrange"] = static_cast<int>(it.arrange);
    if (!it.here) j["gone"] = true;
    arr.push_back(std::move(j));
  }
  nlohmann::json all;
  all["version"] = 1;
  if (liveSets_ != kShowLiveSets) all["liveSets"] = liveSets_;
  all["items"] = std::move(arr);
  return all.dump(1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
}

Status SongMap::save() const {
  if (saveBlocked_) return Error{ErrorCode::Io, "the songs file " + detail::toUtf8(file_.native()) + " could not be read: not overwritten", {}};
  return write(file_, serialize());
}

Status SongMap::write(const std::filesystem::path& file, const std::string& text) {
  if (!detail::saveJsonText(file, text)) return Error{ErrorCode::Io, "cannot write " + detail::toUtf8(file.native()), {}};
  return Ok{};
}

}  // namespace pq::library
