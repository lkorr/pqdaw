// The unused renders of a project's cache/freeze (pq/app/freeze_cache.h).
#include "pq/app/freeze_cache.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>

#include "pq/app/autosave.h"
#include "pq/core/file_io.h"
#include "pq/document/serialize.h"

namespace pq::app {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

struct Files {  // of one track
  std::vector<fs::path> renders;  // and interrupted writes
  std::vector<std::string> names;
  std::optional<fs::path> meta;
  uint64_t bytes = 0;
  fs::file_time_type used = fs::file_time_type::min();
  bool foreign = false;
};

bool digits(std::string_view s) noexcept {
  return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool take(std::string_view& s, std::string_view end) noexcept {
  if (!s.ends_with(end)) return false;
  s.remove_suffix(end.size());
  return true;
}

// Every folder down to `dir` is a folder, none a link (a cloud folder's placeholder counts as one), on a disk of this PC.
bool plainLocalFolder(const fs::path& dir) {
  if (!dir.is_absolute() || GetDriveTypeW(dir.root_path().c_str()) != DRIVE_FIXED) return false;
  fs::path walk = dir.root_path();
  for (const fs::path& e : dir.relative_path()) {
    if (e == "..") return false;
    walk /= e;
    const DWORD a = GetFileAttributesW(walk.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY) == 0 || (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return false;
  }
  return true;
}

// The render a `.json` (writeCacheMeta) names, and its track; nullopt: it is not the app's, or cannot be read.
std::optional<std::pair<uint64_t, std::string>> readMeta(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  const json j = json::parse(ss.str(), nullptr, false);
  if (!j.is_object()) return std::nullopt;
  const auto t = j.find("track"), f = j.find("file");
  if (t == j.end() || !t->is_number_unsigned() || f == j.end() || !f->is_string()) return std::nullopt;
  return std::pair{t->get<uint64_t>(), f->get<std::string>()};
}
bool ownMeta(const fs::path& file, uint32_t track) {
  const auto m = readMeta(file);
  return m && m->first == track && m->second.ends_with(".wav") && freezeFileTrack(m->second) == track;
}

struct File {
  fs::path path;
  std::string name;
  bool plain = false;  // a file, no link, and these are known:
  uint64_t bytes = 0;
  fs::file_time_type used = fs::file_time_type::min();
};
// What is in the folder under names the app could give; nullopt: it could not be read to its end.
std::optional<std::vector<File>> listFiles(const fs::path& dir) {
  std::vector<File> all;
  std::error_code ec;
  fs::directory_iterator it(dir, ec);
  for (const fs::directory_iterator end; !ec && it != end; it.increment(ec)) {
    const std::wstring wide = it->path().filename().wstring();
    if (std::any_of(wide.begin(), wide.end(), [](wchar_t c) { return c < 32 || c > 126; })) continue;  // not the app's
    File f;
    f.path = it->path();
    for (const wchar_t c : wide) f.name += static_cast<char>(c);
    const DWORD a = GetFileAttributesW(f.path.c_str());
    std::error_code sec, tec;
    f.bytes = fs::file_size(f.path, sec);
    f.used = fs::last_write_time(f.path, tec);
    f.plain = a != INVALID_FILE_ATTRIBUTES && (a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0 && !sec && !tec;
    all.push_back(std::move(f));
  }
  if (ec) return std::nullopt;
  return all;
}

// The folder's files by track; nullopt: it could not be read to its end.
std::optional<std::map<uint32_t, Files>> listRenders(const fs::path& dir) {
  std::optional<std::vector<File>> files = listFiles(dir);
  if (!files) return std::nullopt;
  std::map<uint32_t, Files> all;
  for (File& x : *files) {
    const uint32_t track = freezeFileTrack(x.name);
    if (track == 0) continue;
    Files& f = all[track];
    if (!x.plain) {
      f.foreign = true;
      continue;
    }
    f.bytes += x.bytes;
    f.used = std::max(f.used, x.used);
    if (x.name.ends_with(".json")) {
      f.meta = std::move(x.path);
    } else {
      f.renders.push_back(std::move(x.path));
      f.names.push_back(std::move(x.name));
    }
  }
  return all;
}

// Whether the project's folder holds one project file and nothing that looks like another state of it.
bool onlyProjectFile(const fs::path& projectDir) {
  std::error_code ec;
  fs::directory_iterator it(projectDir, ec);
  for (const fs::directory_iterator end; !ec && it != end; it.increment(ec)) {
    std::wstring name = it->path().filename().wstring();
    for (wchar_t& c : name)
      if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    if (name != L"project.pqd" && name.find(L".pqd") != std::wstring::npos) return false;
  }
  return !ec;
}

// Whether some session's autosave is, or may be, one of this project.
bool autosaved(const fs::path& projectDir, const fs::path& unsavedRoot) {
  std::error_code ec;
  if (const auto s = fs::status(unsavedRoot, ec); s.type() == fs::file_type::not_found) return false;  // none ever
  fs::directory_iterator it(unsavedRoot, ec);
  for (const fs::directory_iterator end; !ec && it != end; it.increment(ec)) {
    const fs::path dir = it->path() / pathFromUtf8(kAutosaveFolderName);
    std::error_code sec;
    const auto s = fs::status(dir, sec);
    if (s.type() == fs::file_type::not_found) continue;
    if (sec) return true;
    const Result<AutosaveMeta> m = readAutosaveMeta(dir);
    if (!m) {  // (being written, or damaged: whose it is cannot be told, unless there is no document either)
      std::error_code pec;
      if (fs::status(dir / pathFromUtf8(doc::kProjectFileName), pec).type() != fs::file_type::not_found) return true;
      continue;
    }
    if (m->originDir.empty()) continue;
    const fs::path origin = pathFromUtf8(m->originDir);
    std::error_code oec, eec;
    if (fs::status(origin, oec).type() == fs::file_type::not_found) continue;  // (this project's folder is there)
    if (fs::equivalent(origin, projectDir, eec) || eec) return true;
  }
  return static_cast<bool>(ec);
}

// The tracks frozen in `p`, and the file names its samples have.
void needed(const doc::Project& p, std::set<uint32_t>& tracks, std::set<std::string>& names) {
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    if (t.frozen) tracks.insert(t.id.value);
  });
  for (const doc::SampleRef& r : doc::samplesOf(p)) {
    std::string n = utf8Of(pathFromUtf8(r.path).filename());
    for (char& c : n)
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');  // (the app's names have small letters only)
    names.insert(std::move(n));
  }
}

// ... and in the saved project; false: there may be another state of it that cannot be asked.
bool neededOnDisk(const fs::path& projectDir, const FreezeCacheRules& rules, std::set<uint32_t>& tracks, std::set<std::string>& names) {
  if (rules.unsavedRoot.empty() || !onlyProjectFile(projectDir) || autosaved(projectDir, rules.unsavedRoot)) return false;
  const Result<doc::LoadedProject> saved = doc::loadProject(utf8Of(projectDir));
  if (!saved || !saved->project) return false;
  needed(*saved->project, tracks, names);
  return true;
}

bool othersRun(const FreezeCacheRules& rules) { return rules.otherInstance ? rules.otherInstance() : otherInstanceRuns(); }

}  // namespace

