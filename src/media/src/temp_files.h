#pragma once

// What a crash left of a cache file being written: `<hex or '-'><ext>.<process>.<thread><temp>` in the cache's own folder.

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string_view>
#include <system_error>

namespace pq::media::detail {

inline bool tempFileName(std::wstring_view name, std::wstring_view ext, std::wstring_view temp) noexcept {
  const auto number = [&] {  // takes `.<digits>` off the end
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring_view::npos || dot + 1 == name.size() ||
        !std::all_of(name.begin() + static_cast<std::ptrdiff_t>(dot) + 1, name.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
      return false;
    name = name.substr(0, dot);
    return true;
  };
  if (!name.ends_with(temp)) return false;
  name.remove_suffix(temp.size());
  if (!number() || !number() || !name.ends_with(ext)) return false;
  name.remove_suffix(ext.size());
  return name.size() >= 18 && name[16] == L'-' && std::all_of(name.begin(), name.end(), [](wchar_t c) {
    return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || c == L'-';
  });
}

// Deletes `file` when it is one, last written an hour ago at least, neither it nor its folder a link. (A writer that lives
// has it open without sharing its deletion: that fails.)
inline void removeAbandonedTemp(const std::filesystem::path& file, std::wstring_view ext, std::wstring_view temp) {
  if (!tempFileName(file.filename().native(), ext, temp)) return;
  constexpr DWORD kNot = FILE_ATTRIBUTE_REPARSE_POINT;
  const DWORD a = GetFileAttributesW(file.c_str()), d = GetFileAttributesW(file.parent_path().c_str());
  if (a == INVALID_FILE_ATTRIBUTES || d == INVALID_FILE_ATTRIBUTES || (a & (kNot | FILE_ATTRIBUTE_DIRECTORY)) != 0 || (d & kNot) != 0) return;
  std::error_code ec;
  const auto at = std::filesystem::last_write_time(file, ec);
  if (ec || std::filesystem::file_time_type::clock::now() - at < std::chrono::hours(1)) return;
  std::filesystem::remove(file, ec);
}

}  // namespace pq::media::detail
