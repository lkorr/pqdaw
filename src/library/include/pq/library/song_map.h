#pragma once

// SS.1: where the songs lie as islands: the songs folder's tree (song_tree.h) with a place for each song and folder on its folder's
// ground. A map only: no file is ever moved, renamed or written by it. Kept in songs.json beside the tags (user data, not a cache), by
// file id with the path as the fallback, so a song or folder that was renamed, or moved with what is in it, keeps its places.
//
// Units are a folder's own: a song is about 100 x 62 on its folder's ground, whatever the zoom; a folder lies there as one box, which its
// ground is fitted into. So a folder that grows gets a finer ground and pushes none of its neighbours away.
//
// Each has two boxes, of one size:
//   mine   where it was put: grown when it was first seen (below), then wherever the user drags it
//   now    where it lies: `mine`, or its place in the order the folder is arranged by
// An order (By Name, By Date, Shuffle) only ever writes `now`, so My Places brings everything back as it was. A drag while a folder is
// sorted makes what is seen the new `mine`; undo gives both back.
//
// Grown: a new song takes the nearest free spot round the middle of its folder, from an angle its file id gives, with a gap its id gives:
// the same each time, no table, no overlaps. What lies there already never moves for it. Its size follows from its bytes (a folder's: from
// how much is in it) and is given once; Reset Layout grows a folder anew.
//
// Cost (measured, /O2, one thread, 2,000 songs in ONE folder): grown the first time 48 ms, sorted by name 1.7 ms, by date 3, a move 0.2, a
// scan that found nothing new 0.5, written (735 KB) 12; 185 songs: a tenth of it all. Everything but write() runs on the thread that owns the map (the UI):
// only edits and scans cost, drawing reads the boxes. Not RT code.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "pq/core/result.h"
#include "pq/library/song_tree.h"
#include "pq/library/tags.h"

namespace pq::library {

enum class SongArrange : uint8_t { Mine, Name, Date, Shuffle };

struct SongBox {
  float x = 0, y = 0;  // its middle
  float w = 0, h = 0;  // w = 0: none yet
  friend bool operator==(const SongBox&, const SongBox&) = default;
};
// Are they at least `gap` apart (in x or in y)?
constexpr bool apart(const SongBox& a, const SongBox& b, float gap) noexcept {
  const float dx = a.x > b.x ? a.x - b.x : b.x - a.x, dy = a.y > b.y ? a.y - b.y : b.y - a.y;
  return dx >= 0.5f * (a.w + b.w) + gap || dy >= 0.5f * (a.h + b.h) + gap;
}

struct SongHeading {  // By Date: "2026", "March 2026"
  float x = 0, y = 0;  // its left end, the middle of its line
  std::string text;
};

struct SongItem {
  SongKind kind = SongKind::Folder;
  SongArrange arrange = SongArrange::Mine;  // a folder: how it is arranged
  bool here = false;    // the last scan found it (no: its place is kept, for a drive that is not connected)
  bool shown = false;   // … and it is drawn: no Live Set while those are switched off, no folder with nothing but those
  bool byHand = false;  // `mine` was given by a drag
  bool read = true;     // SongNode::read
  uint32_t parent = kNone;
  uint32_t songs = 0;   // a folder: songs and Live Sets shown in it, at any depth
  std::string name;
  TagKey key;           // path: the song's directory, the folder, the .als; size: SongNode::bytes
  int64_t created = 0, changed = 0;
  SongBox mine, now;
  std::vector<uint32_t> items;        // a folder's: what is here, shown or not
  std::vector<SongHeading> headings;  // a folder's, while it is arranged by date
  static constexpr uint32_t kNone = SongNode::kNoSong;
};

class SongMap {
public:
  static constexpr uint32_t kNone = SongItem::kNone;
  static constexpr float kSongW = 100.0f, kSongH = 62.0f;
  static constexpr float kGap = 9.0f;        // between two islands, at least
  static constexpr float kHeadingH = 15.0f;  // the height of a heading's letters
  static constexpr size_t kUndoSteps = 100;
  static constexpr bool kShowLiveSets = true;  // until the user says otherwise

  SongMap() = default;
  explicit SongMap(std::filesystem::path file) : file_(std::move(file)) {}

