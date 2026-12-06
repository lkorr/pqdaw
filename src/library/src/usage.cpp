// Use counts (SP.1): pq/library/usage.h.

#include "pq/library/usage.h"

#include <algorithm>

#include <nlohmann/json.hpp>

#include "key_util.h"
#include "win_util.h"

namespace pq::library {

using detail::foldedName;
using detail::pathKey;

UsageStore::UsageStore() = default;
UsageStore::UsageStore(std::filesystem::path file) : file_(std::move(file)) {}

void UsageStore::rebuildMaps() {
  byId_.clear();
  byPath_.clear();
  fileNames_.clear();
  for (uint32_t i = 0; i < items_.size(); ++i) {
    const TagKey& k = items_[i].key;
    if (k.hasFileId()) byId_[FileIdKey{k.volume, k.fileId}] = i;
    if (!k.path.empty()) {
      byPath_[pathKey(k.path, k.size)] = i;
      fileNames_.insert(foldedName(k.path));
    }
  }
  ++version_;
}

int32_t UsageStore::findItem(const TagKey& key) const {
  if (key.hasFileId())
    if (const auto it = byId_.find(FileIdKey{key.volume, key.fileId}); it != byId_.end()) return static_cast<int32_t>(it->second);
  if (!key.path.empty())
    if (const auto it = byPath_.find(pathKey(key.path, key.size)); it != byPath_.end()) return static_cast<int32_t>(it->second);
  return -1;
}

void UsageStore::note(const TagKey& key, uint32_t n) {
  if (n == 0 || (!key.hasFileId() && key.path.empty())) return;
  const int32_t i = findItem(key);
  if (i < 0) {
    items_.push_back(UsageItem{key, n});
    const auto at = static_cast<uint32_t>(items_.size() - 1);
    if (key.hasFileId()) byId_[FileIdKey{key.volume, key.fileId}] = at;
    if (!key.path.empty()) {
      byPath_[pathKey(key.path, key.size)] = at;
      fileNames_.insert(foldedName(key.path));
    }
    ++version_;
    return;
  }
  UsageItem& u = items_[static_cast<size_t>(i)];
  u.count = n > UINT32_MAX - u.count ? UINT32_MAX : u.count + n;
  // Keep the key current (the caller has the file's present identity).
  const bool idMoved = key.hasFileId() && !(u.key.fileId == key.fileId && u.key.volume == key.volume);
  const bool pathMoved = !key.path.empty() && (u.key.path != key.path || u.key.size != key.size);
  if (idMoved) {
    u.key.volume = key.volume;
    u.key.fileId = key.fileId;
  }
  if (pathMoved) {
    u.key.path = key.path;
    u.key.size = key.size;
  }
  if (idMoved || pathMoved) rebuildMaps();
  else ++version_;
}

uint32_t UsageStore::count(const TagKey& key) const {
  const int32_t i = findItem(key);
  return i < 0 ? 0 : items_[static_cast<size_t>(i)].count;
}

uint32_t UsageStore::countOf(const Index& index, uint32_t entry) const {
  if (items_.empty()) return 0;
  if (const auto it = byId_.find(FileIdKey{index.entries.volume[entry], index.entries.fileId[entry]}); it != byId_.end())
    return items_[it->second].count;
  if (byPath_.empty()) return 0;
  std::string name(index.name(entry));
  for (char& c : name) c = foldChar(c);
  if (!fileNames_.count(name)) return 0;
  const auto it = byPath_.find(pathKey(index.path(entry), index.entries.size[entry]));
  return it == byPath_.end() ? 0 : items_[it->second].count;
}

std::vector<UsageStore::Used> UsageStore::resolve(const Index& index, bool* changedOut) {
  if (changedOut) *changedOut = false;
  std::vector<Used> used;
  if (items_.empty() || index.entryCount() == 0) return used;
  constexpr uint32_t kNone = Index::kNone;
  std::vector<uint32_t> entryOf(items_.size(), kNone);
  bool changed = false, lost = false;
  // 1. Each item at its stored path: the same file (its ID), or without an ID / with another one (an editor that saved
  //    by replacing the file) the same path + size, which then gives the item the file's ID.
  for (std::size_t i = 0; i < items_.size(); ++i) {
    UsageItem& u = items_[i];
    const uint32_t e = u.key.path.empty() ? kNone : index.findPath(u.key.path);
    const bool sameId = e != kNone && u.key.hasFileId() && index.entries.volume[e] == u.key.volume &&
                        index.entries.fileId[e] == u.key.fileId;
    if (sameId) {
      entryOf[i] = e;
    } else if (e != kNone && index.entries.size[e] == u.key.size && !byId_.count(FileIdKey{index.entries.volume[e], index.entries.fileId[e]})) {
      entryOf[i] = e;
      TagKey now;
      now.volume = index.entries.volume[e];
      now.fileId = index.entries.fileId[e];
      if (now.hasFileId()) {
        u.key.volume = now.volume;
        u.key.fileId = now.fileId;
        changed = true;
      }
    } else if (u.key.hasFileId()) {
      lost = true;  // renamed, moved, deleted, or outside every place
    }
  }
  // 2. The items not at their path: by ID over the index (renames and moves).
  if (lost) {
    for (uint32_t e = 0; e < index.entryCount(); ++e) {
      const auto it = byId_.find(FileIdKey{index.entries.volume[e], index.entries.fileId[e]});
      if (it == byId_.end() || entryOf[it->second] != kNone) continue;
      UsageItem& u = items_[it->second];
      if (!u.key.hasFileId()) continue;
      entryOf[it->second] = e;
      u.key.path = index.path(e);
      u.key.size = index.entries.size[e];
      changed = true;
    }
  }
  if (changed) rebuildMaps();
  used.reserve(items_.size());
  for (std::size_t i = 0; i < items_.size(); ++i)
    if (entryOf[i] != kNone && items_[i].count > 0) used.push_back({entryOf[i], items_[i].count});
  // Two items of one file (noted by path before the index listed it, then by ID): one row, the counts added.
  std::sort(used.begin(), used.end(), [](const Used& a, const Used& b) { return a.entry < b.entry; });
  std::size_t w = 0;
  for (std::size_t r = 0; r < used.size(); ++r) {
    if (w > 0 && used[w - 1].entry == used[r].entry) used[w - 1].count += used[r].count;
    else used[w++] = used[r];
  }
  used.resize(w);
  std::sort(used.begin(), used.end(), [](const Used& a, const Used& b) { return a.count != b.count ? a.count > b.count : a.entry < b.entry; });
  if (changedOut) *changedOut = changed;
  return used;
}

// ---- usage.json ---------------------------------------------------------------------------------------------------

Status UsageStore::load() {
  items_.clear();
  auto file = detail::loadJsonFile(file_, "use counts", "use counts", saveBlocked_);
  if (!file || !*file) {
    rebuildMaps();
    if (!file) return std::move(file).error();
    return Ok{};  // no file yet
  }
  const nlohmann::json& j = **file;
  if (auto items = j.find("items"); items != j.end() && items->is_array()) {
    for (const nlohmann::json& it : *items) {
      if (!it.is_object()) continue;
      UsageItem u;
      u.key = detail::keyFromJson(it);
      if (auto v = it.find("count"); v != it.end() && v->is_number_unsigned())
        u.count = static_cast<uint32_t>(std::min<uint64_t>(v->get<uint64_t>(), UINT32_MAX));
      if (u.count == 0 || (!u.key.hasFileId() && u.key.path.empty())) continue;
      items_.push_back(std::move(u));
    }
  }
  rebuildMaps();
  return Ok{};
}

std::string UsageStore::serialize(std::span<const UsageItem> items) {
  nlohmann::json j;
  j["version"] = 1;
  nlohmann::json arr = nlohmann::json::array();
  for (const UsageItem& u : items) {
    nlohmann::json it;
    detail::keyToJson(it, u.key);
    it["count"] = u.count;
    arr.push_back(std::move(it));
  }
  j["items"] = std::move(arr);
  // (A path that is not valid UTF-8 is written with replacement characters rather than throwing: its ID still keys it.)
  return j.dump(1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
}

Status UsageStore::save() const {
  if (saveBlocked_)
    return Error{ErrorCode::Io, "the use counts file " + detail::toUtf8(file_.native()) + " could not be read: not overwritten", {}};
  if (!detail::saveJsonText(file_, serialize(items_)))
    return Error{ErrorCode::Io, "cannot write " + detail::toUtf8(file_.native()), {}};
  return Ok{};
}

// ---- UsageSaver -----------------------------------------------------------------------------------------------------

UsageSaver::UsageSaver(std::filesystem::path file, std::chrono::milliseconds debounce)
    : file_(std::move(file)), debounce_(debounce) {}

UsageSaver::~UsageSaver() {
  {
    std::lock_guard<std::mutex> l(mutex_);
    stop_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void UsageSaver::post(std::span<const UsageItem> items) {
  std::vector<UsageItem> copy(items.begin(), items.end());
  {
    std::lock_guard<std::mutex> l(mutex_);
    pending_.swap(copy);
    hasPending_ = true;
    due_ = std::chrono::steady_clock::now() + debounce_;
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
  }
  cv_.notify_all();
}

void UsageSaver::flush() {
  std::unique_lock<std::mutex> l(mutex_);
  if (!hasPending_ && !writing_) return;
  flush_ = true;
  cv_.notify_all();
  doneCv_.wait(l, [this] { return !hasPending_ && !writing_; });
  flush_ = false;
}

uint64_t UsageSaver::writes() const {
  std::lock_guard<std::mutex> l(mutex_);
  return writes_;
}

void UsageSaver::run() {
  std::unique_lock<std::mutex> l(mutex_);
  for (;;) {
    cv_.wait(l, [this] { return hasPending_ || stop_; });
    if (!hasPending_) return;  // stopped with nothing to write
    // The debounce: until `due_` (which a newer post moves), unless a flush or the destructor asks for it now.
    while (!stop_ && !flush_ && std::chrono::steady_clock::now() < due_) cv_.wait_until(l, due_);
    std::vector<UsageItem> items;
    items.swap(pending_);
    hasPending_ = false;
    writing_ = true;
    l.unlock();
    const bool ok = detail::saveJsonText(file_, UsageStore::serialize(items));
    l.lock();
    writing_ = false;
    if (ok) ++writes_;
    doneCv_.notify_all();
    if (stop_ && !hasPending_) return;
  }
}

}  // namespace pq::library
