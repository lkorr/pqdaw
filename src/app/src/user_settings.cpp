// User settings (T3.18): pq/app/user_settings.h describes the file.
#include "pq/core/file_io.h"
#include "pq/app/user_settings.h"
#include "pq/ui/theme.h"  // TH.1 (before windows.h: rpcndr.h defines `small`)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <utility>

#include <nlohmann/json.hpp>

#include "pq/meta/registry.h"
#include "pq/meta/user_defaults.h"

namespace pq::app {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

Error settingsError(ErrorCode c, const std::string& m) { return Error{c, "settings: " + m, {}}; }

}  // namespace

std::string userSettingsDir() {
  if (const char* env = std::getenv("PQ_SETTINGS_DIR"); env && *env) return env;
  wchar_t buf[32768];
  const DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, static_cast<DWORD>(std::size(buf)));
  if (n > 0 && n < std::size(buf)) return utf8Of(fs::path(buf) / "pqdaw");
  return "pqdaw-settings";
}

std::string userSettingsPath() { return utf8Of(pathFromUtf8(userSettingsDir()) / "settings.json"); }

std::string audioSettingsJson(const views::AudioSettings& s) {
  json a;
  a["driver"] = views::audioDriverTypeKey(s.driver);
  a["outputDevice"] = s.outputDevice;
  a["outputName"] = s.outputName;
  a["inputDevice"] = s.inputDevice;
  a["inputName"] = s.inputName;
  a["sampleRate"] = s.sampleRate;
  a["bufferFrames"] = s.bufferFrames;
  a["outputChannels"] = s.outputChannels;
  a["cueOutput"] = s.cueOutput;  // T5.10
  a["audioThreads"] = s.audioThreads;  // MT.1 (0: Auto)
  a["streamCopy"] = s.streamCopy;  // DO.1
  a["streamCopyName"] = s.streamCopyName;
  return a.dump(2, ' ', false, json::error_handler_t::replace);  // never throws on a bad driver-name byte
}

Result<LoadedAudioSettings> loadAudioSettings(const std::string& path) {
  std::ifstream in(pathFromUtf8(path), std::ios::binary);
  if (!in) return settingsError(ErrorCode::NotFound, "no settings file at " + path);
  std::ostringstream ss;
  ss << in.rdbuf();
  json root = json::parse(ss.str(), nullptr, false);
  if (root.is_discarded() || !root.is_object()) return settingsError(ErrorCode::Parse, path + " is not a JSON object");
  auto it = root.find("audio");
  if (it == root.end() || !it->is_object()) return settingsError(ErrorCode::NotFound, path + " has no \"audio\" section");
  const json& a = *it;
  LoadedAudioSettings out;
  views::AudioSettings& s = out.settings;
  auto str = [&](const char* key, std::string& dst) {
    auto f = a.find(key);
    if (f == a.end()) return;
    if (f->is_string()) dst = f->get<std::string>();
    else out.warnings.push_back(std::string("audio.") + key + " is not a string");
  };
  auto num = [&](const char* key, uint32_t& dst, uint32_t lo, uint32_t hi) {
    auto f = a.find(key);
    if (f == a.end()) return;
    if (f->is_number_unsigned() && f->get<uint64_t>() >= lo && f->get<uint64_t>() <= hi) dst = f->get<uint32_t>();
    else out.warnings.push_back(std::string("audio.") + key + " is out of range");
  };
  std::string driver;
  str("driver", driver);
  if (!driver.empty() && !views::parseAudioDriverType(driver, s.driver)) out.warnings.push_back("audio.driver '" + driver + "' is unknown");
  str("outputDevice", s.outputDevice);
  str("outputName", s.outputName);
  str("inputDevice", s.inputDevice);
  str("inputName", s.inputName);
  num("sampleRate", s.sampleRate, 8000, 768000);
  num("bufferFrames", s.bufferFrames, 16, 8192);
  num("outputChannels", s.outputChannels, 1, 64);
  num("cueOutput", s.cueOutput, 0, 31);  // T5.10
  num("audioThreads", s.audioThreads, 0, 64);  // MT.1
  str("streamCopy", s.streamCopy);  // DO.1
  str("streamCopyName", s.streamCopyName);
  return out;
}

namespace {

// Replaces one top-level section of the settings file (the others are kept), atomically. With `field`, replaces only
// that field of the section (its other fields are kept).
Status saveSection(const std::string& path, const char* key, json section, const char* field = nullptr) {
  static std::mutex writing;  // VS.0: a read-modify-write of the whole file, from the UI thread and ViewPrefsSaver's
  std::lock_guard lock(writing);
  const fs::path p = pathFromUtf8(path);
  json root = json::object();
  {
    std::ifstream in(p, std::ios::binary);
    if (in) {
      std::ostringstream ss;
      ss << in.rdbuf();
      json old = json::parse(ss.str(), nullptr, false);
      if (!old.is_discarded() && old.is_object()) root = std::move(old);  // keep the other sections
    }
  }
  root["schemaVersion"] = 1;
  if (field) {
    if (!root[key].is_object()) root[key] = json::object();
    root[key][field] = std::move(section);
  } else {
    root[key] = std::move(section);
  }
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  const fs::path tmp = fs::path(p).concat(L".tmp");
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return settingsError(ErrorCode::Io, "cannot write " + utf8Of(tmp));
    out << root.dump(2, ' ', false, json::error_handler_t::replace) << "\n";
    out.flush();
    if (!out) return settingsError(ErrorCode::Io, "cannot write " + utf8Of(tmp));
  }
  {  // flush to disk before the rename, so the replacement is never an empty file after a power loss
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      FlushFileBuffers(h);
      CloseHandle(h);
    }
  }
  if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    return settingsError(ErrorCode::Io, "cannot replace " + path + " (error " + std::to_string(GetLastError()) + ")");
  return Ok{};
}

}  // namespace

