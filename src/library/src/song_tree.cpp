// The songs folder as a tree (SS.1): pq/library/song_tree.h.

#include "pq/library/song_tree.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "dir_list.h"
#include "win_util.h"

namespace pq::library {

namespace {

using detail::DirEntry;
using detail::toUtf8;
using detail::winPath;

bool same(std::wstring_view a, std::wstring_view b) noexcept {
  return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}
bool endsWith(std::wstring_view s, std::wstring_view tail) noexcept {
  return s.size() > tail.size() && same(s.substr(s.size() - tail.size()), tail);
}

struct Sub {
  std::wstring name;
  FileIdBytes id{};
  int64_t created = 0;
};
struct Als {
  std::wstring name;
  FileIdBytes id{};
  uint64_t bytes = 0;
  int64_t created = 0, changed = 0;
};

// What one listing says.
struct Seen {
  std::vector<Sub> subs;
  std::vector<Als> sets;
  bool song = false, live = false, empty = true;
  uint64_t bytes = 0;   // project.pqd
  int64_t changed = 0;
};

class Reader {
public:
  Reader(SongTree& out, const SongScan& how) : out_(out), how_(how) {}

  bool list(const std::string& path, Seen& seen, uint64_t& volume, FileIdBytes* own) {
    ++out_.listed;
    return detail::listDirectory(
        winPath(path), buffer_,
        [&](uint64_t v, const uint8_t* id) {
          volume = v;
          if (own != nullptr) std::memcpy(own->data(), id, own->size());
        },
        [&](const DirEntry& e) {
          seen.empty = false;
          FileIdBytes id{};
          if (e.id != nullptr) std::memcpy(id.data(), e.id, id.size());
          if (e.directory()) {
            if (same(e.name, L"Ableton Project Info")) seen.live = true;
            else if (!same(e.name, L"Backup") && !same(e.name, L"Samples")) seen.subs.push_back({std::wstring(e.name), id, e.created});
          } else if (same(e.name, L"project.pqd")) {  // doc::kProjectFileName
            seen.song = true;
            seen.bytes = e.size;
            seen.changed = e.written;
          } else if (endsWith(e.name, L".als")) {
            seen.sets.push_back({std::wstring(e.name), id, e.size, e.created, e.written});
          }
        },
        [&] { seen = {}; });
  }

  // nodes[at] was listed as `seen`: makes it what it is and reads on below it. False: nothing in it that is shown.
  bool fill(uint32_t at, const std::wstring& dirName, Seen& seen, uint32_t depth) {
    if (seen.song && depth > 0) {
      leaf(at, SongKind::Song, seen.bytes, seen.changed);
      return true;
    }
    if (seen.live && !seen.sets.empty() && depth > 0) {
      const Als& newest = *std::max_element(seen.sets.begin(), seen.sets.end(), [](const Als& a, const Als& b) {
        return a.changed != b.changed ? a.changed < b.changed : a.name > b.name;
      });
      leaf(at, SongKind::LiveSet, newest.bytes, newest.changed);
      SongNode& n = out_.nodes[at];
      n.path += '\\' + toUtf8(newest.name);
      if (endsWith(dirName, L" Project")) n.name = toUtf8(std::wstring_view(dirName).substr(0, dirName.size() - 8));
      return true;
    }
    for (const Als& a : seen.sets) {
      const auto i = static_cast<uint32_t>(out_.nodes.size());
      const std::string file = toUtf8(a.name);
      out_.nodes.push_back({.name = file.substr(0, file.size() - 4),
                            .path = out_.nodes[at].path + '\\' + file,
                            .volume = out_.nodes[at].volume,
                            .fileId = a.id,
                            .created = a.created,
                            .parent = at});
      leaf(i, SongKind::LiveSet, a.bytes, a.changed);
      out_.nodes[at].changed = std::max(out_.nodes[at].changed, a.changed);
    }
    if (depth < kMaxSongDepth)
      for (Sub& s : seen.subs) {
        if (stopped()) break;
        const auto i = static_cast<uint32_t>(out_.nodes.size());
        const std::string name = toUtf8(s.name);
        out_.nodes.push_back({.name = name,
                              .path = out_.nodes[at].path + '\\' + name,
                              .volume = out_.nodes[at].volume,
                              .fileId = s.id,
                              .created = s.created,
                              .parent = at});
        Seen in;
        uint64_t volume = 0;
        out_.nodes[i].read = list(out_.nodes[i].path, in, volume, nullptr);
        if (volume != 0) out_.nodes[i].volume = volume;
        if (!fill(i, s.name, in, depth + 1) && out_.nodes[i].read) {
          out_.nodes.resize(i);  // no song below it: not shown
          continue;
        }
        out_.nodes[at].changed = std::max(out_.nodes[at].changed, out_.nodes[i].changed);
      }
    out_.nodes[at].end = static_cast<uint32_t>(out_.nodes.size());
    return out_.nodes.size() > at + 1 || seen.empty;
  }

  bool stopped() {
    if (out_.whole && (out_.listed >= kMaxListed || (how_.cancel != nullptr && how_.cancel->load(std::memory_order_relaxed)))) out_.whole = false;
    return !out_.whole;
  }

private:
  void leaf(uint32_t at, SongKind kind, uint64_t bytes, int64_t changed) {
    SongNode& n = out_.nodes[at];
    n.kind = kind;
    n.bytes = bytes;
    n.changed = changed;
    n.end = at + 1;
    if (how_.songs != nullptr) how_.songs->fetch_add(1, std::memory_order_relaxed);
  }

  SongTree& out_;
  const SongScan& how_;
  std::vector<uint8_t> buffer_;
};

}  // namespace

SongTree scanSongs(const std::string& root, const SongScan& how) {
  SongTree tree;
  std::string path = root;
  for (char& c : path)
    if (c == '/') c = '\\';
  while (path.size() > 3 && path.back() == '\\') path.pop_back();
  if (path.empty()) return tree;
  Reader reader(tree, how);
  Seen seen;
  SongNode top;
  const size_t sep = path.find_last_of('\\');
  top.name = sep == std::string::npos || sep + 1 == path.size() ? path : path.substr(sep + 1);
  if (path.back() == '\\') path.pop_back();  // "C:\": the names are put behind it with one of their own
  top.path = path;
  if (!reader.list(path.size() == 2 ? path + '\\' : path, seen, top.volume, &top.fileId)) return tree;
  tree.nodes.push_back(std::move(top));
  (void)reader.fill(0, {}, seen, 0);
  return tree;
}

}  // namespace pq::library
