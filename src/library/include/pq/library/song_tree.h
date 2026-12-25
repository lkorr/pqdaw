#pragma once

// SS.1: the songs folder read as a tree: which songs lie in which folder. Names and dates only: no project file is opened, nothing is
// written, nothing downloaded (a cloud file is listed like any other).
//
// What is what:
//   a song       a directory with a project.pqd in it (its assets and renders are not looked at)
//   a Live Set   a Live project (a directory with "Ableton Project Info" in it) is one: its newest .als; an .als elsewhere is one of its own
//   a folder     any other directory with a song or a Live Set somewhere below it, or with nothing in it at all (one just made)
// Left out: hidden and system entries, names that begin with a dot, junctions and links (they can lead round in a circle), and the
// directories named "Backup" and "Samples" (Live's older versions, and what a sample library holds: most of the files, none of the songs).
//
// The identity of a song is its DIRECTORY's file id: project.pqd gets a new one with each save (it is written beside and renamed).
//
// Cost: one listing per directory, ids and dates included, so no file is touched one by one. Not RT code; made for a worker thread.

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "pq/library/index.h"

namespace pq::library {

enum class SongKind : uint8_t { Folder, Song, LiveSet };

struct SongNode {
  SongKind kind = SongKind::Folder;
  bool read = true;     // a folder: it could be listed (no: denied, or gone meanwhile), so what is not in it here may be there all the same
  std::string name;     // as shown: without ".als", " Project"
  std::string path;     // a folder, a song: the directory; a Live Set: the .als
  uint64_t volume = 0;
  FileIdBytes fileId{};  // all 0: the file system has none
  uint64_t bytes = 0;    // of project.pqd / the .als
  int64_t created = 0;   // FILETIME: of the directory (a Live Set: of the .als)
  int64_t changed = 0;   // … when project.pqd / the .als was last written; a folder: the latest of what is in it
  uint32_t parent = kNoSong;  // index in SongTree::nodes
  uint32_t end = 0;           // … behind its last descendant: its children are i + 1, nodes[i + 1].end, … < end
  static constexpr uint32_t kNoSong = 0xFFFFFFFFu;
};

struct SongTree {
  std::vector<SongNode> nodes;  // each before what is in it; [0] is the songs folder itself. Empty: it was not found
  uint32_t listed = 0;          // directories read
  bool whole = true;            // false: stopped (cancelled, or kMaxListed reached): not to be taken for what there is

  bool found() const noexcept { return !nodes.empty(); }
};

inline constexpr uint32_t kMaxListed = 200'000;  // directories: a whole drive chosen by mistake ends
inline constexpr uint32_t kMaxSongDepth = 16;

struct SongScan {
  const std::atomic<bool>* cancel = nullptr;
  std::atomic<uint32_t>* songs = nullptr;  // counts up while it reads ("Reading … 120 songs")
};
SongTree scanSongs(const std::string& root, const SongScan& how = {});

}  // namespace pq::library
