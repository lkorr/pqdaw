#pragma once

// Use counts (SP.1): how often each sample file was placed in a project (a clip on the timeline, a Sampler's sample),
// by any route. The sample picker's "Most used" order reads them. Stored in `usage.json`, by default next to the tags
// (%LOCALAPPDATA%\pqdaw\library\usage.json; user data like tags.json, not a cache).
//
// Items are keyed like tags (tags.h): the NTFS identity (volume serial + 128-bit file ID), which survives renames and
// moves within a volume, with the path and size as the fallback (files without an ID, files placed from outside every
// library place: those are noted by path + size and take their ID once the index lists them).
//
// Cost: note() and countOf() are hash lookups. resolve() maps the items to index entries: each by its stored path (one
// directory walk per item); only when an item with an ID is not at its path any more does it scan the index once (a
// hash probe per entry) to follow the renames.
//
// Not RT code. UsageStore is owned by one thread (the UI); UsageSaver writes snapshots of it on its own thread.
//
// usage.json: {"version": 1, "items": [{"volume": "<16 hex>", "fileId": "<32 hex>", "path": "C:\\…", "size": 123,
// "count": 4}, …]}

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "pq/core/result.h"
#include "pq/library/index.h"
#include "pq/library/tags.h"

namespace pq::library {

struct UsageItem {
  TagKey key;
  uint32_t count = 0;
};

class UsageStore {
public:
  UsageStore();
  explicit UsageStore(std::filesystem::path file);

  const std::filesystem::path& file() const noexcept { return file_; }
  // As TagStore::load: a missing file = empty; an unreadable one is an Io error and blocks saving; a corrupt one is
  // moved aside (usage.json.corrupt-<unix time>) and the store starts empty.
  Status load();
  Status save() const;  // atomic, on the calling thread (tests; the app saves through UsageSaver)
  bool saveBlocked() const noexcept { return saveBlocked_; }
  // What save() writes, for `items` (UsageSaver serialises its snapshot on its own thread).
  static std::string serialize(std::span<const UsageItem> items);

  // `n` more uses of the file (found by ID, else by path + size; a new item otherwise). The stored key takes the
  // caller's identity and path (the file's present ones).
  void note(const TagKey& key, uint32_t n = 1);
  // The count of a file (by ID, else by path + size); 0 when unknown.
  uint32_t count(const TagKey& key) const;
  // The count of an index entry: by ID; the path fallback is tried only when an item has that file name.
  uint32_t countOf(const Index& index, uint32_t entry) const;
  bool empty() const noexcept { return items_.empty(); }
  std::span<const UsageItem> items() const noexcept { return items_; }

  // The used files that `index` lists, most used first (ties: index order). Follows the index like
  // TagStore::reconcile: an item found by ID whose path changed takes the new path, one found by path + size takes the
  // file's ID; `changed` (optional) is set when a stored key moved (the caller saves).
  struct Used {
    uint32_t entry = 0;
    uint32_t count = 0;
    friend bool operator==(const Used&, const Used&) = default;
  };
  std::vector<Used> resolve(const Index& index, bool* changed = nullptr);

  uint64_t version() const noexcept { return version_; }  // bumps on every change

private:
  int32_t findItem(const TagKey& key) const;
  void rebuildMaps();

  std::filesystem::path file_;
  bool saveBlocked_ = false;
  std::vector<UsageItem> items_;
  std::unordered_map<FileIdKey, uint32_t, FileIdKeyHash> byId_;  // file ID → item
  std::unordered_map<std::string, uint32_t> byPath_;              // folded path + '|' + size → item
  std::unordered_set<std::string> fileNames_;                     // folded file names of all items
  uint64_t version_ = 0;
};

// Writes usage.json off the caller's thread: post() takes a snapshot of the items and returns at once; the worker
// (started by the first post) serialises and writes it `debounce` after the LAST post, so a burst of placements is one
// write. flush() and the destructor write what is pending now.
class UsageSaver {
public:
  explicit UsageSaver(std::filesystem::path file, std::chrono::milliseconds debounce = std::chrono::milliseconds(1500));
  ~UsageSaver();
  UsageSaver(const UsageSaver&) = delete;
  UsageSaver& operator=(const UsageSaver&) = delete;

  void post(std::span<const UsageItem> items);
  // Blocks until every posted snapshot is on disk (or failed).
  void flush();
  uint64_t writes() const;  // files written so far (tests)

private:
  void run();

  const std::filesystem::path file_;
  const std::chrono::milliseconds debounce_;
  mutable std::mutex mutex_;
  std::condition_variable cv_, doneCv_;
  std::vector<UsageItem> pending_;
  bool hasPending_ = false, writing_ = false, flush_ = false, stop_ = false;
  std::chrono::steady_clock::time_point due_{};
  uint64_t writes_ = 0;
  std::thread thread_;
};

}  // namespace pq::library
