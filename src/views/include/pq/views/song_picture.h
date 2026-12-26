#pragma once

// SS.2: a song's circuit as a picture, for the songs around the open one (project_patch/space_layer.h): its Master island with all that is in
// it, drawn by the real circuit view, on nothing: what lies round it on the map shows between and behind its islands.
//
// The picture is of the project FILE: its stamp says of which one, its `look` in which theme and order. An old one is still good to show.
// An Ableton Live Set has one too: of the song it would be as an import.
//
// THE FILE (.pqi): a head, then the picture at its own size and at every half of that down to kSmallest, each a PNG, the smallest first: a
// folder full of songs reads a few KB each. The halves are not the large one made small, whose lines would fade away, but drawn as they are: each
// at twice its size, and halved once. Premultiplied alpha, as the renderer's targets have it (ui::BlendMode::Premultiplied draws it).
// What is damaged, cut off or of another version is an error, for whoever reads it "there is none".

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/devices.h"
#include "pq/graph/types.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/theme_parts.h"
#include "pq/ui/ui_scale.h"
#include "pq/views/island_order.h"

namespace pq::views {

// Which project.pqd, or which .als (library::SongItem's key has both).
struct SongStamp {
  uint64_t bytes = 0;
  int64_t changed = 0;  // FILETIME
  friend bool operator==(const SongStamp&, const SongStamp&) = default;
};

struct SongPictureHead {
  static constexpr uint32_t kSmallest = 32;  // px: the longer side of the last half is that or more
  static constexpr uint32_t kEven = 64;      // both sides of the large one are so many times something: its halves are exact
  static constexpr uint32_t kMostSide = 8192;

  SongStamp of;
  std::string look;        // SongLook::text() of how it was drawn
  ui::Rect island;         // the outer line of the Master's island in the largest one, px
  std::vector<graph::Point2> outline;  // that line, closed: 0 … 1 across `island` both ways
  float canvas = 0.0f;     // how wide the canvas was to its height: what nobody has put somewhere is laid out for that
  struct Level {
    uint32_t w = 0, h = 0;
    uint64_t at = 0, bytes = 0;  // of its PNG in the file
  };
  std::vector<Level> levels;  // the largest first; each half of the one before
  float aspect() const noexcept { return (island.x1 - island.x0) / (island.y1 - island.y0); }
};

// How it is drawn: what a picture depends on beside the song.
struct SongLook {
  std::string theme;  // a preset's id; "": the default
  ui::ThemeParts parts{};
  IslandOrder order = IslandOrder::Track;
  std::string text() const;                 // in one line, without tabs
  static SongLook from(const std::string& text);  // what it does not know: as the default
};

// `sizes`: the picture at its own size, then its halves, as many as there are: those after them are made of the last. head.levels is filled in.
// Written beside and renamed: a reader sees the old one or the new one.
Status writeSongPicture(const std::filesystem::path& file, SongPictureHead& head, std::vector<ui::Image> sizes);
Result<SongPictureHead> readSongPictureHead(const std::filesystem::path& file);
Result<ui::Image> readSongPictureLevel(const std::filesystem::path& file, const SongPictureHead& head, size_t level);
ui::Image halved(const ui::Image& img);  // each pixel the mean of 2 x 2 (an odd edge: of itself)

// Draws them: a GPU device, the fonts and the theme, kept from song to song. No window, no sound, no plugins, no other thread; the songs are
// only read. Made for the helper process (pq/app/song_picture_maker.h): a song can take seconds, and as much memory as an open one.
class SongPainter {
public:
  static Result<std::unique_ptr<SongPainter>> create(const doc::DeviceLibrary* devices, const SongLook& look, ui::UiScale scale = {}, const ui::GpuOptions& gpu = {});
  ~SongPainter();
  SongPainter(const SongPainter&) = delete;
  SongPainter& operator=(const SongPainter&) = delete;

  struct Drawn {
    SongPictureHead head;  // (without its levels)
    std::vector<ui::Image> sizes;
  };
  // What is known of the plugins, none of which is loaded: they are in the picture as plates with their names, as large as their editors.
  struct Plugins {
    std::function<std::vector<doc::PluginRef>()> catalog;  // for a Live Set's (ViewContext::setPluginCatalog); asked once
    // How large the editor of such a device is when it is shown in its node; none: it is not there, or has no editor for that.
    std::function<std::optional<ui::Vec2>(const doc::Track&, const doc::Device&)> editor;
  };
  void setPlugins(Plugins p);

  // The song in the folder `path`, or the Live Set `path` is (….als), all of it in a canvas of width x height device px as the circuit window would show it.
  Result<Drawn> draw(const std::string& path, uint32_t width, uint32_t height);

private:
  struct Impl;
  explicit SongPainter(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace pq::views
