#pragma once

// SS.1: a songs folder that is not there, for tests of what is made of one (library::SongMap, SpaceGeo): songs and folders by name.

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "pq/library/song_map.h"

namespace song_disk {

using namespace pq::library;

inline constexpr int64_t kDay = 864'000'000'000;                  // FILETIME
inline constexpr int64_t k2026 = 134'116'992'000'000'000;         // 1 January 2026, 00:00 UTC
constexpr int64_t day(double n) { return k2026 + static_cast<int64_t>((n + 0.5) * static_cast<double>(kDay)); }

// A songs folder that is not there: songs and folders are added by name, "2026/Night drive".
struct Disk {
  struct Entry {
    std::string name;
    SongKind kind = SongKind::Song;
    uint32_t id = 0;
    int64_t created = 0, changed = 0;
    uint64_t bytes = 30'000;
    bool read = true;
    std::vector<Entry> in;
  };
  Entry root{.name = "Songs", .kind = SongKind::Folder, .id = 1};
  uint32_t ids = 1;

  Entry& at(const std::string& path) {
    Entry* e = &root;
    for (size_t from = 0; from < path.size();) {
      const size_t to = std::min(path.find('/', from), path.size());
      const std::string name = path.substr(from, to - from);
      auto it = std::find_if(e->in.begin(), e->in.end(), [&](const Entry& c) { return c.name == name; });
      if (it == e->in.end()) {
        e->in.push_back({.name = name, .kind = SongKind::Folder, .id = ++ids, .created = day(0)});
        it = e->in.end() - 1;
      }
      e = &*it;
      from = to + 1;
    }
    return *e;
  }
  Entry& song(const std::string& path, double changed = 1, double created = 0, uint64_t bytes = 30'000, SongKind kind = SongKind::Song) {
    Entry& e = at(path);
    e.kind = kind;
    e.changed = day(changed);
    e.created = day(created);
    e.bytes = bytes;
    return e;
  }
  Entry take(const std::string& path) {
    const size_t cut = path.rfind('/');
    Entry& in = cut == std::string::npos ? root : at(path.substr(0, cut));
    const auto it = std::find_if(in.in.begin(), in.in.end(), [&](const Entry& c) { return c.name == (cut == std::string::npos ? path : path.substr(cut + 1)); });
    REQUIRE(it != in.in.end());
    Entry e = std::move(*it);
    in.in.erase(it);
    return e;
  }
  SongTree tree() const {
    SongTree t;
    add(t, root, "C:", SongNode::kNoSong);
    return t;
  }

private:
  static void add(SongTree& t, const Entry& e, const std::string& in, uint32_t parent) {
    const auto i = static_cast<uint32_t>(t.nodes.size());
    SongNode n;
    n.kind = e.kind;
    n.read = e.read;
    n.name = e.name;
    n.path = in + "\\" + e.name + (e.kind == SongKind::LiveSet ? ".als" : "");
    n.volume = e.id == 0 ? 0 : 7;
    n.fileId[0] = static_cast<uint8_t>(e.id);
    n.fileId[1] = static_cast<uint8_t>(e.id >> 8);
    n.bytes = e.bytes;
    n.created = e.created;
    n.changed = e.changed;
    n.parent = parent;
    t.nodes.push_back(n);
    for (const Entry& c : e.in) {
      const auto k = static_cast<uint32_t>(t.nodes.size());
      add(t, c, n.path, i);
      if (e.kind == SongKind::Folder) t.nodes[i].changed = std::max(t.nodes[i].changed, t.nodes[k].changed);
    }
    t.nodes[i].end = static_cast<uint32_t>(t.nodes.size());
  }
};

inline uint32_t id(const SongMap& m, const std::string& path) {
  std::string p = "C:\\Songs" + (path.empty() ? "" : "\\" + path);
  std::replace(p.begin(), p.end(), '/', '\\');
  const uint32_t i = m.find(p);
  REQUIRE(i != SongMap::kNone);
  return i;
}
inline const SongItem& item(const SongMap& m, const std::string& path) { return m[id(m, path)]; }

}  // namespace song_disk
