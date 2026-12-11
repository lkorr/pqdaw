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

}  // namespace pq