  // An item's index names it for as long as the map lives: items are only ever added.
  std::span<const SongItem> items() const noexcept { return items_; }
  const SongItem& operator[](uint32_t i) const { return items_[i]; }
  uint32_t root() const noexcept { return root_; }  // the songs folder; kNone: none was read or remembered yet
  uint32_t find(const std::string& path) const;     // by path, here or not; kNone
  uint32_t version() const noexcept { return version_; }  // bumps with every change

  // The tree as scanned: what is new gets a place, what is gone keeps its own unseen, a scan that was stopped takes nothing away. False:
  // nothing changed. The scan's root becomes root().
  bool follow(const SongTree& tree);
  // The songs folder is `path` before anything was read: what songs.json remembers of it is shown until the scan is there.
  bool rootAt(const std::string& path);

  void showLiveSets(bool on);
  bool liveSets() const noexcept { return liveSets_; }

  // ---- By hand (each one undo step) ----
  // What lies where when `i` is put to (x, y) on its folder's ground: itself first, then every neighbour it lay on or pushed on, each moved
  // the shortest way off. Of a folder's shown and unseen items alike, so nothing turns up under another later.
  struct Put {
    uint32_t item = kNone;
    SongBox to;
  };
  std::vector<Put> tryMove(uint32_t i, float x, float y) const;
  bool move(uint32_t i, float x, float y);
  bool resetLayout(uint32_t folder);  // My Places grown anew (of a folder arranged otherwise: that, and back to them)
  // Shuffle: a new arrangement each time, from `seed`; it is kept as it is, and a new song finds a spot in it.
  bool arrange(uint32_t folder, SongArrange how, uint64_t seed = 0);

  std::optional<uint32_t> undo();  // the folder whose last edit was taken back
  std::optional<uint32_t> redo();
  bool canUndo() const noexcept { return !undo_.empty(); }
  bool canRedo() const noexcept { return !redo_.empty(); }

  // The box round what a folder shows, headings included (w = 0: nothing in it).
  SongBox bounds(uint32_t folder) const;

  // ---- songs.json ----
  Status load();
  Status save() const;
  std::string serialize() const;
  static Status write(const std::filesystem::path& file, const std::string& text);  // serialize()'s: any thread
  bool saveBlocked() const noexcept { return saveBlocked_; }
  const std::filesystem::path& file() const noexcept { return file_; }

private:
  class Ground;
  struct Was {
    uint32_t item = kNone;
    bool byHand = false;
    SongBox mine, now;
  };
  struct Step {
    uint32_t folder = kNone;
    SongArrange arrange = SongArrange::Mine;
    std::vector<Was> items;
  };

  uint32_t add(SongItem item);
  uint32_t byKey(const TagKey& key) const;
  void recount();
  void size(uint32_t i);
  void grow(uint32_t folder, std::span<const uint32_t> fresh, bool now, uint64_t seed);
  void rows(uint32_t folder);
  void lay(uint32_t folder);
  void clear(uint32_t folder, std::span<const uint32_t> held);
  Step stepOf(uint32_t folder) const;
  void remember(uint32_t folder);
  std::optional<uint32_t> back(std::vector<Step>& from, std::vector<Step>& to);
  void rebuildMaps();

  std::filesystem::path file_;
  bool saveBlocked_ = false, liveSets_ = kShowLiveSets;
  std::vector<SongItem> items_;
  uint32_t root_ = kNone, version_ = 0;
  std::unordered_map<FileIdKey, uint32_t, FileIdKeyHash> byId_;
  std::unordered_map<std::string, uint32_t> byPath_;  // foldedPathKey
  std::vector<Step> undo_, redo_;
};

// The orders themselves (indexes into `items`): folders first, then songs, as the Explorer does. By name in the user's language, upper and
// lower case alike, numbers as numbers ("2" before "10"); by date the last change of the project file, newest first. Equal ones: by
// the other of the two, then by age, then by file id, so the order never depends on the one they were read in.
std::vector<uint32_t> songsByName(std::span<const SongItem> all, std::span<const uint32_t> which);
std::vector<uint32_t> songsByDate(std::span<const SongItem> all, std::span<const uint32_t> which);

std::string songDay(int64_t filetime);  // "3 March 2026", in the user's time zone; "" for none

}  // namespace pq::library