Status saveAudioSettings(const std::string& path, const views::AudioSettings& s) {
  return saveSection(path, "audio", json::parse(audioSettingsJson(s)));
}

namespace {
// BR20.E: the themeParts keys, per ui::ThemeStylePart.
constexpr std::string_view kThemePartKeys[] = {"cable", "frame", "knob", "background", "device", "readout", "collapsed", "trim"};
static_assert(std::size(kThemePartKeys) == ui::kThemeStyleParts);
// T6.8: the default warp mode in the settings file (the project file's names, serialize.cpp).
constexpr const char* kWarpNames[] = {"off", "rePitch", "beats", "tones", "texture", "complex", "complexPro"};
static_assert(std::size(kWarpNames) == static_cast<size_t>(doc::kLastAudioWarp) + 1);
}  // namespace

namespace {
// EX.2: the Export Audio window's choices (views "export" object).
constexpr const char* kExportTrackNames[] = {"master", "allTracks", "selected"};
constexpr const char* kExportRangeNames[] = {"song", "loop", "timeSelection"};
constexpr const char* kExportBitNames[] = {"pcm16", "pcm24", "float32"};
constexpr const char* kExportDitherNames[] = {"none", "tpdf", "shaped"};
constexpr const char* kExportFormatNames[] = {"wav", "flac"};

template <class E, size_t N>
void readEnum(const json& o, const char* key, const char* const (&names)[N], E& out) {
  const auto f = o.find(key);
  if (f == o.end() || !f->is_string()) return;
  const std::string v = f->get<std::string>();
  for (size_t i = 0; i < N; ++i)
    if (v == names[i]) out = static_cast<E>(i);
}

views::ExportPrefs exportPrefsOf(const json& o) {
  views::ExportPrefs p;
  readEnum(o, "tracks", kExportTrackNames, p.tracks);
  readEnum(o, "range", kExportRangeNames, p.range);
  readEnum(o, "bits", kExportBitNames, p.bits);
  readEnum(o, "dither", kExportDitherNames, p.dither);
  readEnum(o, "format", kExportFormatNames, p.format);
  if (p.format == views::ExportFileFormat::Flac && p.bits == views::ExportBitDepth::Float32)
    p.bits = views::ExportBitDepth::Pcm24;  // EX.3: FLAC is 16 or 24-bit
  if (const auto f = o.find("includeReturnsMaster"); f != o.end() && f->is_boolean()) p.includeReturnsMaster = f->get<bool>();
  if (const auto f = o.find("renderAsLoop"); f != o.end() && f->is_boolean()) p.renderAsLoop = f->get<bool>();
  if (const auto f = o.find("normalize"); f != o.end() && f->is_boolean()) p.normalize = f->get<bool>();
  if (const auto f = o.find("sampleRate"); f != o.end() && f->is_number_unsigned()) {
    const auto r = f->get<uint64_t>();
    if (r == 0 || (r >= 8000 && r <= 768000)) p.sampleRate = static_cast<uint32_t>(r);
  }
  if (const auto f = o.find("folder"); f != o.end() && f->is_string()) p.folder = f->get<std::string>();
  return p;
}

json exportPrefsJson(const views::ExportPrefs& p) {
  json o = json::object();
  o["tracks"] = kExportTrackNames[static_cast<size_t>(p.tracks)];
  o["range"] = kExportRangeNames[static_cast<size_t>(p.range)];
  o["includeReturnsMaster"] = p.includeReturnsMaster;
  o["renderAsLoop"] = p.renderAsLoop;
  o["format"] = kExportFormatNames[static_cast<size_t>(p.format)];
  o["sampleRate"] = p.sampleRate;
  o["bits"] = kExportBitNames[static_cast<size_t>(p.bits)];
  o["dither"] = kExportDitherNames[static_cast<size_t>(p.dither)];
  o["normalize"] = p.normalize;
  o["folder"] = p.folder;
  return o;
}
}  // namespace

