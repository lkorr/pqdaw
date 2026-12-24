#pragma once

// AU.2: file helpers. writeFileAtomic is the one durable atomic file write (it replaced four copies: the library index,
// bug reports, library files and plugin states): the bytes go to `<file>.tmp`, are flushed to the disk (FlushFileBuffers), and the temp file replaces
// `file` with MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH). A reader never sees half a file, and a crash or power loss
// leaves either the old file or the new one. Off the audio thread (file I/O). The project file keeps its own writer
// (doc::saveProject: the same steps plus failure injection for its tests).

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "pq/core/result.h"

namespace pq {

// AU.2: UTF-8 <-> std::filesystem::path (it replaced ~25 per-file copies). Paths never go through path::string(),
// which throws on MSVC for characters outside the ANSI code page.
inline std::filesystem::path pathFromUtf8(std::string_view utf8) {
  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}
inline std::string utf8Of(const std::filesystem::path& p) {  // native separators
  const std::u8string u = p.u8string();
  return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}
inline std::string genericUtf8Of(const std::filesystem::path& p) {  // '/' separators
  const std::u8string u = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// Whether something has written to a file since it was read: its size and the time of the last write (100 ns ticks since
// 1601, as media::FileIdentity has them). One attribute read, the file is not opened; none: no file there.
struct FileStamp {
  uint64_t size = 0;
  int64_t mtime = 0;
  bool folder = false;
  friend bool operator==(const FileStamp&, const FileStamp&) = default;
};
std::optional<FileStamp> fileStamp(const std::filesystem::path& file) noexcept;

Status writeFileAtomic(const std::filesystem::path& file, const void* bytes, std::size_t size);

// For files that are the only copy of something (recordings). renameFile: on one volume only, and never over another file.
// std::filesystem::rename does both: between volumes it copies and deletes the source, before the copy is known to be on
// the disk.
Status renameFile(const std::filesystem::path& from, const std::filesystem::path& to);
// A copy under a new name, flushed to the disk and of the source's size; a failed one leaves nothing at `to`.
// `copy` (tests): what copies the bytes, in CopyFileW's place.
Status copyToNewFile(const std::filesystem::path& from, const std::filesystem::path& to,
                     const std::function<bool(const std::filesystem::path& from, const std::filesystem::path& to)>& copy = {});

}  // namespace pq
