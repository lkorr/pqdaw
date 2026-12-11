#pragma once

// AU.2: the one durable atomic file write (it replaced four copies: the library index, bug reports, library files and
// plugin states): the bytes go to `<file>.tmp`, are flushed to the disk (FlushFileBuffers), and the temp file replaces
// `file` with MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH). A reader never sees half a file, and a crash or power loss
// leaves either the old file or the new one. Off the audio thread (file I/O). The project file keeps its own writer
// (doc::saveProject: the same steps plus failure injection for its tests).

#include <cstddef>
#include <filesystem>

#include "pq/core/result.h"

namespace pq {

Status writeFileAtomic(const std::filesystem::path& file, const void* bytes, std::size_t size);

}  // namespace pq