views::ViewPrefs loadViewPrefs(const std::string& path, const views::ShelvedViews& shelved) {
  views::ViewPrefs prefs;
  prefs.circuitLayout = doc::CircuitLayout::Islands;  // IS.14: the app's own default (a view made without settings has the strips)
  std::ifstream in(pathFromUtf8(path), std::ios::binary);
  if (!in) return prefs;
  std::ostringstream ss;
  ss << in.rdbuf();
  const json root = json::parse(ss.str(), nullptr, false);
  if (root.is_discarded() || !root.is_object()) return prefs;
  const auto it = root.find("views");
  if (it == root.end() || !it->is_object()) return prefs;
  if (const auto f = it->find("circuitShowInactive"); f != it->end() && f->is_boolean()) prefs.circuitShowInactive = f->get<bool>();
  if (const auto f = it->find("browserWidth"); f != it->end() && f->is_number()) prefs.browserWidth = f->get<float>();
  if (const auto f = it->find("dragOut24Bit"); f != it->end() && f->is_boolean()) prefs.dragOut24Bit = f->get<bool>();
  // TX.free-rack: the Device view's free-device rack.
  if (const auto f = it->find("freeRackOpen"); f != it->end() && f->is_boolean()) prefs.freeRackOpen = f->get<bool>();
  if (const auto f = it->find("freeRackHeight"); f != it->end() && f->is_number()) prefs.freeRackHeight = f->get<float>();
  if (const auto f = it->find("deviceViewHeight"); f != it->end() && f->is_number()) prefs.deviceViewHeight = f->get<float>();
  // T6.8: Preferences → Warp.
  if (const auto f = it->find("autoWarpLongSamples"); f != it->end() && f->is_boolean()) prefs.autoWarpLongSamples = f->get<bool>();
  if (const auto f = it->find("defaultWarpMode"); f != it->end() && f->is_string()) {
    const std::string m = f->get<std::string>();
    for (uint8_t w = 1; w <= static_cast<uint8_t>(doc::kLastAudioWarp); ++w)
      if (m == kWarpNames[w]) prefs.defaultWarpMode = static_cast<doc::AudioWarp>(w);
  }
  // QZ.1: Quantize Settings (a division that is not offered keeps the default).
  if (const auto f = it->find("audioQuantizeDivision"); f != it->end() && f->is_number_integer())
    for (const int32_t n : views::ViewPrefs::kAudioQuantizeDivisions)
      if (f->get<int64_t>() == n) prefs.audioQuantizeDivision = n;
  if (const auto f = it->find("audioQuantizeAmount"); f != it->end() && f->is_number_integer())
    prefs.audioQuantizeAmount = static_cast<int32_t>(std::clamp<int64_t>(f->get<int64_t>(), 0, 100));
  // T6.7b: Preferences → Record.
  if (const auto f = it->find("recordOffsetMs"); f != it->end() && f->is_number())
    prefs.recordOffsetMs = std::clamp(f->get<float>(), -views::ViewPrefs::kMaxRecordOffsetMs, views::ViewPrefs::kMaxRecordOffsetMs);
  if (const auto f = it->find("autosave"); f != it->end() && f->is_boolean()) prefs.autosave = f->get<bool>();  // AS.1
  // OP.2: Preferences → Display (30 or 60; anything else keeps the default).
  if (const auto f = it->find("readoutHz"); f != it->end() && f->is_number_integer())
    for (const uint32_t hz : views::ViewPrefs::kReadoutRates)
      if (f->get<int64_t>() == static_cast<int64_t>(hz)) prefs.readoutHz = hz;
  // PR.1: Preferences → Display → Clip Editor, and the floating window's place.
  if (const auto f = it->find("clipEditor"); f != it->end() && f->is_string()) prefs.floatingClipEditor = f->get<std::string>() == "floating";
  if (const auto f = it->find("clipWindow"); f != it->end() && f->is_array() && f->size() == 4) {
    float g[4] = {};
    bool ok = true;
    for (size_t i = 0; i < 4; ++i) ok = ok && (*f)[i].is_number() && ((g[i] = std::clamp((*f)[i].get<float>(), 0.0f, 16000.0f)), true);
    if (ok) prefs.clipWindowX = g[0], prefs.clipWindowY = g[1], prefs.clipWindowW = g[2], prefs.clipWindowH = g[3];
  }
  if (const auto f = it->find("clipWindowOpen"); f != it->end() && f->is_boolean()) prefs.clipWindowOpen = f->get<bool>();  // ZW.6
  if (const auto f = it->find("clipWindowPlaced"); f != it->end() && f->is_boolean()) prefs.clipWindowPlaced = f->get<bool>();  // ZW.4
  // ZW.1: Preferences → Display → Sample Editor.
  if (const auto f = it->find("sampleEditor"); f != it->end() && f->is_string()) prefs.sampleWindow = f->get<std::string>() == "zoom";
  // CW.1: Preferences → Display → Circuit, and the floating window's place.
  if (const auto f = it->find("circuit"); f != it->end() && f->is_string()) {  // CW.1, CI.1
    const std::string id = f->get<std::string>();
    for (size_t i = 0; i < views::kCircuitModes; ++i)
      if (id == views::kCircuitModeIds[i]) prefs.circuitMode = static_cast<views::CircuitMode>(i);
  }
  if (const auto f = it->find("circuitPinMixers"); f != it->end() && f->is_boolean()) prefs.circuitPinMixers = f->get<bool>();  // CI.3
  if (const auto f = it->find("circuitLayout"); f != it->end() && f->is_string())  // IS.5
    for (const views::CircuitLayoutChoice& l : views::kCircuitLayoutChoices)
      if (f->get<std::string>() == l.id && (l.layout || !shelved.classicLayout)) prefs.circuitLayout = l.layout;
  if (const auto f = it->find("islandOrder"); f != it->end() && f->is_string())  // IS.16
    for (const views::IslandOrderChoice& o : views::kIslandOrders)
      if (f->get<std::string>() == o.id) prefs.islandOrder = o.order;
  if (const auto f = it->find("circuitWindow"); f != it->end() && f->is_array() && f->size() == 4) {
    float g[4] = {};
    bool ok = true;
    for (size_t i = 0; i < 4; ++i) ok = ok && (*f)[i].is_number() && ((g[i] = std::clamp((*f)[i].get<float>(), 0.0f, 16000.0f)), true);
    if (ok) prefs.circuitWindowX = g[0], prefs.circuitWindowY = g[1], prefs.circuitWindowW = g[2], prefs.circuitWindowH = g[3];
  }
  // VS.2: the Visualizer's place, its splitter, the views it shows.
  if (const auto f = it->find("visualizer"); f != it->end() && f->is_object()) {
    auto number = [&](const char* key, float& to, float hi) {
      if (const auto n = f->find(key); n != f->end() && n->is_number()) to = std::clamp(n->get<float>(), 0.0f, hi);
    };
    number("x", prefs.visualizerX, 16000.0f), number("y", prefs.visualizerY, 16000.0f);
    number("w", prefs.visualizerW, 16000.0f), number("h", prefs.visualizerH, 16000.0f);
    number("split", prefs.visualizerSplit, 16000.0f);
    number("lineDb", prefs.visualizerLineDb, 24.0f), number("lineWidth", prefs.visualizerLineWidth, 5.0f);  // VS.4 (the strip keeps them in its ranges)
    number("brushDb", prefs.visualizerBrushDb, 24.0f);  // VS.16
    if (const auto n = f->find("tilt"); n != f->end() && n->is_number()) prefs.visualizerTilt = std::clamp(n->get<float>(), -3.0f, 6.0f);  // VS.43
    for (const auto& [key, to] : {std::pair{"findSize", &prefs.visualizerFindSize}, std::pair{"mixerH", &prefs.visualizerMixerH}})  // VS.39, VS.34 (as that)
      if (const auto n = f->find(key); n != f->end() && n->is_number()) *to = static_cast<uint8_t>(std::clamp(n->get<float>(), 0.0f, 200.0f));
    if (const auto b = f->find("stereo"); b != f->end() && b->is_boolean()) prefs.visualizerStereo = b->get<bool>();
    if (const auto b = f->find("spectrogram"); b != f->end() && b->is_boolean()) prefs.visualizerSpectrogram = b->get<bool>();
    for (const auto& [key, to] : {std::pair{"summed", &prefs.visualizerSummed}, std::pair{"after", &prefs.visualizerAfter}, std::pair{"cancelled", &prefs.visualizerCancelled},
                                 std::pair{"ahead", &prefs.visualizerAhead}, std::pair{"runs", &prefs.visualizerRuns}, std::pair{"plane", &prefs.visualizerPlane},
                                 std::pair{"follow", &prefs.visualizerFollow}, std::pair{"mixer", &prefs.visualizerMixer},
                                 std::pair{"markLines", &prefs.visualizerMarkLines},
                                 std::pair{"findRegion", &prefs.visualizerFindRegion}})  // VS.12, VS.23, VS.25, VS.33, VS.34, VS.37, VS.39, VS.48
      if (const auto b = f->find(key); b != f->end() && b->is_boolean()) *to = b->get<bool>();
    if (const auto t = f->find("marks"); t != f->end() && t->is_string())  // VS.17
      for (size_t i = 0; i < std::size(views::kMarkLookIds); ++i)
        if (t->get<std::string>() == views::kMarkLookIds[i]) prefs.visualizerMarks = static_cast<views::MarkLook>(i);
    if (const auto t = f->find("markLook"); t != f->end() && t->is_string())
      for (size_t i = 0; i < static_cast<size_t>(views::MarkLook::Off); ++i)
        if (t->get<std::string>() == views::kMarkLookIds[i]) prefs.visualizerMarkLook = static_cast<views::MarkLook>(i);
    if (const auto b = f->find("soloShows"); b != f->end() && b->is_boolean()) prefs.visualizerSoloShows = b->get<bool>();  // VS.19
    if (const auto t = f->find("turn"); t != f->end() && t->is_string())  // VS.10
      for (size_t i = 0; i < std::size(views::kVisualizerTurnIds); ++i)
        if (t->get<std::string>() == views::kVisualizerTurnIds[i]) prefs.visualizerTurn = static_cast<views::VisualizerTurn>(i);
    if (const auto r = f->find("response"); r != f->end() && r->is_object()) {  // VS.3 (the pane keeps them in its options' ranges)
      views::VisualizerResponse& to = prefs.visualizerResponse;
      auto value = [&](const char* key, float& v, float lo, float hi) {
        if (const auto n = r->find(key); n != r->end() && n->is_number()) v = std::clamp(n->get<float>(), lo, hi);
      };
      value("attack", to.attackMs, 1.0f, 3000.0f), value("release", to.releaseMs, 1.0f, 3000.0f), value("width", to.widthMs, 1.0f, 3000.0f);
      value("floor", to.floorDb, -120.0f, 0.0f), value("ceiling", to.ceilDb, -120.0f, 0.0f);
      value("contrast", to.contrast, 0.0f, 100.0f);
      if (const auto b = r->find("hold"); b != r->end() && b->is_boolean()) to.hold = b->get<bool>();
    }
  }
  if (const auto f = it->find("theme"); f != it->end() && f->is_string())  // TH.1 (an unknown id: the default)
    prefs.theme = std::string(ui::themePreset(f->get<std::string>()).id);
  // BR20.E: the parts chosen over the preset ({"palette": a preset id, "knob": "orb", ...}; a missing or unknown one: the
  // preset's).
  if (const auto f = it->find("themeParts"); f != it->end() && f->is_object()) {
    if (const auto pal = f->find("palette"); pal != f->end() && pal->is_string() && ui::themePreset(pal->get<std::string>()).id == pal->get<std::string>())
      prefs.themeParts.palette = pal->get<std::string>();
    for (size_t i = 0; i < ui::kThemeStyleParts; ++i) {
      const auto v = f->find(std::string(kThemePartKeys[i]));
      if (v == f->end() || !v->is_string()) continue;
      const auto choices = ui::themeStyleChoices(static_cast<ui::ThemeStylePart>(i));
      for (size_t k = 0; k < choices.size(); ++k)
        if (choices[k] == v->get<std::string>()) prefs.themeParts.style[i] = static_cast<int8_t>(k);
    }
  }
  if (const auto f = it->find("export"); f != it->end() && f->is_object()) prefs.exportAudio = exportPrefsOf(*f);  // EX.2
  if (const auto f = it->find("samplePickerSort"); f != it->end() && f->is_string()) {  // SP.1
    const std::string m = f->get<std::string>();
    for (size_t i = 0; i < std::size(views::kSampleSortNames); ++i)
      if (m == views::kSampleSortNames[i]) prefs.samplePickerSort = static_cast<views::SampleSort>(i);
  }
  if (const auto f = it->find("samplePickerAll"); f != it->end() && f->is_boolean()) prefs.samplePickerAll = f->get<bool>();  // SP.4
  for (const auto& [key, field] : {std::pair{"samplePickerWidth", &views::ViewPrefs::samplePickerWidth},  // SP.2
                                   std::pair{"samplePickerHeight", &views::ViewPrefs::samplePickerHeight}})
    if (const auto f = it->find(key); f != it->end() && f->is_number())
      prefs.*field = std::clamp(f->get<float>(), 0.0f, 4000.0f);  // (SamplePicker::kMaxSize)
  if (const auto f = it->find("midiExportMode"); f != it->end() && f->is_string()) {  // MF.3
    const std::string m = f->get<std::string>();
    for (size_t i = 0; i < doc::kMidiExportModeNames.size(); ++i)
      if (m == doc::kMidiExportModeNames[i]) prefs.midiExportMode = static_cast<doc::MidiExportMode>(i);
  }
  if (const auto f = it->find("grid"); f != it->end() && f->is_object()) {  // GZ.1
    if (const auto b = f->find("adaptive"); b != f->end() && b->is_boolean()) prefs.grid.mode = b->get<bool>() ? GridMode::Adaptive : GridMode::Fixed;
    auto value = [&](const char* key, auto& to, int lo, int hi) {
      if (const auto n = f->find(key); n != f->end() && n->is_number_integer())
        to = static_cast<std::remove_reference_t<decltype(to)>>(std::clamp<int64_t>(n->get<int64_t>(), lo, hi));
    };
    value("level", prefs.grid.level, kGridLevelMin, kGridLevelMax);
    value("fixed", prefs.grid.fixedExp, kGridFixedExpMin, kGridFixedExpMax);
    value("tuplet", prefs.grid.tuplet, 1, kGridMaxTuplet);
  }
  if (const auto f = it->find("macroPreset"); f != it->end() && f->is_string() && !f->get<std::string>().empty())  // T8.1
    prefs.macroPreset = f->get<std::string>();
  return prefs;
}