uint32_t freezeFileTrack(std::string_view name) noexcept {
  (void)take(name, ".part");
  const bool meta = take(name, ".json");
  if (!meta) {
    if (!take(name, ".wav") || name.size() < 18) return 0;
    const std::string_view hex = name.substr(name.size() - 16);
    if (!std::all_of(hex.begin(), hex.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) return 0;
    name.remove_suffix(16);
    if (!take(name, "-")) return 0;
    const size_t dash = name.find('-');
    if (dash == std::string_view::npos || !digits(name.substr(dash + 1)) || name.size() - dash - 1 > 7) return 0;
    name = name.substr(0, dash);
  }
  if (!digits(name) || name.front() == '0') return 0;
  uint32_t id = 0;
  const auto r = std::from_chars(name.data(), name.data() + name.size(), id);
  return r.ec == std::errc{} ? id : 0;
}

uint32_t strayFileTrack(std::string_view name) {
  if (!take(name, ".part")) return name.ends_with(".wav") ? freezeFileTrack(name) : 0;
  if (name.ends_with(".wav")) return freezeFileTrack(name);
  if (take(name, ".a") || take(name, ".b")) return name.ends_with(".wav") ? freezeFileTrack(name) : 0;
  if (!take(name, ".json")) return 0;
  const std::string stem(name);
  const uint32_t frozen = freezeFileTrack(stem + ".json");
  return frozen != 0 ? frozen : freezeFileTrack(stem + ".wav");  // (a sleeping track's has its render's name)
}

bool otherInstanceRuns() {
  wchar_t self[32768];
  const DWORD n = GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
  if (n == 0 || n >= std::size(self)) return true;
  const std::wstring own = fs::path(self).filename().wstring();
  const HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (h == INVALID_HANDLE_VALUE) return true;
  PROCESSENTRY32W e{};
  e.dwSize = sizeof e;
  bool other = false;
  BOOL more = Process32FirstW(h, &e);
  const bool read = more != 0;
  for (; more != 0 && !other; more = Process32NextW(h, &e))
    other = e.th32ProcessID != GetCurrentProcessId() && (_wcsnicmp(e.szExeFile, L"pqdaw", 5) == 0 || _wcsicmp(e.szExeFile, own.c_str()) == 0);
  const bool complete = other || GetLastError() == ERROR_NO_MORE_FILES;
  CloseHandle(h);
  return other || !read || !complete;
}

uint64_t trimUnusedRenders(const fs::path& projectDir, std::span<const doc::Snapshot> docs, const FreezeCacheRules& rules) {
  const fs::path dir = fs::path(projectDir / "cache" / "freeze").make_preferred();
  if (docs.empty() || rules.unsavedRoot.empty() || !plainLocalFolder(dir)) return 0;
  std::optional<std::map<uint32_t, Files>> all = listRenders(dir);
  if (!all) return 0;
  std::set<uint32_t> tracks;
  std::set<std::string> names;
  for (const doc::Snapshot& d : docs)
    if (d) needed(*d, tracks, names);
  const auto drop = [&] {
    std::erase_if(*all, [&](const auto& e) {
      const Files& f = e.second;
      return f.foreign || tracks.count(e.first) != 0 || std::any_of(f.names.begin(), f.names.end(), [&](const std::string& n) { return names.count(n) != 0; });
    });
  };
  // What is due, the least recently used first. The unused ones that stay count for the limit.
  const auto now = fs::file_time_type::clock::now();
  const auto due = [&] {
    std::vector<std::pair<uint32_t, const Files*>> v;
    uint64_t total = 0;
    for (const auto& [id, f] : *all) {
      total += f.bytes;
      v.emplace_back(id, &f);
    }
    std::stable_sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second->used < b.second->used; });
    size_t n = 0;
    for (; n < v.size(); ++n) {
      const Files& f = *v[n].second;
      if (now - f.used < rules.newest || (now - f.used < rules.oldest && total <= rules.limit)) break;
      total -= f.bytes;
    }
    v.resize(n);
    return v;
  };
  drop();
  if (due().empty()) return 0;
  // Something would go: now what costs more to find out.
  if (!neededOnDisk(projectDir, rules, tracks, names)) return 0;
  for (auto& [id, f] : *all)
    if (f.meta && !ownMeta(*f.meta, id)) f.foreign = true;
  drop();
  uint64_t gone = 0;
  for (const auto& [id, f] : due()) {
    if (othersRun(rules)) break;
    if (rules.inUse && rules.inUse(id)) continue;
    bool left = false;  // a render that is still being read: its `.json` stays with it
    const auto remove = [&](const fs::path& p) {
      std::error_code ec;
      if (fs::remove(p, ec) && !ec) ++gone;
      else left = true;
    };
    for (const fs::path& p : f->renders) remove(p);
    if (!left && f->meta) remove(*f->meta);
  }
  return gone;
}

