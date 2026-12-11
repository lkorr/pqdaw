#pragma once

// What tags.json and usage.json share (tags.h, usage.h): the path half of a file key, a key's JSON form, and reading /
// writing such a user-data file (a missing file is empty; an unreadable one blocks saving; a corrupt one is moved
// aside). Not RT code.

#include <ctime>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "pq/core/file_io.h"
#include "pq/core/result.h"
#include "pq/library/tags.h"
#include "win_util.h"

namespace pq::library::detail {

inline std::string foldedName(std::string_view path) {
  const std::size_t sep = path.find_last_of("\\/");
  std::string n(sep == std::string_view::npos ? path : path.substr(sep + 1));
  for (char& c : n) c = foldChar(c);
  return n;
}

inline std::string pathKey(std::string_view path, uint64_t size) {
  return foldedPathKey(path) + '|' + std::to_string(size);
}

inline std::string hex(const uint8_t* p, std::size_t n) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string s;
  s.reserve(n * 2);
  for (std::size_t i = 0; i < n; ++i) {
    s.push_back(kHex[p[i] >> 4]);
    s.push_back(kHex[p[i] & 15]);
  }
  return s;
}

inline bool unhex(std::string_view s, uint8_t* out, std::size_t n) {
  if (s.size() != n * 2) return false;
  auto v = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (std::size_t i = 0; i < n; ++i) {
    const int hi = v(s[2 * i]), lo = v(s[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<uint8_t>(hi * 16 + lo);
  }
  return true;
}

// "volume" (16 hex), "fileId" (32 hex), "path", "size" of an item object.
inline void keyToJson(nlohmann::json& it, const TagKey& key) {
  uint8_t vol[8];
  for (int i = 0; i < 8; ++i) vol[i] = static_cast<uint8_t>(key.volume >> (56 - 8 * i));
  it["volume"] = hex(vol, 8);
  it["fileId"] = hex(key.fileId.data(), 16);
  it["path"] = key.path;
  it["size"] = key.size;
}

inline TagKey keyFromJson(const nlohmann::json& it) {
  TagKey key;
  if (auto v = it.find("volume"); v != it.end() && v->is_string()) {
    uint8_t b[8] = {};
    if (unhex(v->get<std::string>(), b, 8))
      for (int i = 0; i < 8; ++i) key.volume = (key.volume << 8) | b[i];
  }
  if (auto v = it.find("fileId"); v != it.end() && v->is_string())
    if (!unhex(v->get<std::string>(), key.fileId.data(), 16)) key.fileId = {};
  if (auto v = it.find("path"); v != it.end() && v->is_string()) key.path = v->get<std::string>();
  if (auto v = it.find("size"); v != it.end() && v->is_number_unsigned()) key.size = v->get<uint64_t>();
  return key;
}

// Reads `file` as a JSON object. nullopt: no file yet. M5 review M17: a file that exists but cannot be read is an Io
// error and sets `saveBlocked` (a save would replace what is stored); one that does not parse is moved aside
// (<name>.corrupt-<unix time>) and is a Parse error. `what` / `edits` word the messages ("tags", "tag edits").
inline Result<std::optional<nlohmann::json>> loadJsonFile(const std::filesystem::path& file, std::string_view what,
                                                          std::string_view edits, bool& saveBlocked) {
  saveBlocked = false;
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    std::error_code ec;
    if (!std::filesystem::exists(file, ec) && !ec) return std::optional<nlohmann::json>{};
    saveBlocked = true;
    return Error{ErrorCode::Io, "cannot read the " + std::string(what) + " file " + toUtf8(file.native()) + " (" +
                                    std::string(edits) + " are not saved this session)", {}};
  }
  std::stringstream ss;
  ss << in.rdbuf();
  in.close();
  nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false);
  if (j.is_discarded() || !j.is_object()) {
    std::filesystem::path aside = file;
    aside += ".corrupt-" + std::to_string(static_cast<long long>(std::time(nullptr)));
    std::error_code ec;
    std::filesystem::rename(file, aside, ec);
    if (ec) saveBlocked = true;
    return Error{ErrorCode::Parse, std::string(what) + " file " + toUtf8(file.native()) + " is not valid JSON" +
                                       (ec ? " (" + std::string(edits) + " are not saved this session)"
                                           : " (moved aside to " + toUtf8(aside.filename().native()) + ")"), {}};
  }
  return std::optional<nlohmann::json>{std::move(j)};
}

// Atomic (tmp + rename); creates the parent directory.
inline bool saveJsonText(const std::filesystem::path& file, const std::string& text) {
  std::error_code ec;
  if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
  return pq::writeFileAtomic(file, text.data(), text.size()).ok();
}

}  // namespace pq::library::detail