Status saveViewPrefs(const std::string& path, const views::ViewPrefs& prefs) {
  json v = json::object();
  v["circuitShowInactive"] = prefs.circuitShowInactive;
  v["browserWidth"] = prefs.browserWidth;
  v["dragOut24Bit"] = prefs.dragOut24Bit;
  v["freeRackOpen"] = prefs.freeRackOpen;  // TX.free-rack
  v["freeRackHeight"] = prefs.freeRackHeight;
  v["deviceViewHeight"] = prefs.deviceViewHeight;
  v["autoWarpLongSamples"] = prefs.autoWarpLongSamples;  // T6.8
  v["defaultWarpMode"] = kWarpNames[static_cast<size_t>(prefs.defaultWarpMode)];
  v["audioQuantizeDivision"] = prefs.audioQuantizeDivision;  // QZ.1
  v["audioQuantizeAmount"] = prefs.audioQuantizeAmount;
  v["recordOffsetMs"] = prefs.recordOffsetMs;  // T6.7b
  v["autosave"] = prefs.autosave;              // AS.1
  v["export"] = exportPrefsJson(prefs.exportAudio);  // EX.2
  v["samplePickerSort"] = std::string(views::kSampleSortNames[static_cast<size_t>(prefs.samplePickerSort)]);  // SP.1
  v["samplePickerAll"] = prefs.samplePickerAll;  // SP.4
  if (prefs.samplePickerWidth > 0.0f) v["samplePickerWidth"] = prefs.samplePickerWidth;  // SP.2
  if (prefs.samplePickerHeight > 0.0f) v["samplePickerHeight"] = prefs.samplePickerHeight;
  v["midiExportMode"] = std::string(doc::kMidiExportModeNames[static_cast<size_t>(prefs.midiExportMode)]);  // MF.3
  v["grid"] = json{{"adaptive", prefs.grid.mode == GridMode::Adaptive}, {"level", int{prefs.grid.level}}, {"fixed", int{prefs.grid.fixedExp}}, {"tuplet", int{prefs.grid.tuplet}}};  // GZ.1
  v["macroPreset"] = prefs.macroPreset;  // T8.1
  v["readoutHz"] = prefs.readoutHz;      // OP.2
  v["clipEditor"] = prefs.floatingClipEditor ? "floating" : "docked";  // PR.1
  v["theme"] = prefs.theme;  // TH.1
  if (prefs.themeParts.custom()) {  // BR20.E
    json parts = json::object();
    if (!prefs.themeParts.palette.empty()) parts["palette"] = prefs.themeParts.palette;
    for (size_t i = 0; i < ui::kThemeStyleParts; ++i) {
      const int8_t s = prefs.themeParts.style[i];
      const auto choices = ui::themeStyleChoices(static_cast<ui::ThemeStylePart>(i));
      if (s >= 0 && static_cast<size_t>(s) < choices.size()) parts[std::string(kThemePartKeys[i])] = std::string(choices[static_cast<size_t>(s)]);
    }
    v["themeParts"] = std::move(parts);
  }
  if (prefs.clipWindowPlaced || (prefs.clipWindowW > 0.0f && prefs.clipWindowH > 0.0f))
    v["clipWindow"] = json::array({prefs.clipWindowX, prefs.clipWindowY, prefs.clipWindowW, prefs.clipWindowH});
  v["sampleEditor"] = prefs.sampleWindow ? "zoom" : "docked";  // ZW.1
  v["clipWindowPlaced"] = prefs.clipWindowPlaced;  // ZW.4
  v["clipWindowOpen"] = prefs.clipWindowOpen;      // ZW.6
  v["circuit"] = views::kCircuitModeIds[static_cast<size_t>(prefs.circuitMode)];  // CW.1, CI.1
  v["circuitPinMixers"] = prefs.circuitPinMixers;  // CI.3
  for (const views::CircuitLayoutChoice& l : views::kCircuitLayoutChoices)  // IS.5
    if (l.layout == prefs.circuitLayout) v["circuitLayout"] = l.id;
  for (const views::IslandOrderChoice& o : views::kIslandOrders)  // IS.16
    if (o.order == prefs.islandOrder) v["islandOrder"] = o.id;
  if (prefs.circuitWindowW > 0.0f && prefs.circuitWindowH > 0.0f)
    v["circuitWindow"] = json::array({prefs.circuitWindowX, prefs.circuitWindowY, prefs.circuitWindowW, prefs.circuitWindowH});
  if (prefs.visualizerW > 0.0f && prefs.visualizerH > 0.0f)  // VS.2
    v["visualizer"] = json{{"x", prefs.visualizerX}, {"y", prefs.visualizerY}, {"w", prefs.visualizerW}, {"h", prefs.visualizerH},
                           {"split", prefs.visualizerSplit}, {"stereo", prefs.visualizerStereo}, {"spectrogram", prefs.visualizerSpectrogram},
                           {"turn", views::kVisualizerTurnIds[static_cast<size_t>(prefs.visualizerTurn)]}, {"marks", views::kMarkLookIds[static_cast<size_t>(prefs.visualizerMarks)]}, {"markLook", views::kMarkLookIds[static_cast<size_t>(prefs.visualizerMarkLook)]}, {"soloShows", prefs.visualizerSoloShows},
                           {"summed", prefs.visualizerSummed}, {"after", prefs.visualizerAfter}, {"cancelled", prefs.visualizerCancelled}, {"ahead", prefs.visualizerAhead}, {"runs", prefs.visualizerRuns}, {"tilt", prefs.visualizerTilt}, {"plane", prefs.visualizerPlane}, {"follow", prefs.visualizerFollow}, {"mixer", prefs.visualizerMixer}, {"mixerH", prefs.visualizerMixerH}, {"markLines", prefs.visualizerMarkLines},
                           {"response", {{"attack", prefs.visualizerResponse.attackMs}, {"release", prefs.visualizerResponse.releaseMs}, {"width", prefs.visualizerResponse.widthMs},
                                         {"floor", prefs.visualizerResponse.floorDb}, {"ceiling", prefs.visualizerResponse.ceilDb}, {"contrast", prefs.visualizerResponse.contrast},
                                         {"hold", prefs.visualizerResponse.hold}}},
                           {"lineDb", prefs.visualizerLineDb}, {"lineWidth", prefs.visualizerLineWidth}, {"brushDb", prefs.visualizerBrushDb},  // VS.4, VS.16
                           {"findRegion", prefs.visualizerFindRegion}, {"findSize", prefs.visualizerFindSize}};  // VS.39
  return saveSection(path, "views", std::move(v));
}

