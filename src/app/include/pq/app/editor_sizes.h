#pragma once

// SS.2: how large each plugin's own editor was when it was last open (world units: logical px at zoom 1), kept from run to run. A song's circuit is
// laid out before its plugins are there: with their sizes known it does not move once they are, and its picture on the song map, which is drawn
// without any plugin (song_picture_maker.h), has them as large as they will be.
//
// One small JSON file, written when a size is new. A file that cannot be read counts as empty. UI thread.

#include <filesystem>
#include <map>
#include <optional>
#include <string>

#include "pq/ui/draw_list.h"

namespace pq::app {

class EditorSizes {
public:
  static constexpr ui::Vec2 kUsual{480.0f, 320.0f};  // of one that is not known

  explicit EditorSizes(std::filesystem::path file);  // empty: kept for this run only
  std::optional<ui::Vec2> of(const std::string& key) const;  // the plugin's, "<format>:<uid>"
  void opened(const std::string& key, ui::Vec2 size);

private:
  std::filesystem::path file_;
  std::map<std::string, ui::Vec2> sizes_;
};

}  // namespace pq::app
