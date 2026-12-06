#include "pq/library/tags.h"

#include <algorithm>
#include <ctime>
#include <cstring>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "key_util.h"
#include "win_util.h"

namespace pq::library {

using detail::foldedName;
using detail::pathKey;

namespace {

bool equalsFolded(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i)
    if (foldChar(a[i]) != foldChar(b[i])) return false;
  return true;
}

constexpr std::array<std::string_view, kCollectionCount> kDefaultNames = {"Red",  "Orange", "Yellow", "Green",
                                                                         "Blue", "Purple", "Grey"};

}  // namespace

bool TagKey::hasFileId() const noexcept {
  for (uint8_t b : fileId)
    if (b) return true;
  return false;
}

TagKey tagKeyOf(const Index& index, uint32_t entry) {
  TagKey k;
  k.volume = index.entries.volume[entry];
  k.fileId = index.entries.fileId[entry];
  k.path = index.path(entry);
  k.size = index.entries.size[entry];
  return k;
}

std::size_t FileIdKeyHash::operator()(const FileIdKey& k) const noexcept {
  uint64_t a, b;
  std::memcpy(&a, k.id.data(), 8);
  std::memcpy(&b, k.id.data() + 8, 8);
  uint64_t h = k.volume * 0x9E3779B97F4A7C15ull ^ a;
  h = (h ^ (h >> 31)) * 0xBF58476D1CE4E5B9ull ^ b;
  return static_cast<std::size_t>(h ^ (h >> 29));
}

TagStore::TagStore() {
  for (uint32_t c = 0; c < kCollectionCount; ++c) names_[c] = std::string(kDefaultNames[c]);
}

TagStore::TagStore(std::filesystem::path file) : TagStore() { file_ = std::move(file); }

void TagStore::rebuildMaps() {
  byId_.clear();
  byPath_.clear();
  fileNames_.clear();
  for (uint32_t i = 0; i < items_.size(); ++i) {
    const TagKey& k = items_[i].key;
    if (k.hasFileId()) byId_[IdKey{k.volume, k.fileId}] = i;
    if (!k.path.empty()) {
      byPath_[pathKey(k.path, k.size)] = i;
      fileNames_.insert(foldedName(k.path));
    }
  }
  ++version_;
}

const TagItem* TagStore::findById(uint64_t volume, const FileIdBytes& id) const {
  const auto it = byId_.find(IdKey{volume, id});
  return it == byId_.end() ? nullptr : &items_[it->second];
}

const TagItem* TagStore::findByPath(std::string_view path, uint64_t size) const {
  const auto it = byPath_.find(pathKey(path, size));
  return it == byPath_.end() ? nullptr : &items_[it->second];
}

bool TagStore::hasFileName(std::string_view foldedName) const {
  return fileNames_.count(std::string(foldedName)) != 0;
}

const TagItem* TagStore::find(const TagKey& key) const {
  if (key.hasFileId())
    if (const TagItem* t = findById(key.volume, key.fileId)) return t;
  if (!key.path.empty()) return findByPath(key.path, key.size);
  return nullptr;
}

TagItem* TagStore::findMutable(const TagKey& key) { return const_cast<TagItem*>(find(key)); }

TagItem& TagStore::itemFor(const TagKey& key) {
  if (TagItem* t = findMutable(key)) {
    // Keep the key current (the caller has the file's present identity).
    if (key.hasFileId() && !(t->key.fileId == key.fileId && t->key.volume == key.volume)) {
      t->key.volume = key.volume;
      t->key.fileId = key.fileId;
    }
    if (!key.path.empty()) {
      t->key.path = key.path;
      t->key.size = key.size;
    }
    const auto idx = static_cast<uint32_t>(t - items_.data());
    rebuildMaps();
    return items_[idx];
  }
  items_.push_back(TagItem{key, 0, {}});
  rebuildMaps();
  return items_.back();
}

void TagStore::dropIfEmpty(TagItem* item) {
  if (item->collections == 0 && item->tags.empty()) items_.erase(items_.begin() + (item - items_.data()));
  rebuildMaps();
}

void TagStore::setCollection(const TagKey& key, uint32_t collection, bool on) {
  if (collection >= kCollectionCount) return;
  if (!on && !find(key)) return;
  TagItem& t = itemFor(key);
  if (on) t.collections = static_cast<uint8_t>(t.collections | (1u << collection));
  else t.collections = static_cast<uint8_t>(t.collections & ~(1u << collection));
  dropIfEmpty(&t);
}

void TagStore::addTag(const TagKey& key, std::string_view tag) {
  if (tag.empty() || tag.find_first_not_of(' ') == std::string_view::npos) return;
  TagItem& t = itemFor(key);
  for (const std::string& existing : t.tags)
    if (equalsFolded(existing, tag)) return;
  t.tags.emplace_back(tag);
  std::sort(t.tags.begin(), t.tags.end(), [](const std::string& a, const std::string& b) {
    return compareFolded(a, b) < 0;
  });
  ++version_;
}

void TagStore::removeTag(const TagKey& key, std::string_view tag) {
  TagItem* t = findMutable(key);
  if (!t) return;
  std::erase_if(t->tags, [&](const std::string& s) { return equalsFolded(s, tag); });
  dropIfEmpty(t);
}

