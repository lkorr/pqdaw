#pragma once

// One directory's entries with their file ids (scan.cpp, song_tree.cpp): one system call per 64 KB of listing, no handle per file.
// SS.1: taken out of DiskSource::list so that the songs folder is read the same way. Not RT code.

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace pq::library::detail {

struct DirEntry {
  std::wstring_view name;
  DWORD attrs = 0;
  uint64_t size = 0;
  int64_t written = 0, created = 0;  // FILETIME
  const uint8_t* id = nullptr;       // 16 bytes; null: the file system has none

  bool directory() const noexcept { return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0; }
};

// Hidden / system entries, dot names and name-surrogate reparse points (junctions, symlinks, mount points) are left
// out; cloud placeholders (OneDrive) are kept but flagged offline so nothing opens (and downloads) them.
inline bool skipEntry(std::wstring_view name, DWORD attrs, DWORD reparseTag) {
  if (name.empty() || name[0] == L'.') return true;
  if (attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) return true;
  if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(reparseTag)) return true;
  return false;
}

inline int64_t fileTime(const FILETIME& t) noexcept {
  return static_cast<int64_t>((uint64_t{t.dwHighDateTime} << 32) | t.dwLowDateTime);
}

// The volume's serial and the directory's own id, from its handle (id: all 0 where there is none).
inline uint64_t volumeOf(HANDLE h, uint8_t id[16]) {
  FILE_ID_INFO fid{};
  if (GetFileInformationByHandleEx(h, FileIdInfo, &fid, sizeof fid)) {
    if (id != nullptr) std::copy(std::begin(fid.FileId.Identifier), std::end(fid.FileId.Identifier), id);
    return fid.VolumeSerialNumber;
  }
  BY_HANDLE_FILE_INFORMATION bh{};
  return GetFileInformationByHandle(h, &bh) ? bh.dwVolumeSerialNumber : 0;
}

// `dir`: a Win32 path (winPath). each(entry) for every entry that is not skipped; `opened(volume, id)` before the first. `restart()`: a
// file system without ids: what was given is given again, without. False: it could not be read (to the end).
template <typename Opened, typename Each, typename Restart>
bool listDirectory(const std::wstring& dir, std::vector<uint8_t>& buffer, Opened&& opened, Each&& each, Restart&& restart) {
  HANDLE h = CreateFileW(dir.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  uint8_t own[16] = {};
  const uint64_t volume = volumeOf(h, own);
  opened(volume, own);
  if (buffer.size() < (64u << 10)) buffer.resize(64u << 10);
  bool first = true;
  for (;;) {
    if (!GetFileInformationByHandleEx(h, first ? FileIdExtdDirectoryRestartInfo : FileIdExtdDirectoryInfo, buffer.data(),
                                      static_cast<DWORD>(buffer.size()))) {
      const DWORD err = GetLastError();
      CloseHandle(h);
      if (err == ERROR_NO_MORE_FILES) return true;
      if (!first || (err != ERROR_INVALID_PARAMETER && err != ERROR_NOT_SUPPORTED && err != ERROR_INVALID_FUNCTION)) return false;
      restart();
      WIN32_FIND_DATAW fd{};
      HANDLE f = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
      if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;  // an empty directory
      do {
        const std::wstring_view name(fd.cFileName);
        if (skipEntry(name, fd.dwFileAttributes, fd.dwReserved0)) continue;
        each(DirEntry{name, fd.dwFileAttributes, (uint64_t{fd.nFileSizeHigh} << 32) | fd.nFileSizeLow, fileTime(fd.ftLastWriteTime),
                      fileTime(fd.ftCreationTime), nullptr});
      } while (FindNextFileW(f, &fd));
      FindClose(f);
      return true;
    }
    first = false;
    const uint8_t* p = buffer.data();
    for (;;) {
      const auto* info = reinterpret_cast<const FILE_ID_EXTD_DIR_INFO*>(p);
      const std::wstring_view name(info->FileName, info->FileNameLength / sizeof(wchar_t));
      if (!skipEntry(name, info->FileAttributes, info->ReparsePointTag))
        each(DirEntry{name, info->FileAttributes, static_cast<uint64_t>(info->EndOfFile.QuadPart), info->LastWriteTime.QuadPart,
                      info->CreationTime.QuadPart, info->FileId.Identifier});
      if (info->NextEntryOffset == 0) break;
      p += info->NextEntryOffset;
    }
  }
}

}  // namespace pq::library::detail