ViewPrefsSaver::ViewPrefsSaver(std::string path, std::chrono::milliseconds rest) : path_(std::move(path)), rest_(rest) {}

ViewPrefsSaver::~ViewPrefsSaver() {
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  wake_.notify_one();
  if (thread_.joinable()) thread_.join();
}

void ViewPrefsSaver::post(const views::ViewPrefs& prefs) {
  {
    std::lock_guard lock(mutex_);
    pending_ = prefs;
    due_ = std::chrono::steady_clock::now() + rest_;
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
  }
  wake_.notify_one();
}

uint64_t ViewPrefsSaver::writes() const {
  std::lock_guard lock(mutex_);
  return writes_;
}

void ViewPrefsSaver::run() {
  std::unique_lock lock(mutex_);
  for (;;) {
    wake_.wait(lock, [this] { return pending_ || stop_; });
    if (!pending_) return;
    while (!stop_ && std::chrono::steady_clock::now() < due_) wake_.wait_until(lock, due_);
    const views::ViewPrefs prefs = *std::exchange(pending_, std::nullopt);
    lock.unlock();
    if (Status s = saveViewPrefs(path_, prefs); !s.ok()) std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
    lock.lock();
    ++writes_;
  }
}

namespace {
// The "library" section's `field` (null when the file, the section or the field is missing).
json sectionField(const std::string& path, const char* section, const char* field) {
  std::ifstream in(pathFromUtf8(path), std::ios::binary);
  if (!in) return nullptr;
  std::ostringstream ss;
  ss << in.rdbuf();
  const json root = json::parse(ss.str(), nullptr, false);
  if (root.is_discarded() || !root.is_object()) return nullptr;
  const auto it = root.find(section);
  if (it == root.end() || !it->is_object()) return nullptr;
  const auto f = it->find(field);
  return f == it->end() ? json(nullptr) : *f;
}
json libraryField(const std::string& path, const char* field) { return sectionField(path, "library", field); }
}  // namespace

