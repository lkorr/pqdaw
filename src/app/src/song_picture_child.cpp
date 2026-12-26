// SS.2: the helper process of pq/app/song_picture_maker.h.

#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>

#include "pq/app/project_link.h"
#include "pq/app/song_picture_maker.h"
#include "pq/app/user_settings.h"
#include "pq/app/editor_sizes.h"
#include "pq/app/plugin_pool.h"
#include "pq/app/plugin_scanner.h"
#include "pq/document/serialize.h"
#include "pq/views/als_import.h"
#include "pq/views/song_picture.h"

namespace pq::app {

namespace {

std::filesystem::path pathOf(const std::string& utf8) { return std::filesystem::path(std::u8string(utf8.begin(), utf8.end())); }

views::SongStamp stampOf(const std::string& song) {
  const std::filesystem::path file = views::isAlsPath(song) ? pathOf(song) : pathOf(song) / std::string(doc::kProjectFileName);
  std::error_code a, b;
  const uint64_t bytes = std::filesystem::file_size(file, a);
  const auto changed = std::filesystem::last_write_time(file, b);
  return a || b ? views::SongStamp{} : views::SongStamp{bytes, changed.time_since_epoch().count()};  // (a file_time counts as a FILETIME does)
}

LONG WINAPI endOnCrash(EXCEPTION_POINTERS* e) {
  TerminateProcess(GetCurrentProcess(), e->ExceptionRecord->ExceptionCode);
  return EXCEPTION_EXECUTE_HANDLER;
}

std::string oneLine(std::string s) {
  std::replace_if(s.begin(), s.end(), [](char c) { return static_cast<unsigned char>(c) < 32; }, ' ');
  return s;
}

}  // namespace

int songPictureChildMain(const char* look, const char* scale) {
  // A song that breaks it: no window about it, no report; whoever asked sees that it is gone.
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  SetUnhandledExceptionFilter(endOnCrash);
  (void)_setmode(_fileno(stdin), _O_BINARY);
  (void)_setmode(_fileno(stdout), _O_BINARY);
  const float factor = static_cast<float>(std::atof(scale));
  auto devices = loadDeviceLibrary();
  auto painter = views::SongPainter::create(devices ? devices->get() : nullptr, views::SongLook::from(look), ui::UiScale(factor >= 0.5f && factor <= 4.0f ? factor : 1.0f));
  // The scan's cache is large (a second to read): only for the first song with a plugin in it.
  const EditorSizes sizes(editorSizesFile());
  std::optional<CachedPlugins> known;
  const auto plugins = [&]() -> const CachedPlugins& {
    if (!known) known = cachedPlugins();
    return *known;
  };
  if (painter)
    (*painter)->setPlugins({.catalog = [&] { return plugins().catalog; },
                            .editor = [&](const doc::Track& t, const doc::Device& d) -> std::optional<ui::Vec2> {
                              const std::string key = d.plugin != nullptr ? d.plugin->format + ":" + d.plugin->uid : std::string();
                              if (key.empty() || pluginSwitchedOff(t, d) || !plugins().inNodes.contains(key)) return std::nullopt;
                              return sizes.of(key).value_or(EditorSizes::kUsual);
                            }});
  for (std::string line; std::getline(std::cin, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::array<std::string, 4> f;
    size_t at = 0;
    for (size_t i = 0; i < f.size(); ++i) {
      const size_t to = i + 1 < f.size() ? line.find('\t', at) : std::string::npos;
      f[i] = line.substr(std::min(at, line.size()), to == std::string::npos ? to : to - at);
      at = to == std::string::npos ? line.size() : to + 1;
    }
    const auto start = std::chrono::steady_clock::now();
    const Status done = [&]() -> Status {
      if (!painter) return painter.error();
      const views::SongStamp of = stampOf(f[3]);  // (before it is read: saved again meanwhile, the picture is an old one)
      auto drawn = (*painter)->draw(f[3], static_cast<uint32_t>(std::strtoul(f[0].c_str(), nullptr, 10)), static_cast<uint32_t>(std::strtoul(f[1].c_str(), nullptr, 10)));
      if (!drawn) return std::move(drawn).error();
      drawn->head.of = of;
      return views::writeSongPicture(pathOf(f[2]), drawn->head, std::move(drawn->sizes));
    }();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    const std::string said = done.ok() ? "ok\t" + std::to_string(ms) : "no\t" + oneLine(done.error().message);
    std::printf("%s\t%s\n", said.c_str(), f[2].c_str());
    std::fflush(stdout);
  }
  return 0;
}

}  // namespace pq::app
