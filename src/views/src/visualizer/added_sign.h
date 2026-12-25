#pragma once

// VS.52: hearing only what the effects of the group or of the master on screen add ("Added": VisualizerPort::hearAdded). It is switched
// on by an S, in Added's strip of the mixer or in its row of the highlight's card, and this is the sign that it is on: a lit
// chip in the window's title bar that says so, wherever it was pressed. A click on it ends it. What it does to the window:
// visualizer_added.cpp. UI thread.

#include <functional>
#include <string>

#include "pq/ui/controls.h"

namespace pq::views::visualizer {

inline constexpr const char* kAddedSoloTitle = "Solo Added";
// The S of Added, in the strip and in the card (`card`: there it ends with the highlight). `shows`: ViewPrefs::visualizerSoloShows.
std::string addedSoloHelp(bool card, bool shows);

class AddedSign final : public ui::Control {
public:
  AddedSign();
  std::function<void()> onEnd;
  void set(std::string text);  // empty: off
  const std::string& text() const noexcept { return text_; }
  int32_t width() const;       // device px, as it would like to be
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::Cursor cursorAt(ui::Vec2) const override { return ui::Cursor::Pointer; }

private:
  std::string text_;
};

}  // namespace pq::views::visualizer
