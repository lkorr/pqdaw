// TB.9: the clipboards of all open projects. See pq/views/clipboards.h.

#include "pq/views/clipboards.h"

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace pq::views {

namespace fs = std::filesystem;

namespace {
fs::path pathOf(std::string_view utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(s.begin(), s.end());
}
wchar_t folded(wchar_t c) { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c; }
}  // namespace

bool insideFolder(std::string_view path, std::string_view dir) {
  if (path.empty() || dir.empty()) return false;
  const std::wstring p = pathOf(path).lexically_normal().generic_wstring();
  std::wstring d = pathOf(dir).lexically_normal().generic_wstring();
  if (d.back() != L'/') d += L'/';
  return p.size() > d.size() && std::equal(d.begin(), d.end(), p.begin(), [](wchar_t a, wchar_t b) { return folded(a) == folded(b); });
}

Result<std::string> linkOrCopy(std::string_view pathUtf8, std::string_view dirUtf8) {
  const fs::path from = pathOf(pathUtf8), dir = pathOf(dirUtf8);
  std::error_code ec;
  fs::create_directories(dir, ec);
  fs::path to = dir / from.filename();
  for (int n = 2; fs::exists(to, ec); ++n) to = dir / fs::path(from.stem().wstring() + L" (" + std::to_wstring(n) + L")" + from.extension().wstring());
  fs::create_hard_link(from, to, ec);
  if (ec) {
    ec.clear();
    fs::copy_file(from, to, ec);  // another drive, or one without links
  }
  if (ec) return Error{ErrorCode::Io, "could not copy " + utf8Of(from.filename()) + " to " + utf8Of(dir) + ": " + ec.message(), {}};
  return utf8Of(to);
}

Clipboards::~Clipboards() {
  blocks = {};
  clips = {};
  sweep();
}

void Clipboards::keepTakes(std::vector<doc::CarriedSample>& samples, std::string_view unsavedRoot) {
  if (folder_.empty() || unsavedRoot.empty()) return;
  for (doc::CarriedSample& s : samples) {
    if (!insideFolder(s.ref.path, unsavedRoot)) continue;
    std::error_code ec;
    if (!fs::exists(pathOf(s.ref.path), ec)) continue;  // (pasted as a missing sample)
    s.take = true;  // also without a link of its own (the drive is full): the paste takes it from there, or refuses
    Result<std::string> to = linkOrCopy(s.ref.path, folder_);
    if (!to) continue;
    made_ = true;
    links_.push_back(*to);
    s.ref.path = std::move(*to);
  }
}

void Clipboards::sweep() {
  const auto used = [&](const std::string& path) {
    const auto is = [&](const doc::CarriedSample& s) { return s.ref.path == path; };
    return std::any_of(blocks.samples.begin(), blocks.samples.end(), is) || std::any_of(clips.samples.begin(), clips.samples.end(), is);
  };
  std::erase_if(links_, [&](const std::string& path) {
    if (used(path)) return false;
    std::error_code ec;
    fs::remove(pathOf(path), ec);
    return !ec;
  });
  std::error_code ec;
  if (links_.empty() && made_) {  // the folders keepTakes made (only when nothing else is in them)
    made_ = false;
    const fs::path folder = pathOf(folder_), cache = folder.parent_path();
    fs::remove(folder, ec);
    if (cache.filename() == "cache") fs::remove(cache, ec), fs::remove(cache.parent_path(), ec);
  }
}

}  // namespace pq::views
