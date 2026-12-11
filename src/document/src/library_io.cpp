// T5.11: user-library file I/O and paths (pq/document/library_files.h).

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "pq/core/file_io.h"
#include "pq/document/library_files.h"

namespace pq::doc {

namespace fs = std::filesystem;

namespace {

bool isAbsolute(std::string_view p) {
  if (p.size() >= 2 && p[1] == ':') return true;  // "C:/…"
  return p.size() >= 2 && (p[0] == '/' || p[0] == '\\') && (p[1] == '/' || p[1] == '\\');  // UNC
}

}  // namespace

std::string resolveLibraryPath(std::string_view baseDir, std::string_view stored) {
  std::string s(stored);
  std::replace(s.begin(), s.end(), '\\', '/');
  if (isAbsolute(s) || baseDir.empty()) return s;
  return genericUtf8Of((pathFromUtf8(baseDir) / pathFromUtf8(s)).lexically_normal());
}

std::string relativeLibraryPath(std::string_view baseDir, std::string_view file) {
  const fs::path f = pathFromUtf8(file).lexically_normal();
  if (!baseDir.empty()) {
    const fs::path rel = f.lexically_relative(pathFromUtf8(baseDir).lexically_normal());
    const std::string r = genericUtf8Of(rel);
    if (!rel.empty() && r.rfind("..", 0) != 0 && !isAbsolute(r)) return r;
  }
  return genericUtf8Of(f);
}

Result<std::string> readTextFile(std::string_view pathUtf8) {
  std::ifstream in(pathFromUtf8(pathUtf8), std::ios::binary);
  if (!in) {
    std::error_code ec;
    const bool exists = fs::exists(pathFromUtf8(pathUtf8), ec);
    return Error{exists ? ErrorCode::Io : ErrorCode::NotFound, std::string(exists ? "cannot read " : "no file ") +
                                                                   std::string(pathUtf8), {std::string(pathUtf8), 0, 0}};
  }
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (in.bad()) return Error{ErrorCode::Io, "cannot read " + std::string(pathUtf8), {std::string(pathUtf8), 0, 0}};
  return text;
}

Status writeTextFileAtomic(std::string_view pathUtf8, std::string_view text) {
  const fs::path target = pathFromUtf8(pathUtf8);
  std::error_code ec;
  if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
  return pq::writeFileAtomic(target, text.data(), text.size());  // AU.2: flushed and written through (durable)
}

}  // namespace pq::doc