std::vector<std::string> loadPluginFolders(const std::string& path) {  // VP.3
  std::vector<std::string> out;
  const json f = sectionField(path, "plugins", "folders");
  if (!f.is_array()) return out;
  for (const json& v : f)
    if (v.is_string() && !v.get<std::string>().empty()) out.push_back(v.get<std::string>());
  return out;
}

Status savePluginFolders(const std::string& path, const std::vector<std::string>& folders) {
  return saveSection(path, "plugins", json(folders), "folders");
}

bool loadMtsEspMaster(const std::string& path) {  // VP.11
  const json f = sectionField(path, "mtsEsp", "master");
  return f.is_boolean() && f.get<bool>();
}

Status saveMtsEspMaster(const std::string& path, bool on) { return saveSection(path, "mtsEsp", json(on), "master"); }

views::FlattenPrefs loadFlattenPrefs(const std::string& path) {  // AF.3
  views::FlattenPrefs p;
  using F = views::FlattenPrefs;
  const json on = sectionField(path, "flatten", "on");
  if (on.is_boolean()) p.on = on.get<bool>();
  auto number = [&](const char* key, float& to, float lo, float hi) {
    const json f = sectionField(path, "flatten", key);
    if (f.is_number()) to = std::clamp(f.get<float>(), lo, hi);
  };
  number("fromPercent", p.trackPercent, F::kTrackMin, F::kTrackMax);
  number("projectPercent", p.projectPercent, F::kProjectMin, F::kProjectMax);
  number("diskGb", p.diskGb, F::kDiskMin, F::kDiskMax);
  return p;
}

