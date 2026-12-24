#pragma once

// VS.2: the Visualizer's names (visualizer_window.h).

#include <functional>
#include <string>
#include <vector>

#include "pq/document/ids.h"
#include "pq/ui/controls.h"
#include "source_colours.h"

namespace pq::views::visualizer {

// The names: a click shows one alone (again: all), a double-click or its arrow opens a group, hovering lights one. They flow in
// lines, each with a swatch of its colour; or each is the head of a strip that somebody else places (setCells, source_bar.h), in it.
class Legend final : public ui::Control {
public:
  static constexpr float kRowH = 22.0f;  // logical px
  static constexpr int kMaxLines = 3;    // more names than fit are cut shorter
  struct Item {
    doc::TrackId track;
    std::string name;
    Oklch colour;
    bool group = false, sounds = true;
    bool out = false;  // not in the picture, because others are soloed
    friend bool operator==(const Item&, const Item&) = default;
  };
  explicit Legend(std::string name = "legend");
  // `back`: the group whose members these are (empty: none); `only`: the one shown alone (invalid: all are).
  void set(std::vector<Item> items, std::string back, doc::TrackId only);
  std::function<void(doc::TrackId)> onHover;               // invalid: none
  std::function<void(doc::TrackId, bool open)> onPick;     // open: its members
  std::function<void()> onBack;
  // BR25.B: a click with Shift or Ctrl held, as on a track's header. False: it is one like any other.
  std::function<bool(doc::TrackId, ui::Mods)> onChoose;
  // The one the pointer is on in a picture: its name is lit, nothing else happens. Invalid: none.
  void setLit(doc::TrackId t);
  doc::TrackId lit() const noexcept { return lit_; }

  int32_t heightFor(int32_t width) const;  // device px
  void setCells(std::vector<ui::IRect> cells);  // from the legend's corner, device px, one for each item; none: they flow
  void setUp(bool up);                     // the arrow says that a click leads out of the group, not into it
  const std::vector<Item>& items() const noexcept { return items_; }
  ui::IRect itemRect(size_t i) const noexcept;
  ui::IRect backRect() const noexcept;

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onHoverChanged(bool hovered) override;
  bool hitsAt(ui::Vec2 p) const noexcept override { return cells_.empty() || hit(p) != -2; }  // (between the heads are the strips)
  ui::Cursor cursorAt(ui::Vec2 p) const override;
  ui::InfoText info() const override;

private:
  struct Place {
    int32_t x = 0, y = 0, w = 0;  // from the legend's corner; h: a row
  };
  int32_t place(int32_t width, std::vector<Place>& out) const;  // the back chip, then the items; returns the lines
  void ensurePlaced() const;
  int hit(ui::Vec2 p) const noexcept;  // −2 nothing, −1 back, else the item
  void hover(int i);
  void paintHead(ui::PaintContext& ctx, const ui::IRect& r, const Item& it, bool lit, bool off) const;
  std::vector<Item> items_;
  std::string back_;
  doc::TrackId only_, lit_;
  doc::TrackId pressed_;      // the last click was on; invalid: on none of them
  bool pressedBack_ = false;
  int hover_ = -2;
  mutable std::vector<Place> places_;
  mutable int32_t placedW_ = -1;
  std::vector<ui::IRect> cells_;
  bool up_ = false;
};

// What a chain adds, as one more track in the lists.
inline constexpr doc::TrackId kAddedTrack{UINT32_MAX};
inline constexpr Oklch kAddedColour{0.70f, 0.0f, 0.0f};

}  // namespace pq::views::visualizer
