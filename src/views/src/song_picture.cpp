// SS.2: the file a song's picture is kept in: song_picture.h.
//
//   "PQSP", version, length of the head       u32 each, little-endian
//   the head                                  the stamp, the look, the canvas, the island, the outline (u16 across it), the levels
//   the levels' PNGs                          the smallest first

#include "pq/views/song_picture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <span>
#include <type_traits>

namespace pq::views {

namespace {

constexpr uint32_t kMagic = 0x50535150u, kVersion = 1;
constexpr uint32_t kMostHead = 1u << 20, kMostPoints = 20'000, kMostLevels = 12, kMostText = 4096;
constexpr uint64_t kMostPng = 64u << 20;

struct Out {
  std::vector<uint8_t> b;
  template <class T>
  void put(T v) {
    static_assert(std::is_trivially_copyable_v<T>);
    const size_t n = b.size();
    b.resize(n + sizeof v);
    std::memcpy(b.data() + n, &v, sizeof v);
  }
};
struct In {
  std::span<const uint8_t> b;
  bool ok = true;
  template <class T>
  T get() {
    T v{};
    if (b.size() < sizeof v) return ok = false, v;
    std::memcpy(&v, b.data(), sizeof v);
    b = b.subspan(sizeof v);
    return v;
  }
};

Error bad(const std::filesystem::path& file, const char* why) {
  const std::u8string p = file.u8string();
  return Error{ErrorCode::InvalidArgument, std::string(reinterpret_cast<const char*>(p.data()), p.size()) + ": " + why, {}};
}

uint16_t part(float v) { return static_cast<uint16_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f)); }

}  // namespace

std::string SongLook::text() const {
  std::string s = theme + '|' + parts.palette + '|';
  for (const int8_t v : parts.style) s += std::to_string(static_cast<int>(v)) + ',';
  s += '|' + std::to_string(static_cast<int>(order));
  std::replace_if(s.begin(), s.end(), [](char c) { return static_cast<unsigned char>(c) < 32; }, ' ');
  return s;
}

SongLook SongLook::from(const std::string& text) {
  SongLook l;
  std::array<std::string, 4> f;
  size_t at = 0;
  for (std::string& s : f) {
    const size_t to = text.find('|', at);
    s = text.substr(at, to == std::string::npos ? to : to - at);
    if (to == std::string::npos) break;
    at = to + 1;
  }
  l.theme = f[0], l.parts.palette = f[1];
  const char* s = f[2].c_str();
  for (int8_t& v : l.parts.style) {
    char* end = nullptr;
    const long n = std::strtol(s, &end, 10);
    if (end == s || *end != ',') break;
    v = static_cast<int8_t>(std::clamp(n, -1L, 127L));
    s = end + 1;
  }
  const long o = std::strtol(f[3].c_str(), nullptr, 10);
  for (const IslandOrderChoice& c : kIslandOrders)
    if (static_cast<long>(c.order) == o) l.order = c.order;
  return l;
}

ui::Image halved(const ui::Image& img) {
  ui::Image to;
  to.width = (img.width + 1) / 2, to.height = (img.height + 1) / 2;
  to.rgba.resize(size_t{4} * to.width * to.height);
  for (uint32_t y = 0; y < to.height; ++y) {
    const uint8_t* a = img.rgba.data() + size_t{4} * img.width * (2 * y);
    const uint8_t* b = 2 * y + 1 < img.height ? a + size_t{4} * img.width : a;
    uint8_t* d = to.rgba.data() + size_t{4} * to.width * y;
    for (uint32_t x = 0; x < to.width; ++x, d += 4) {
      const size_t p = size_t{8} * x, q = 2 * x + 1 < img.width ? p + 4 : p;
      for (size_t c = 0; c < 4; ++c) d[c] = static_cast<uint8_t>((a[p + c] + a[q + c] + b[p + c] + b[q + c] + 2) / 4);
    }
  }
  return to;
}

Status writeSongPicture(const std::filesystem::path& file, SongPictureHead& head, std::vector<ui::Image> sizes) {
  if (sizes.empty()) return bad(file, "no picture to write");
  for (size_t i = 1; i < sizes.size(); ++i)
    if (sizes[i].width != (sizes[i - 1].width + 1) / 2 || sizes[i].height != (sizes[i - 1].height + 1) / 2 || sizes[i].rgba.size() != size_t{4} * sizes[i].width * sizes[i].height)
      return bad(file, "a half of another size");
  const ui::Image& large = sizes.front();
  if (large.width == 0 || large.height == 0 || large.rgba.size() != size_t{4} * large.width * large.height || std::max(large.width, large.height) > SongPictureHead::kMostSide)
    return bad(file, "no picture to write");
  if (!(head.island.x1 > head.island.x0) || !(head.island.y1 > head.island.y0) || head.outline.size() > kMostPoints || head.look.size() > kMostText) return bad(file, "a head that cannot be kept");
  std::vector<std::vector<uint8_t>> pngs;
  head.levels.clear();
  for (size_t i = 0;; ++i) {
    if (i == sizes.size()) sizes.push_back(halved(sizes.back()));
    const ui::Image& img = sizes[i];
    pngs.push_back(ui::encodePng(img));
    if (pngs.back().empty()) return bad(file, "out of memory");
    head.levels.push_back({img.width, img.height, 0, pngs.back().size()});
    if ((std::max(img.width, img.height) + 1) / 2 < SongPictureHead::kSmallest || head.levels.size() == kMostLevels) break;
  }
  Out o;
  o.put(head.of.bytes), o.put(head.of.changed);
  o.put(static_cast<uint32_t>(head.look.size()));
  o.b.insert(o.b.end(), head.look.begin(), head.look.end());
  o.put(head.canvas);
  o.put(head.island.x0), o.put(head.island.y0), o.put(head.island.x1), o.put(head.island.y1);
  o.put(static_cast<uint32_t>(head.outline.size()));
  for (const graph::Point2 p : head.outline) o.put(part(p.x)), o.put(part(p.y));
  o.put(static_cast<uint32_t>(head.levels.size()));
  uint64_t at = 3 * sizeof(uint32_t) + o.b.size() + head.levels.size() * (2 * sizeof(uint32_t) + 2 * sizeof(uint64_t));
  for (size_t i = head.levels.size(); i-- > 0;) head.levels[i].at = at, at += head.levels[i].bytes;
  for (const SongPictureHead::Level& l : head.levels) o.put(l.w), o.put(l.h), o.put(l.at), o.put(l.bytes);

  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  std::filesystem::path beside = file;
  beside += L".new";
  {
    std::ofstream f(beside, std::ios::binary | std::ios::trunc);
    const uint32_t first[3] = {kMagic, kVersion, static_cast<uint32_t>(o.b.size())};
    f.write(reinterpret_cast<const char*>(first), sizeof first);
    f.write(reinterpret_cast<const char*>(o.b.data()), static_cast<std::streamsize>(o.b.size()));
    for (size_t i = pngs.size(); i-- > 0;) f.write(reinterpret_cast<const char*>(pngs[i].data()), static_cast<std::streamsize>(pngs[i].size()));
    f.close();
    if (!f) {
      std::filesystem::remove(beside, ec);
      return Error{ErrorCode::Io, bad(file, "could not be written").message, {}};
    }
  }
  std::filesystem::rename(beside, file, ec);
  if (ec) {
    const std::string why = ec.message();
    std::filesystem::remove(beside, ec);
    return Error{ErrorCode::Io, bad(file, "could not be put in place: ").message + why, {}};
  }
  return Ok{};
}