void TagStore::renameCollection(uint32_t c, std::string name) {
  if (c >= kCollectionCount) return;
  names_[c] = std::move(name);
  ++version_;
}

std::vector<std::string> TagStore::allTags() const {
  std::vector<std::string> all;
  for (const TagItem& t : items_)
    for (const std::string& s : t.tags) all.push_back(s);
  std::sort(all.begin(), all.end(), [](const std::string& a, const std::string& b) { return compareFolded(a, b) < 0; });
  all.erase(std::unique(all.begin(), all.end(), [](const std::string& a, const std::string& b) { return equalsFolded(a, b); }),
            all.end());
  return all;
}

bool TagStore::reconcile(const Index& index) {
  if (items_.empty()) return false;
  bool changed = false;
  std::vector<uint8_t> resolved(items_.size(), 0);
  // By ID: follow renames and moves.
  if (!byId_.empty()) {
    for (uint32_t e = 0; e < index.entryCount(); ++e) {
      const auto it = byId_.find(IdKey{index.entries.volume[e], index.entries.fileId[e]});
      if (it == byId_.end()) continue;
      TagItem& t = items_[it->second];
      resolved[it->second] = 1;
      const std::string path = index.path(e);
      if (t.key.path != path || t.key.size != index.entries.size[e]) {
        t.key.path = path;
        t.key.size = index.entries.size[e];
        changed = true;
      }
    }
  }
  // By path + size: adopt the file's ID.
  bool unresolved = false;
  for (std::size_t i = 0; i < items_.size(); ++i) unresolved = unresolved || !resolved[i];
  if (unresolved) {
    std::string name;
    for (uint32_t e = 0; e < index.entryCount(); ++e) {
      name.assign(index.name(e));
      for (char& c : name) c = foldChar(c);
      if (!fileNames_.count(name)) continue;
      const auto it = byPath_.find(pathKey(index.path(e), index.entries.size[e]));
      if (it == byPath_.end() || resolved[it->second]) continue;
      TagItem& t = items_[it->second];
      resolved[it->second] = 1;
      if (!(t.key.fileId == index.entries.fileId[e]) || t.key.volume != index.entries.volume[e]) {
        t.key.fileId = index.entries.fileId[e];
        t.key.volume = index.entries.volume[e];
        changed = true;
      }
    }
  }
  if (changed) rebuildMaps();
  return changed;
}

// ---- tags.json ----------------------------------------------------------------------------------------------------

Status TagStore::load() {
  items_.clear();
  for (uint32_t c = 0; c < kCollectionCount; ++c) names_[c] = std::string(kDefaultNames[c]);
  auto file = detail::loadJsonFile(file_, "tags", "tag edits", saveBlocked_);
  if (!file || !*file) {
    rebuildMaps();
    if (!file) return std::move(file).error();
    return Ok{};  // no file yet
  }
  const nlohmann::json& j = **file;
  if (auto c = j.find("collections"); c != j.end() && c->is_array())
    for (uint32_t i = 0; i < kCollectionCount && i < c->size(); ++i)
      if ((*c)[i].is_string()) names_[i] = (*c)[i].get<std::string>();
  if (auto items = j.find("items"); items != j.end() && items->is_array()) {
    for (const nlohmann::json& it : *items) {
      if (!it.is_object()) continue;
      TagItem t;
      t.key = detail::keyFromJson(it);
      if (auto v = it.find("collections"); v != it.end() && v->is_array())
        for (const auto& c : *v)
          if (c.is_number_unsigned() && c.get<uint32_t>() < kCollectionCount)
            t.collections = static_cast<uint8_t>(t.collections | (1u << c.get<uint32_t>()));
      if (auto v = it.find("tags"); v != it.end() && v->is_array())
        for (const auto& s : *v)
          if (s.is_string() && !s.get<std::string>().empty()) t.tags.push_back(s.get<std::string>());
      std::sort(t.tags.begin(), t.tags.end(), [](const std::string& a, const std::string& b) {
        return compareFolded(a, b) < 0;
      });
      if (t.collections == 0 && t.tags.empty()) continue;
      if (!t.key.hasFileId() && t.key.path.empty()) continue;
      items_.push_back(std::move(t));
    }
  }
  rebuildMaps();
  return Ok{};
}

Status TagStore::save() const {
  if (saveBlocked_)
    return Error{ErrorCode::Io, "the tags file " + detail::toUtf8(file_.native()) + " could not be read: not overwritten", {}};
  nlohmann::json j;
  j["version"] = 1;
  j["collections"] = nlohmann::json::array();
  for (const std::string& n : names_) j["collections"].push_back(n);
  nlohmann::json items = nlohmann::json::array();
  for (const TagItem& t : items_) {
    nlohmann::json it;
    detail::keyToJson(it, t.key);
    nlohmann::json cols = nlohmann::json::array();
    for (uint32_t c = 0; c < kCollectionCount; ++c)
      if (t.collections & (1u << c)) cols.push_back(c);
    it["collections"] = std::move(cols);
    it["tags"] = t.tags;
    items.push_back(std::move(it));
  }
  j["items"] = std::move(items);
  if (!detail::saveJsonText(file_, j.dump(1) + "\n"))
    return Error{ErrorCode::Io, "cannot write " + detail::toUtf8(file_.native()), {}};
  return Ok{};
}

}  // namespace pq::library
