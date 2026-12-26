// SS.1: the songs folder as geometry: space_geo.h.

#include "space_geo.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <string>

#include "pq/views/project_patch/project_patch.h"  // nameEms

namespace pq::views::project_patch {

using graph::Point2;
using library::SongBox;
using library::SongItem;
using library::SongKind;
using library::SongMap;

namespace {

constexpr float kDistance = 26.0f;                      // from a folder's songs to its line
constexpr size_t kEach = 64;                            // more islands than that: their rows, as wide as they are, make the outline
constexpr float kRow = 0.8f * SongMap::kSongH;
constexpr SongBox kEmptyFolder{0.0f, 0.0f, 160.0f, 90.0f};

// How high a folder's name is: larger on a large ground, but not in proportion, so a small folder's can be read beside a large one's.
float nameSizeFor(float wide) { return 1.45f * std::pow(std::max(wide, 1.0f), 0.55f); }

struct Hash {
  uint64_t h = 0xcbf29ce484222325ull;
  void add(uint64_t v) noexcept { h = (h ^ v) * 0x100000001b3ull, h ^= h >> 29; }
  void add(float v) noexcept { add(static_cast<uint64_t>(std::bit_cast<uint32_t>(v))); }
};

}  // namespace

SpaceRect lerp(const SpaceRect& a, const SpaceRect& b, double t) noexcept {
  return {a.x0 + (b.x0 - a.x0) * t, a.y0 + (b.y0 - a.y0) * t, a.x1 + (b.x1 - a.x1) * t, a.y1 + (b.y1 - a.y1) * t};
}
SpaceFrame lerp(const SpaceFrame& a, const SpaceFrame& b, double t) noexcept {
  return {a.ox + (b.ox - a.ox) * t, a.oy + (b.oy - a.oy) * t, a.k + (b.k - a.k) * t};
}

void held(const SpaceFrame& was, const SpaceFrame& is, double& x, double& y, double& zoom) noexcept {
  if (!(was.k > 0.0) || !(is.k > 0.0)) return;
  const double k = is.k / was.k;
  x = is.ox + (x - was.ox) * k;
  y = is.oy + (y - was.oy) * k;
  zoom /= k;
}

SongLabel labelFor(const std::string& name, float w, float h) {
  constexpr float kMost = 0.27f, kLeast = 0.15f, kWide = 0.86f, kHigh = 0.80f;  // of the box
  SongLabel out;
  if (name.empty() || !(w > 0.0f) || !(h > 0.0f)) return out;
  // Where it may be broken: behind a space, _ or -.
  std::vector<size_t> at{0};
  for (size_t i = 1; i < name.size() && at.size() < 24; ++i)
    if ((name[i - 1] == ' ' || name[i - 1] == '_' || name[i - 1] == '-') && name[i] != ' ') at.push_back(i);
  const size_t words = at.size();
  at.push_back(name.size());
  const auto part = [&](size_t a, size_t b) {
    std::string_view s = std::string_view(name).substr(at[a], at[b] - at[a]);
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    return s;
  };
  const auto sizeOf = [&](float ems, uint32_t n) {
    return std::min({kMost * h, kWide * w / std::max(ems, 0.1f), kHigh * h / (1.0f + SongLabel::kLine * static_cast<float>(n - 1))});
  };
  const auto take = [&](std::initializer_list<std::string_view> lines) {
    float ems = 0.0f;
    for (const std::string_view l : lines) ems = std::max(ems, nameEms(l));
    const auto n = static_cast<uint32_t>(lines.size());
    if (const float s = sizeOf(ems, n); s > out.size * 1.02f) {
      out.size = s;
      out.count = 0;
      for (const std::string_view l : lines) out.lines[out.count++] = l;
    }
  };
  take({part(0, words)});
  for (size_t a = 1; a < words; ++a) {
    take({part(0, a), part(a, words)});
    for (size_t b = a + 1; b < words; ++b) take({part(0, a), part(a, b), part(b, words)});
  }
  if (out.size >= kLeast * h) return out;
  // Cut: three lines as large as may be, filled letter by letter.
  out.size = std::min(kLeast * h, sizeOf(0.1f, 3));
  out.count = 0;
  const float room = kWide * w / out.size;
  size_t i = 0;
  while (i < name.size() && out.count < out.lines.size()) {
    std::string& l = out.lines[out.count++];
    l.clear();
    while (i < name.size()) {
      size_t to = i + 1;
      while (to < name.size() && (static_cast<uint8_t>(name[to]) & 0xC0) == 0x80) ++to;
      if (nameEms(l) + nameEms(std::string_view(name).substr(i, to - i)) > room) break;
      l.append(name, i, to - i);
      i = to;
    }
    if (l.empty()) break;
  }
  if (i < name.size()) {
    std::string& l = out.lines[out.count - 1];
    while (!l.empty() && nameEms(l) + 0.6f > room) {
      while (l.size() > 1 && (static_cast<uint8_t>(l.back()) & 0xC0) == 0x80) l.pop_back();
      l.pop_back();
    }
    l += "\xE2\x80\xA6";
    out.cut = true;
  }
  return out;
}

void SpaceGeo::clear() {
  root_ = open_ = kNone;
  rects_.clear();
  frames_.clear();
  shapes_.clear();
  fits_.clear();
  of_.clear();
  put_.clear();
}

SongBox SpaceGeo::boxOf(const SongMap& map, uint32_t i) const {
  for (const SongMap::Put& p : put_)
    if (p.item == i) return p.to;
  return map[i].now;
}

std::shared_ptr<const SpaceGeo::Shape> SpaceGeo::build(const SongMap& map, uint32_t folder, std::span<const SongMap::Put> put) {
  const SongItem& f = map[folder];
  std::vector<IslandRect> in;
  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f, topX = 0.0f;
  const auto add = [&](const SongBox& b) {
    in.push_back({b.x - 0.5f * b.w, b.y - 0.5f * b.h, b.x + 0.5f * b.w, b.y + 0.5f * b.h, 0.0f});
    const IslandRect& r = in.back();
    if (r.y0 < y0) topX = b.x;
    x0 = std::min(x0, r.x0), y0 = std::min(y0, r.y0), x1 = std::max(x1, r.x1), y1 = std::max(y1, r.y1);
  };
  for (const uint32_t c : f.items)
    if (map[c].shown) {
      SongBox b = map[c].now;
      for (const SongMap::Put& p : put)
        if (p.item == c) b = p.to;
      add(b);
    }
  if (in.empty()) add(kEmptyFolder);
  if (put.empty())
    for (const library::SongHeading& h : f.headings) {
      const float w = 0.56f * SongMap::kHeadingH * static_cast<float>(h.text.size());
      add({h.x + 0.5f * w, h.y, w, 1.2f * SongMap::kHeadingH});
    }

  auto s = std::make_shared<Shape>();
  s->nameSize = nameSizeFor(x1 - x0);
  // The name in a strip of its own over the highest of what is there, as near to the middle as leaves it over the ground.
  const float w = nameEms(f.name) * s->nameSize, mid = std::clamp(topX, std::min(x0 + 0.5f * w, 0.5f * (x0 + x1)), std::max(x1 - 0.5f * w, 0.5f * (x0 + x1)));
  s->nameX = mid - 0.5f * w;
  s->nameY = y0 - 0.75f * s->nameSize;
  if (in.size() > kEach) {  // the rows
    const auto n = static_cast<size_t>(std::ceil((y1 - y0) / kRow));
    std::vector<IslandRect> rows(n, {1e30f, 0.0f, -1e30f, 0.0f, 0.0f});
    for (const IslandRect& r : in) {
      const auto from = static_cast<size_t>(std::max(0.0f, (r.y0 - y0) / kRow)), to = static_cast<size_t>(std::max(0.0f, (r.y1 - y0) / kRow - 1e-3f));
      for (size_t i = from; i <= std::min(to, n - 1); ++i) rows[i].x0 = std::min(rows[i].x0, r.x0), rows[i].x1 = std::max(rows[i].x1, r.x1);
    }
    in.clear();
    for (size_t i = 0; i < n; ++i)
      if (rows[i].x1 > rows[i].x0) in.push_back({rows[i].x0, y0 + kRow * static_cast<float>(i), rows[i].x1, std::min(y1, y0 + kRow * static_cast<float>(i + 1)), 0.0f});
  }
  in.push_back({s->nameX, s->nameY - 0.5f * s->nameSize, s->nameX + w, y0 + 1.0f, 0.0f});  // down to the islands: one shape

  IslandParams to;
  to.distance = kDistance;
  to.outer = {kDistance + 11.0f, kDistance + 24.0f, 0.0f};
  to.smoothing = 58.0f;
  to.ease = 58.0f;
  to.gap = 170.0f;
  to.tolerance = std::clamp((x1 - x0) / 3000.0f, 0.15f, 1.5f);
  builder_.build(in, {}, {}, to, s->outline);
  if (!s->outline.empty()) builder_.fill(s->outline.line(0), s->fill);
  const IslandRect& o = s->outline.outerBounds;
  s->all = s->outline.empty() ? kEmptyFolder : SongBox{0.5f * (o.x0 + o.x1), 0.5f * (o.y0 + o.y1), o.x1 - o.x0, o.y1 - o.y0};
  return s;
}

void SpaceGeo::make(const SongMap& map, uint32_t open, const SpaceRect& song, std::span<const SongMap::Put> put, uint32_t ground, std::span<const float> aspects) {
  const size_t n = map.items().size();
  root_ = map.root();
  open_ = open;
  song_ = song;
  put_.assign(put.begin(), put.end());
  rects_.assign(n, {});
  frames_.assign(n, {});
  shapes_.resize(n);
  fits_.resize(n);
  of_.resize(n, 0);
  if (root_ == kNone || song.empty()) {
    root_ = kNone;
    return;
  }
  // The outlines of the folders that are shown, where what is on their ground has changed.
  for (uint32_t i = 0; i < n; ++i) {
    const SongItem& f = map[i];
    if (f.kind != SongKind::Folder || !f.here || !f.shown) continue;
    const bool on = !put.empty() && i == ground;
    Hash h;
    for (const char c : f.name) h.add(static_cast<uint64_t>(static_cast<uint8_t>(c)));
    for (const uint32_t c : f.items)
      if (map[c].shown) {
        const SongBox b = on ? boxOf(map, c) : map[c].now;
        h.add(b.x), h.add(b.y), h.add(b.w), h.add(b.h);
      }
    for (const library::SongHeading& t : f.headings) h.add(t.x), h.add(t.y), h.add(static_cast<uint64_t>(t.text.size()));
    if (shapes_[i] == nullptr || of_[i] != h.h) {
      shapes_[i] = build(map, i, on ? put : std::span<const SongMap::Put>{});
      of_[i] = h.h;
    }
    if (!on || fits_[i].w <= 0.0f) fits_[i] = shapes_[i]->all;
  }

  // From the open song outwards …
  SpaceFrame f;
  uint32_t in = open_ != kNone ? map[open_].parent : root_;
  SongBox b;
  if (open_ != kNone) b = boxOf(map, open_);
  else b = {fits_[root_].x + 0.5f * fits_[root_].w + 0.9f * SongMap::kSongW, fits_[root_].y, SongMap::kSongW, SongMap::kSongH};  // beside all of it
  if (in == kNone || b.w <= 0.0f || b.h <= 0.0f) {
    root_ = kNone;
    return;
  }
  f.k = 1.0 / std::min(b.w / song.w(), b.h / song.h());
  f.ox = song.cx() - f.k * b.x;
  f.oy = song.cy() - f.k * b.y;
  while (in != root_) {
    const uint32_t up = map[in].parent;
    if (up == kNone) {  // (not in the songs folder after all)
      root_ = kNone;
      return;
    }
    const SongBox &own = fits_[in], at = boxOf(map, in);
    const double r = std::min(double{at.w} / own.w, double{at.h} / own.h);
    const SpaceFrame o{0.0, 0.0, f.k / r};
    f = {f.ox + f.k * own.x - o.k * at.x, f.oy + f.k * own.y - o.k * at.y, o.k};
    in = up;
  }
  // … and from the songs folder inwards.
  frames_[root_] = f;
  rects_[root_] = f.of(fits_[root_]);
  inwards(map, root_, aspects);
  if (open_ != kNone) rects_[open_] = song;  // (exactly)
}

void SpaceGeo::inwards(const SongMap& map, uint32_t folder, std::span<const float> aspects) {
  const SpaceFrame f = frames_[folder];
  for (const uint32_t c : map[folder].items) {
    if (!map[c].shown) continue;
    SongBox b = boxOf(map, c);
    if (map[c].kind != SongKind::Folder) {
      if (const float a = c < aspects.size() ? aspects[c] : 0.0f; a > 0.0f) b.w > a * b.h ? b.w = a * b.h : b.h = b.w / a;
      rects_[c] = f.of(b);
      continue;
    }
    const SongBox& own = fits_[c];
    const double k = f.k * std::min(double{b.w} / own.w, double{b.h} / own.h);
    frames_[c] = {f.ox + f.k * b.x - k * own.x, f.oy + f.k * b.y - k * own.y, k};
    rects_[c] = frames_[c].of(own);
    inwards(map, c, aspects);
  }
}

SpaceRect SpaceGeo::all() const noexcept {
  if (root_ == kNone) return {};
  SpaceRect r = rects_[root_];
  if (open_ == kNone) r = {std::min(r.x0, song_.x0), std::min(r.y0, song_.y0), std::max(r.x1, song_.x1), std::max(r.y1, song_.y1)};
  return r;
}

uint32_t SpaceGeo::at(const SongMap& map, double x, double y) const {
  if (root_ == kNone || !rects_[root_].contains(x, y)) return kNone;
  uint32_t in = root_;
  for (bool deeper = true; deeper;) {
    deeper = false;
    if (map[in].kind != SongKind::Folder) break;
    for (const uint32_t c : map[in].items)
      if (map[c].shown && rects_[c].contains(x, y)) {
        in = c;
        deeper = true;
        break;
      }
  }
  if (in == root_) {  // beside its outline, in its corners
    const SpaceFrame& f = frames_[root_];
    if (!shapes_[root_]->outline.contains({static_cast<float>((x - f.ox) / f.k), static_cast<float>((y - f.oy) / f.k)})) return kNone;
  }
  return in;
}

const SpaceGeo::SongShape& SpaceGeo::songShape(const library::TagKey& key, bool close) {
  static constexpr uint32_t kForms = 16;
  static const std::array<SongShape, 2 * kForms> kShapes = [] {  // (from afar, then close)
    std::array<SongShape, 2 * kForms> all;
    IslandBuilder builder;
    IslandParams to;
    to.distance = 13.0f;
    to.smoothing = 17.0f;
    to.ease = 17.0f;
    to.gap = 60.0f;
    for (uint32_t i = 0; i < kForms; ++i) {
      const auto part = [&](uint32_t n) {  // 0 … 1
        uint32_t h = (i + 1) * 2654435761u ^ (n + 1) * 2246822519u;
        h ^= h >> 15, h *= 3266489917u, h ^= h >> 16;
        return static_cast<float>(h & 0xFFFFu) / 65535.0f;
      };
      // Two or three blocks beside each other, one higher, one lower: an island of a song seen from afar.
      const float a = 26.0f + 16.0f * part(0), b = 58.0f + 14.0f * part(1);
      const std::array<IslandRect, 3> in{{{13.0f, 15.0f + 11.0f * part(2), a + 6.0f, 49.0f - 9.0f * part(3), 0.0f},
                                          {a, 13.0f + 5.0f * part(4), b, 49.0f - 5.0f * part(5), 0.0f},
                                          {b - 6.0f, 15.0f + 12.0f * part(6), 87.0f, 49.0f - 10.0f * part(7), 0.0f}}};
      IslandRect r{};
      for (const bool fine : {false, true}) {
        SongShape& s = all[fine ? kForms + i : i];
        IslandOutline o;
        to.tolerance = fine ? 0.02f : 0.25f;  // of 100: a third of a pixel on 1,900
        builder.build(in, {}, {}, to, o);
        if (!fine) r = o.bounds;  // (one frame for both: they lie on each other)
        for (const Point2 p : o.line(0)) s.line.push_back({(p.x - r.x0) / (r.x1 - r.x0), (p.y - r.y0) / (r.y1 - r.y0)});
        builder.fill(s.line, s.fill);
      }
    }
    return all;
  }();
  Hash h;
  if (key.hasFileId()) for (const uint8_t b : key.fileId) h.add(static_cast<uint64_t>(b));
  else for (const char c : key.path) h.add(static_cast<uint64_t>(static_cast<uint8_t>(c)));
  return kShapes[(h.h >> 7) % kForms + (close ? kForms : 0)];
}

}  // namespace pq::views::project_patch