Result<SongPictureHead> readSongPictureHead(const std::filesystem::path& file) {
  std::ifstream f(file, std::ios::binary | std::ios::ate);
  if (!f) return Error{ErrorCode::NotFound, bad(file, "not there").message, {}};
  const auto all = static_cast<uint64_t>(f.tellg());
  f.seekg(0);
  uint32_t first[3] = {};
  if (!f.read(reinterpret_cast<char*>(first), sizeof first) || first[0] != kMagic) return bad(file, "not a song's picture");
  if (first[1] != kVersion) return bad(file, "of another version");
  if (first[2] > kMostHead || first[2] + sizeof first > all) return bad(file, "cut off");
  std::vector<uint8_t> b(first[2]);
  if (!f.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(b.size()))) return bad(file, "cut off");
  In in{b};
  SongPictureHead h;
  h.of.bytes = in.get<uint64_t>(), h.of.changed = in.get<int64_t>();
  const auto text = in.get<uint32_t>();
  if (!in.ok || text > kMostText || text > in.b.size()) return bad(file, "damaged");
  h.look.assign(reinterpret_cast<const char*>(in.b.data()), text);
  in.b = in.b.subspan(text);
  h.canvas = in.get<float>();
  if (!(h.canvas >= 0.0f && h.canvas < 100.0f)) return bad(file, "damaged");
  h.island.x0 = in.get<float>(), h.island.y0 = in.get<float>(), h.island.x1 = in.get<float>(), h.island.y1 = in.get<float>();
  const auto points = in.get<uint32_t>();
  if (!in.ok || points > kMostPoints || points * 4ull > in.b.size()) return bad(file, "damaged");
  h.outline.resize(points);
  for (graph::Point2& p : h.outline) {
    p.x = static_cast<float>(in.get<uint16_t>()) / 65535.0f;
    p.y = static_cast<float>(in.get<uint16_t>()) / 65535.0f;
  }
  const auto levels = in.get<uint32_t>();
  if (!in.ok || levels == 0 || levels > kMostLevels) return bad(file, "damaged");
  h.levels.resize(levels);
  uint32_t w = 0, tall = 0;
  for (SongPictureHead::Level& l : h.levels) {
    l.w = in.get<uint32_t>(), l.h = in.get<uint32_t>(), l.at = in.get<uint64_t>(), l.bytes = in.get<uint64_t>();
    const bool half = &l == h.levels.data() || (l.w == (w + 1) / 2 && l.h == (tall + 1) / 2);
    if (!in.ok || l.w == 0 || l.h == 0 || l.w > SongPictureHead::kMostSide || l.h > SongPictureHead::kMostSide || !half || l.bytes > kMostPng || l.at > all || l.bytes > all - l.at)
      return bad(file, "damaged or cut off");
    w = l.w, tall = l.h;
  }
  const ui::Rect& i = h.island;
  const auto W = static_cast<float>(h.levels[0].w), H = static_cast<float>(h.levels[0].h);
  if (!(i.x0 >= 0.0f && i.y0 >= 0.0f && i.x1 <= W && i.y1 <= H && i.x1 - i.x0 >= 1.0f && i.y1 - i.y0 >= 1.0f)) return bad(file, "damaged");
  return h;
}

Result<ui::Image> readSongPictureLevel(const std::filesystem::path& file, const SongPictureHead& head, size_t level) {
  if (level >= head.levels.size()) return bad(file, "no such level");
  const SongPictureHead::Level& l = head.levels[level];
  std::ifstream f(file, std::ios::binary);
  std::vector<uint8_t> b(l.bytes);
  if (!f.seekg(static_cast<std::streamoff>(l.at)) || !f.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(b.size()))) return bad(file, "cut off");
  Result<ui::Image> img = ui::decodePng(b.data(), b.size());
  if (img && (img->width != l.w || img->height != l.h)) return bad(file, "damaged");  // (made anew since its head was read)
  return img;
}

}  // namespace pq::views