Status saveFlattenPrefs(const std::string& path, const views::FlattenPrefs& p) {
  return saveSection(path, "flatten", json{{"on", p.on}, {"fromPercent", p.trackPercent}, {"projectPercent", p.projectPercent}, {"diskGb", p.diskGb}});
}

std::vector<std::string> loadLibraryFolders(const std::string& path) {
  std::vector<std::string> out;
  const json f = libraryField(path, "folders");
  if (!f.is_array()) return out;
  for (const json& v : f)
    if (v.is_string()) out.push_back(v.get<std::string>());
  return out;
}

Status saveLibraryFolders(const std::string& path, const std::vector<std::string>& folders) {
  return saveSection(path, "library", json(folders), "folders");
}

std::string loadUserLibrarySetting(const std::string& path) {
  const json f = libraryField(path, "userLibrary");
  return f.is_string() ? f.get<std::string>() : std::string();
}

Status saveUserLibrarySetting(const std::string& path, const std::string& rootUtf8) {
  return saveSection(path, "library", json(rootUtf8), "userLibrary");
}

std::vector<MidiPortSetting> loadMidiSettings(const std::string& path) {  // T6.4
  std::vector<MidiPortSetting> out;
  std::ifstream in(pathFromUtf8(path), std::ios::binary);
  if (!in) return out;
  std::ostringstream ss;
  ss << in.rdbuf();
  const json root = json::parse(ss.str(), nullptr, false);
  if (root.is_discarded() || !root.is_object()) return out;
  const auto midi = root.find("midi");
  if (midi == root.end() || !midi->is_object()) return out;
  const auto inputs = midi->find("inputs");
  if (inputs == midi->end() || !inputs->is_array()) return out;
  for (const json& v : *inputs) {
    if (!v.is_object()) continue;
    const auto name = v.find("name");
    if (name == v.end() || !name->is_string() || name->get<std::string>().empty()) continue;
    MidiPortSetting s = defaultMidiPort(name->get<std::string>());
    if (const auto f = v.find("track"); f != v.end() && f->is_boolean()) s.track = f->get<bool>();
    if (const auto f = v.find("remote"); f != v.end() && f->is_boolean()) s.remote = f->get<bool>();
    if (const auto f = v.find("bend"); f != v.end() && f->is_number() && f->get<double>() > 0.0 && f->get<double>() <= 96.0)
      s.bendSemitones = f->get<float>();
    if (const auto f = v.find("mpe"); f != v.end() && f->is_string()) {  // VP.10
      const std::string m = f->get<std::string>();
      s.mpe = m == "off" ? views::MidiMpe::Off : m == "on" ? views::MidiMpe::On : views::MidiMpe::Auto;
    }
    out.push_back(std::move(s));
  }
  return out;
}

Status saveMidiSettings(const std::string& path, const std::vector<MidiPortSetting>& ports) {
  json a = json::array();
  for (const MidiPortSetting& s : ports)
    a.push_back({{"name", s.name},
                 {"track", s.track},
                 {"remote", s.remote},
                 {"bend", s.bendSemitones},
                 {"mpe", s.mpe == views::MidiMpe::Off ? "off" : s.mpe == views::MidiMpe::On ? "on" : "auto"}});
  return saveSection(path, "midi", std::move(a), "inputs");
}