uint64_t sweepStrayRenders(const fs::path& folder, const fs::path& projectDir, std::span<const doc::Snapshot> docs,
                           const FreezeCacheRules& rules, const std::function<bool(const fs::path&)>& remove) {
  const fs::path dir = fs::path(folder).make_preferred();
  if (!plainLocalFolder(dir)) return 0;
  std::optional<std::vector<File>> files = listFiles(dir);
  if (!files) return 0;
  const auto now = fs::file_time_type::clock::now();
  std::vector<const File*> strays;
  for (const File& f : *files)
    if (f.plain && strayFileTrack(f.name) != 0 && now - f.used >= rules.stray) strays.push_back(&f);
  if (strays.empty()) return 0;
  std::set<std::string> names;  // the renders the `.json` files name
  std::set<uint32_t> tracks;    // of a `.json` that does not say which
  for (const File& f : *files) {
    if (!f.name.ends_with(".json")) continue;
    if (const auto m = f.plain ? readMeta(f.path) : std::nullopt) {
      names.insert(m->second);
      continue;
    }
    if (const uint32_t t = strayFileTrack(f.name + ".part"); t != 0) tracks.insert(t);
  }
  const auto drop = [&] {
    std::erase_if(strays, [&](const File* f) { return names.count(f->name) != 0 || tracks.count(strayFileTrack(f->name)) != 0; });
  };
  drop();
  if (strays.empty()) return 0;
  if (!projectDir.empty()) {
    std::set<uint32_t> frozen;  // (theirs is the render the `.json` names)
    for (const doc::Snapshot& d : docs)
      if (d) needed(*d, frozen, names);
    if (docs.empty() || !neededOnDisk(projectDir, rules, frozen, names)) return 0;
    drop();
  }
  uint64_t gone = 0;
  for (const File* f : strays) {
    if (othersRun(rules)) break;
    // The path as the caller writes it: it is compared with the files in use.
    if (remove(folder / f->path.filename())) ++gone;
  }
  return gone;
}

}  // namespace pq::app
