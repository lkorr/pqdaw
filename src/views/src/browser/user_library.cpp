// T5.11: the User Library's files in the views (pq/views/browser/library.h "T5.11").

#include <algorithm>
#include <vector>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#include "pq/core/file_io.h"
#include "pq/document/devices.h"
#include "pq/document/library_files.h"
#include "pq/document/panel.h"
#include "pq/library/index.h"
#include "pq/views/browser/library.h"

namespace pq::views {

namespace fs = std::filesystem;

namespace {

// Whether two files hold the same bytes (sizes first, then 1 MiB chunks).
bool sameFileBytes(const fs::path& a, const fs::path& b) {
  std::error_code ec;
  if (!fs::exists(a, ec) || !fs::exists(b, ec)) return false;
  const auto sa = fs::file_size(a, ec);
  if (ec) return false;
  const auto sb = fs::file_size(b, ec);
  if (ec || sa != sb) return false;
  std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
  if (!fa || !fb) return false;
  std::vector<char> ba(1u << 20), bb(1u << 20);
  for (;;) {
    fa.read(ba.data(), static_cast<std::streamsize>(ba.size()));
    fb.read(bb.data(), static_cast<std::streamsize>(bb.size()));
    const std::streamsize na = fa.gcount(), nb = fb.gcount();
    if (na != nb || std::memcmp(ba.data(), bb.data(), static_cast<size_t>(na)) != 0) return false;
    if (na == 0 || !fa || !fb) return na == nb && fa.eof() == fb.eof();
  }
}

std::string join(std::string_view dir, std::string_view name) {
  std::string s(dir);
  if (!s.empty() && s.back() != '\\' && s.back() != '/') s += '\\';
  s += name;
  return s;
}

int64_t writeTime(std::string_view path) {
  std::error_code ec;
  const auto t = fs::last_write_time(pathFromUtf8(path), ec);
  return ec ? -1 : static_cast<int64_t>(t.time_since_epoch().count());
}

Error noLibrary() { return Error{ErrorCode::NotFound, "no User Library folder", {}}; }

// What a preset is for, from the file's first bytes: its "item" (AQ.7: before the devices), else its device's "patch"
// ("" when not found).
std::string sniffPatch(std::string_view head) {
  size_t k = head.find("\"item\"");
  if (k == std::string_view::npos || k > head.find("\"devices\"")) k = head.find("\"patch\"");
  if (k == std::string_view::npos) return {};
  size_t q = head.find(':', k + 6);
  if (q == std::string_view::npos) return {};
  q = head.find('"', q + 1);
  if (q == std::string_view::npos) return {};
  const size_t e = head.find('"', q + 1);
  if (e == std::string_view::npos) return {};
  return std::string(head.substr(q + 1, e - q - 1));
}

}  // namespace

// pq/views/browser/library.h
std::string safeStem(std::string_view name) {
  std::string s;
  for (const char c : name) s += (c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' ||
                                  c == '?' || c == '*' || (static_cast<unsigned char>(c) < 32))
                                     ? '_'
                                     : c;
  while (!s.empty() && (s.back() == '.' || s.back() == ' ')) s.pop_back();
  // L20: capped (a path segment past ~255 characters cannot be created) and never a reserved device name (CON, NUL,
  // COM1 …: ordinary files on this Windows 11 build, failures on Windows 10).
  if (s.size() > 120) {
    size_t n = 120;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;  // not inside a UTF-8 sequence
    s.resize(n);
  }
  std::string upper;
  for (const char c : s.substr(0, s.find('.'))) upper += static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
  static const char* kReserved[] = {"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7",
                                    "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
  for (const char* r : kReserved)
    if (upper == r) {
      s.insert(0, "_");
      break;
    }
  return s.empty() ? std::string("Untitled") : s;
}

const doc::PresetState* Library::preset(doc::DeviceId d) const {
  const doc::GroupMixIndex* index = ctx_.groupMixes();
  const doc::GroupMixIndex::At at = index != nullptr ? index->find(d) : doc::GroupMixIndex::At{};
  if (at.track == nullptr || at.device->preset.empty()) return nullptr;
  TrackPresets& t = presets_[at.track->id.value];
  if (t.track.get() != at.track) {
    const auto held = [&](const auto& self, const std::vector<doc::TrackPtr>& list) -> doc::TrackPtr {
      for (const doc::TrackPtr& x : list) {
        if (x.get() == at.track) return x;
        if (doc::TrackPtr in = self(self, x->children)) return in;
      }
      return nullptr;
    };
    const doc::Project& p = *ctx_.doc();
    t.track = held(held, p.tracks);
    if (!t.track) t.track = held(held, p.returns);
    if (!t.track) t.track = p.master;
    t.states = doc::presetStates(at.track->devices);
  }
  const auto it = t.states.find(d.value);
  return it != t.states.end() ? &it->second : nullptr;
}

const std::string& Library::presetName(doc::DeviceId d) const {
  static const std::string kNone;
  const doc::PresetState* s = preset(d);
  return s != nullptr ? s->name : kNone;
}

namespace {
// PS.1: a file does not say which preset its device had: its own name does.
void unmark(doc::BlockSet& blocks) {
  for (doc::DevicePtr& d : blocks.devices)
    if (!d->group.valid() && !d->preset.empty()) {
      auto x = std::make_shared<doc::Device>(*d);
      x->preset.clear();
      d = std::move(x);
    }
}
bool isRackItem(std::string_view item) noexcept { return item == doc::kAudioEffectRack || item == doc::kInstrumentRack; }
}  // namespace

std::string Library::presetPath(std::string_view item, std::string_view deviceName, std::string_view name) const {
  if (userLibrary_.empty()) return {};
  return join(isRackItem(item) ? userPath("Racks") : userPath("Presets\\" + safeStem(deviceName)), safeStem(name) + std::string(doc::kPresetExtension));
}

std::vector<Library::UserPreset> Library::userPresets(std::string_view item, std::string_view deviceName) {
  std::vector<UserPreset> out;
  const std::shared_ptr<const library::Index> ix = index();
  if (!ix || userLibrary_.empty()) return out;
  const std::string rel = "Presets\\" + safeStem(deviceName);
  for (uint32_t p = 0; p < ix->places.size(); ++p) {
    if (ix->places[p].kind != library::PlaceKind::UserLibrary) continue;
    const uint32_t top = ix->findDir(p, rel);
    if (top == library::Index::kNone) continue;
    for (uint32_t d = top; d < ix->dirCount() && (d == top || (ix->dirs.place[d] == p && ix->dirs.depth[d] > ix->dirs.depth[top])); ++d)  // (depth-first)
      for (uint32_t e = ix->dirs.firstEntry[d], n = e + ix->dirs.entryCount[d]; e < n; ++e) {
        if (ix->kind(e) != library::ItemKind::Preset) continue;
        std::string path = ix->path(e);
        if (presetPatch(path) == item) out.push_back({std::string(ix->stem(e)), std::move(path)});
      }
  }
  std::sort(out.begin(), out.end(), [](const UserPreset& a, const UserPreset& b) { return library::compareFolded(a.name, b.name) < 0; });
  return out;
}

std::string Library::userPath(std::string_view sub) const {
  if (userLibrary_.empty()) return {};
  std::string s = join(userLibrary_, sub);
  std::replace(s.begin(), s.end(), '/', '\\');
  return s;
}

std::string Library::uniqueFile(std::string_view dir, std::string_view stem, std::string_view ext) {
  const std::string base = safeStem(stem);
  std::error_code ec;
  for (int n = 1;; ++n) {
    const std::string name = n == 1 ? base + std::string(ext) : base + " " + std::to_string(n) + std::string(ext);
    const std::string p = join(dir, name);
    if (!fs::exists(pathFromUtf8(p), ec)) return p;
  }
}

Result<std::string> Library::savePreset(const doc::Device& d, std::string_view deviceName, std::string_view name,
                                        std::span<const uint8_t> pluginState, bool replace) {
  if (userLibrary_.empty()) return noLibrary();
  const std::string dir = userPath("Presets\\" + safeStem(deviceName));
  const std::string stem(name.empty() ? deviceName : name);
  const std::string path = replace ? presetPath(d.patch, deviceName, stem) : uniqueFile(dir, stem, doc::kPresetExtension);
  const std::string shown = utf8Of(pathFromUtf8(path).stem());
  doc::Device plain = d;
  plain.preset.clear();
  auto text = doc::serializePreset(plain, shown, pluginState);
  if (!text) return std::move(text).error();
  if (Status s = doc::writeTextFileAtomic(path, *text); !s) return std::move(s).error();
  return path;
}

Result<std::string> Library::savePreset(doc::BlockSet blocks, std::string_view item, std::string_view deviceName, std::string_view name,
                                        bool replace) {
  if (userLibrary_.empty()) return noLibrary();
  const std::string_view stem = name.empty() ? deviceName : name;
  const std::string path = replace ? presetPath(item, deviceName, stem)
                                   : uniqueFile(isRackItem(item) ? userPath("Racks") : userPath("Presets\\" + safeStem(deviceName)), stem,
                                                doc::kPresetExtension);
  unmark(blocks);
  // (A rack's macros may stand before its chains in the track's list: the file starts with a chain.)
  std::stable_partition(blocks.devices.begin(), blocks.devices.end(),
                        [](const doc::DevicePtr& d) { return !d->group.valid() && doc::isGroupDevice(*d); });
  auto text = doc::serializeGroupPreset(blocks, utf8Of(pathFromUtf8(path).stem()), item);
  if (!text) return std::move(text).error();
  if (Status s = doc::writeTextFileAtomic(path, *text); !s) return std::move(s).error();
  return path;
}

Result<std::string> Library::saveGroupPreset(const doc::BlockSet& blocks, std::string_view name) {
  if (userLibrary_.empty()) return noLibrary();
  const std::string path = uniqueFile(userPath("Groups"), name.empty() ? std::string_view("Group") : name, doc::kPresetExtension);
  doc::BlockSet plain = blocks;
  unmark(plain);
  auto text = doc::serializeGroupPreset(plain, utf8Of(pathFromUtf8(path).stem()));
  if (!text) return std::move(text).error();
  if (Status s = doc::writeTextFileAtomic(path, *text); !s) return std::move(s).error();
  return path;
}

std::string Library::defaultPresetPath(std::string_view deviceName) const {
  if (userLibrary_.empty()) return {};
  return userPath("Defaults\\" + safeStem(deviceName) + std::string(doc::kPresetExtension));
}

Result<std::string> Library::saveDefaultPreset(const doc::Device& d, std::string_view deviceName,
                                               std::span<const uint8_t> pluginState) {
  if (userLibrary_.empty()) return noLibrary();
  const std::string path = defaultPresetPath(deviceName);
  doc::Device plain = d;
  plain.preset.clear();
  auto text = doc::serializePreset(plain, deviceName, pluginState);
  if (!text) return std::move(text).error();
  if (Status s = doc::writeTextFileAtomic(path, *text); !s) return std::move(s).error();
  presetCache_.erase(library::foldedPathKey(path));
  return path;
}

Result<std::string> Library::saveDefaultPreset(const doc::BlockSet& blocks, std::string_view item, std::string_view deviceName) {
  if (userLibrary_.empty()) return noLibrary();
  const std::string path = defaultPresetPath(deviceName);
  doc::BlockSet plain = blocks;
  unmark(plain);
  auto text = doc::serializeGroupPreset(plain, deviceName, item);
  if (!text) return std::move(text).error();
  if (Status s = doc::writeTextFileAtomic(path, *text); !s) return std::move(s).error();
  presetCache_.erase(library::foldedPathKey(path));
  return path;
}

Library::CachedPreset* Library::cachedPreset(const std::string& path) {
  const std::string key = library::foldedPathKey(path);
  const int64_t t = writeTime(path);
  if (t < 0) {
    presetCache_.erase(key);
    return nullptr;
  }
  CachedPreset& c = presetCache_[key];
  if (c.mtime != t) {
    c = CachedPreset{};
    c.mtime = t;
  }
  return &c;
}

const Library::CachedPreset* Library::defaultPresetFile(std::string_view deviceName) {
  const std::string path = defaultPresetPath(deviceName);
  CachedPreset* c = path.empty() ? nullptr : cachedPreset(path);
  if (c == nullptr || c->read) return c;
  c->read = true;  // (one that does not parse is not tried again until the file changes)
  if (auto text = doc::readTextFile(path))
    if (auto f = doc::parsePreset(*text, path)) {
      c->item = std::move(f->item);
      c->device = f->device;
      if (f->groupPreset()) c->blocks = std::make_shared<const doc::BlockSet>(std::move(f->blocks));
    }
  return c;
}

doc::DevicePtr Library::defaultPreset(std::string_view deviceName, std::string_view patch) {
  const CachedPreset* c = defaultPresetFile(deviceName);
  return c != nullptr && c->device && c->device->patch == patch ? c->device : nullptr;
}

std::shared_ptr<const doc::BlockSet> Library::defaultBlocks(std::string_view deviceName, std::string_view item) {
  const CachedPreset* c = defaultPresetFile(deviceName);
  return c != nullptr && c->item == item ? c->blocks : nullptr;
}

Result<std::string> Library::saveTuning(const doc::TuningFile& f) {
  if (userLibrary_.empty()) return noLibrary();
  const std::string path = uniqueFile(userPath("Tunings"), f.name, doc::kTuningExtension);
  auto text = doc::serializeTuning(f);
  if (!text) return std::move(text).error();
  if (Status s = doc::writeTextFileAtomic(path, *text); !s) return std::move(s).error();
  return path;
}

// ---- WT.7: user wavetables ----

std::vector<Library::UserWavetable> Library::userWavetables() const {
  std::vector<UserWavetable> out;
  if (userLibrary_.empty()) return out;
  std::error_code ec;
  fs::directory_iterator it(pathFromUtf8(userPath("Wavetables")), ec), end;
  for (; !ec && it != end; it.increment(ec)) {
    const fs::path& p = it->path();
    if (utf8Of(p.extension()) != doc::kWavetableExtension || !it->is_regular_file(ec)) continue;
    out.push_back({utf8Of(p.stem()), utf8Of(p)});
  }
  auto fold = [](const std::string& x) {
    std::string f(x);
    for (char& c : f) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return f;
  };
  std::sort(out.begin(), out.end(), [&](const UserWavetable& a, const UserWavetable& b) {
    const std::string fa = fold(a.name), fb = fold(b.name);
    return fa != fb ? fa < fb : a.name < b.name;
  });
  return out;
}

std::string Library::wavetablePath(std::string_view name) const {
  if (userLibrary_.empty()) return {};
  return join(userPath("Wavetables"), safeStem(name) + std::string(doc::kWavetableExtension));
}

Result<std::string> Library::saveWavetable(std::string_view name, const meta::DataPtr& table) {
  if (userLibrary_.empty()) return noLibrary();
  const std::string path = wavetablePath(name);
  auto text = doc::serializeWavetable({utf8Of(pathFromUtf8(path).stem()), table});
  if (!text) return std::move(text).error();
  if (Status s = doc::writeTextFileAtomic(path, *text); !s) return std::move(s).error();
  return path;
}

Result<doc::WavetableFile> Library::readWavetable(std::string_view pathUtf8) const {
  auto text = doc::readTextFile(pathUtf8);
  if (!text) return std::move(text).error();
  return doc::parseWavetable(*text, pathUtf8);
}

Status Library::deleteWavetable(std::string_view pathUtf8) {
  std::error_code ec;
  if (!fs::remove(pathFromUtf8(pathUtf8), ec))
    return Error{ec ? ErrorCode::Io : ErrorCode::NotFound, ec ? ec.message() : "the wavetable file is gone", {std::string(pathUtf8), 0, 0}};
  return Ok{};
}

Result<std::string> Library::saveClip(const doc::Project& p, const doc::ClipSlot& c, std::string_view sampleFile,
                                     std::string_view dirIn) {
  std::string dir(dirIn);
  if (dir.empty()) {
    if (userLibrary_.empty()) return noLibrary();
    dir = userPath("Clips");
  }
  std::string name = c.name();
  if (name.empty()) name = c.audio ? "Audio Clip" : "MIDI Clip";
  doc::ClipFile f{name, c, std::nullopt};
  std::error_code ec;
  if (c.audio) {
    const doc::SampleRef* s = doc::findSample(p, c.audio->sample);
    if (!s) return Error{ErrorCode::NotFound, "the clip's sample is not in the project", {}};
    doc::SampleRef copy = *s;
    const fs::path src = pathFromUtf8(sampleFile.empty() ? std::string_view(s->path) : sampleFile);
    if (!fs::exists(src, ec)) return Error{ErrorCode::NotFound, "the clip's sample is missing: " + s->path, {}};
    const std::string srcUtf8 = utf8Of(src);
    std::string target = srcUtf8;
    const auto below = [&srcUtf8](const std::string& base) {
      const std::string rel = doc::relativeLibraryPath(base, srcUtf8);
      return rel.find(':') == std::string::npos && rel.rfind("//", 0) != 0;
    };
    // T5.x-samples-folder: a clip saved to the User Library's Clips/ copies its sample into the Samples folder when
    // one is set (else Clips/Samples/, the T5.11 layout); a clip saved elsewhere keeps its sample next to it.
    const bool toSamplesFolder = !samplesFolder_.empty() && placeKey(dir) == placeKey(userPath("Clips"));
    const std::string samples = toSamplesFolder ? samplesFolder_ : join(dir, "Samples");
    if (!below(dir) && !(toSamplesFolder && below(samples))) {
      fs::create_directories(pathFromUtf8(samples), ec);
      // Reuse a copy with the same name and the same bytes (M5 review M18: name and size alone let two one-shots of
      // one name and length from different packs share a file); else a free name.
      const std::string same = join(samples, utf8Of(src.filename()));
      if (sameFileBytes(pathFromUtf8(same), src)) {
        target = same;
      } else {
        target = uniqueFile(samples, utf8Of(src.stem()), utf8Of(src.extension()));
        fs::copy_file(src, pathFromUtf8(target), fs::copy_options::none, ec);
        if (ec) return Error{ErrorCode::Io, "cannot copy " + srcUtf8 + ": " + ec.message(), {}};
      }
    }
    copy.path = doc::relativeLibraryPath(dir, target);
    f.sample = copy;
  }
  const std::string path = uniqueFile(dir, name, doc::kClipExtension);
  f.name = utf8Of(pathFromUtf8(path).stem());
  auto text = doc::serializeClip(f, &p);
  if (!text) return std::move(text).error();
  if (Status s = doc::writeTextFileAtomic(path, *text); !s) return std::move(s).error();
  return path;
}

Result<doc::ClipFile> Library::readClip(std::string_view path) const {
  auto text = doc::readTextFile(path);
  if (!text) return std::move(text).error();
  auto f = doc::parseClip(*text, path);
  if (!f) return std::move(f).error();
  if (f->sample) f->sample->path = doc::resolveLibraryPath(utf8Of(pathFromUtf8(path).parent_path()), f->sample->path);
  return f;
}

std::string Library::presetPatch(std::string_view path) {
  // The file's own (GU.11: no stock device names a Presets / Defaults folder any more).
  CachedPreset* c = cachedPreset(std::string(path));
  if (c == nullptr) return {};
  if (!c->patch) {
    std::ifstream in(pathFromUtf8(path), std::ios::binary);
    char head[4096];
    in.read(head, sizeof head);
    c->patch = sniffPatch(std::string_view(head, static_cast<size_t>(in.gcount())));
  }
  return *c->patch;
}

}  // namespace pq::views