std::string loadSamplesFolderSetting(const std::string& path) {
  const json f = libraryField(path, "samplesFolder");
  return f.is_string() ? f.get<std::string>() : std::string();
}

Status saveSamplesFolderSetting(const std::string& path, const std::string& rootUtf8) {
  return saveSection(path, "library", json(rootUtf8), "samplesFolder");
}

std::string loadSongsFolderSetting(const std::string& path) {
  const json f = libraryField(path, "songsFolder");
  return f.is_string() ? f.get<std::string>() : std::string();
}

Status saveSongsFolderSetting(const std::string& path, const std::string& rootUtf8) {
  return saveSection(path, "library", json(rootUtf8), "songsFolder");
}

namespace {
std::string envUtf8(const wchar_t* name) {
  wchar_t buf[MAX_PATH];
  const DWORD n = GetEnvironmentVariableW(name, buf, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return {};
  return utf8Of(fs::path(buf));
}
std::string ensureDir(const fs::path& p) {
  std::error_code ec;
  fs::create_directories(p, ec);
  return fs::is_directory(p, ec) ? utf8Of(p) : std::string();
}
}  // namespace

std::string libraryDataDir() {
  if (std::string d = envUtf8(L"PQ_LIBRARY_DIR"); !d.empty()) return ensureDir(pathFromUtf8(d));
  if (std::string s = envUtf8(L"PQ_SETTINGS_DIR"); !s.empty()) return ensureDir(pathFromUtf8(s) / "library");
  const std::string local = envUtf8(L"LOCALAPPDATA");
  if (local.empty()) return {};
  return ensureDir(pathFromUtf8(local) / "pqdaw" / "library");
}

std::string flattenedDir() {
  if (std::string s = envUtf8(L"PQ_SETTINGS_DIR"); !s.empty()) return utf8Of(pathFromUtf8(s) / "flattened");
  const std::string local = envUtf8(L"LOCALAPPDATA");
  return local.empty() ? std::string() : utf8Of(pathFromUtf8(local) / "pqdaw" / "flattened");
}

std::string userLibraryDir() {
  if (std::string d = envUtf8(L"PQ_USER_LIBRARY"); !d.empty()) return ensureDir(pathFromUtf8(d));
  if (const std::string set = loadUserLibrarySetting(userSettingsPath()); !set.empty())
    if (std::string d = ensureDir(pathFromUtf8(set)); !d.empty()) return d;  // unreachable (a drive gone): the default
  if (!envUtf8(L"PQ_SETTINGS_DIR").empty()) return {};
  PWSTR docs = nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)) || !docs) return {};
  const fs::path p = fs::path(docs) / L"pqdaw" / L"User Library";
  CoTaskMemFree(docs);
  return ensureDir(p);
}

std::string samplesFolderDir() {
  if (std::string d = envUtf8(L"PQ_SAMPLES_DIR"); !d.empty()) return ensureDir(pathFromUtf8(d));
  if (const std::string set = loadSamplesFolderSetting(userSettingsPath()); !set.empty()) return ensureDir(pathFromUtf8(set));
  return {};
}

std::string songsFolderDir() {
  if (std::string d = envUtf8(L"PQ_SONGS_DIR"); !d.empty()) return d;
  return loadSongsFolderSetting(userSettingsPath());
}

std::filesystem::path songPlacesFile() {
  const std::string dir = libraryDataDir();
  return dir.empty() ? std::filesystem::path() : pathFromUtf8(dir) / "songs.json";
}

std::filesystem::path songPicturesDir() {
  const std::string dir = libraryDataDir();
  return dir.empty() ? std::filesystem::path() : pathFromUtf8(dir) / "song-pictures";
}

std::filesystem::path editorSizesFile() {
  const std::string dir = libraryDataDir();
  return dir.empty() ? std::filesystem::path() : pathFromUtf8(dir) / "editor-sizes.json";
}

void loadMetaDefaults(const std::string& path) {
  std::ifstream in(pathFromUtf8(path), std::ios::binary);
  if (!in) return;
  std::ostringstream ss;
  ss << in.rdbuf();
  const json root = json::parse(ss.str(), nullptr, false);
  if (root.is_discarded() || !root.is_object()) return;
  const auto it = root.find("metaDefaults");
  if (it == root.end() || !it->is_object()) return;
  for (const auto& [type, rec] : it->items()) {
    const meta::Type* t = meta::findType(type);
    if (t == nullptr || !rec.is_object()) continue;
    std::vector<std::pair<std::string, meta::DataValue>> f;
    for (const auto& [k, v] : rec.items())
      if (v.is_number()) f.emplace_back(k, meta::DataValue::num(v.get<double>()));
    auto d = std::make_shared<const meta::DataValue>(meta::DataValue::record(std::move(f)));
    if (t->dataProblem == nullptr || !t->dataProblem(*d).empty()) continue;
    meta::setUserDefaultData(t->id, std::move(d));
  }
}

Status saveMetaDefault(const std::string& path, std::string_view type, const meta::DataValue& data) {
  json rec = json::object();
  if (data.kind == meta::DataValue::Kind::Record)
    for (const auto& [k, v] : data.fields)
      if (v.kind == meta::DataValue::Kind::Number) rec[k] = v.number;
  const std::string key(type);
  return saveSection(path, "metaDefaults", std::move(rec), key.c_str());
}

}  // namespace pq::app
