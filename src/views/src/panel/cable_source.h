#pragma once

// DY.2 / VS.11: which signal a cable brings into an input: what the cable source element (cable_source.cpp) and the Visualizer's
// strip (visualizer/tool_strip.h: what a dynamic EQ band listens to) say about it, and the menu that picks another one. Read from the
// wires. Private to pq_views. UI thread.

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/model.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/overlay.h"

namespace pq::doc {
class DeviceLibrary;
}

namespace pq::views::panel {

struct CableSourceText {
  std::string text = "None";
  ui::Rgba swatch = 0;  // its track's colour
  bool any = false;
};
// What reaches `input`.`param` from elsewhere.
CableSourceText cableSourceText(const doc::Project& p, const doc::DeviceLibrary* lib, doc::DeviceId input, const std::string& param);

// "None", the earlier points of the input's own chain, then every other track. pick(source): what an item does; without one:
// None's. The source: what doc::ops::setCableSource takes, and the track it is on.
struct PickedSource {
  doc::TrackId track;
  bool own = false;  // … the input's
  doc::Wire ends;
};
std::vector<ui::MenuItem> cableSourceMenu(const doc::Project& p, const doc::DeviceLibrary* lib, doc::DeviceId input, const std::string& param,
                                          const std::function<std::function<void()>(std::optional<PickedSource>)>& pick);

}  // namespace pq::views::panel
