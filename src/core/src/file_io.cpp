// pq/core/file_io.h

#include "pq/core/file_io.h"

#include <algorithm>
#include <cstdint>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace pq {

namespace {

std::string utf8(const std::filesystem::path& p) {
  const std::u8string u = p.u8string();
  return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

Status fail(const char* what, const std::filesystem::path& p, DWORD code) {
  return Error{ErrorCode::Io, std::string(what) + " " + utf8(p) + " (error " + std::to_string(code) + ")", {utf8(p), 0, 0}};
}

}  // namespace

std::optional<FileStamp> fileStamp(const std::filesystem::path& file) noexcept {
  WIN32_FILE_ATTRIBUTE_DATA a{};
  if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &a) == 0) return std::nullopt;
  FileStamp s;
  s.folder = (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  s.size = (static_cast<uint64_t>(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
  s.mtime = static_cast<int64_t>((static_cast<uint64_t>(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime);
  return s;
}

Status writeFileAtomic(const std::filesystem::path& file, const void* bytes, std::size_t size) {
  std::filesystem::path tmp = file;
  tmp += L".tmp";
  HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return fail("cannot create", tmp, GetLastError());
  const auto* p = static_cast<const uint8_t*>(bytes);
  std::size_t left = size;
  DWORD code = 0;
  while (left > 0 && code == 0) {
    const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(left, 1u << 30));
    DWORD written = 0;
    if (!WriteFile(h, p, chunk, &written, nullptr)) code = GetLastError();
    else if (written != chunk) code = ERROR_WRITE_FAULT;
    p += chunk;
    left -= chunk;
  }
  if (code == 0 && !FlushFileBuffers(h)) code = GetLastError();
  if (!CloseHandle(h) && code == 0) code = GetLastError();
  if (code != 0) {
    DeleteFileW(tmp.c_str());
    return fail("cannot write", tmp, code);
  }
  if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    code = GetLastError();
    DeleteFileW(tmp.c_str());
    return fail("cannot replace", file, code);
  }
  return Ok{};
}

Status renameFile(const std::filesystem::path& from, const std::filesystem::path& to) {
  if (!MoveFileExW(from.c_str(), to.c_str(), 0)) return fail("cannot move", from, GetLastError());
  return Ok{};
}

Status copyToNewFile(const std::filesystem::path& from, const std::filesystem::path& to,
                     const std::function<bool(const std::filesystem::path& from, const std::filesystem::path& to)>& copy) {
  if (copy ? !copy(from, to) : !CopyFileW(from.c_str(), to.c_str(), TRUE)) return fail("cannot copy", from, GetLastError());
  DWORD code = 0;
  WIN32_FILE_ATTRIBUTE_DATA source{};
  LARGE_INTEGER size{};
  if (!GetFileAttributesExW(from.c_str(), GetFileExInfoStandard, &source)) code = GetLastError();
  HANDLE h = CreateFileW(to.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (code == 0) code = GetLastError();
  } else {
    if (code == 0 && (!FlushFileBuffers(h) || !GetFileSizeEx(h, &size))) code = GetLastError();
    if (code == 0 && (static_cast<DWORD>(size.HighPart) != source.nFileSizeHigh || size.LowPart != source.nFileSizeLow)) code = ERROR_WRITE_FAULT;
    CloseHandle(h);
  }
  if (code != 0) {
    DeleteFileW(to.c_str());  // (made above: it was no other file)
    return fail("cannot write", to, code);
  }
  return Ok{};
}

}  // namespace pq
