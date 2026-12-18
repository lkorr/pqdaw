#pragma once

// The browser panel's parts (T5.10; private to src/browser): collection chips, the sidebar, the column header, the
// virtualised list, the preview strip.

#include <cstdint>
#include <string>
#include <vector>

#include "pq/ui/controls.h"
#include "pq/ui/widget.h"
#include "pq/views/browser/browser_panel.h"

namespace pq::views::browser {

namespace metrics {
inline constexpr float kRowHeight = 18.0f;      // list and sidebar rows
inline constexpr float kHeaderHeight = 18.0f;   // the list's column header
inline constexpr float kIndent = 12.0f;         // per tree level
inline constexpr float kSidebarWidth = 132.0f;
inline constexpr float kPanelWidth = 440.0f;    // the browser slot's width
inline constexpr float kChipSize = 12.0f;
inline constexpr float kStripHeight = 44.0f;
// Column widths (logical px); Name takes the rest.
inline constexpr float kTypeWidth = 40.0f, kDurWidth = 48.0f, kBpmWidth = 34.0f, kRateWidth = 40.0f;
inline constexpr float kFilterChipHeight = 16.0f;  // T5.11: the filter / tag chip row
inline constexpr float kHandleWidth = 4.0f;        // T5.11: the width handle on the browser's right edge
inline constexpr float kMinPanelWidth = 300.0f, kMaxPanelWidth = 900.0f;
}  // namespace metrics

// T5.11: a browser width the layout accepts (logical px).
inline float clampBrowserWidth(float w) noexcept {
  return w >= metrics::kMinPanelWidth ? (w <= metrics::kMaxPanelWidth ? w : metrics::kMaxPanelWidth) : metrics::kMinPanelWidth;
}

// The colour of collection c (0..6: Live's red, orange, yellow, green, blue, purple, grey).
ui::Rgba collectionColour(uint32_t c) noexcept;

class Chips : public ui::Control {
public:
  explicit Chips(BrowserPanel& panel);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::IRect chipRect(uint32_t c) const noexcept;

private:
  BrowserPanel& panel_;
};

// T5.11: the filter chips (duration, BPM, rate, channels: a click steps to the next range, a right-click back to Any)
// and the free-tag chips (a click toggles the tag in the filter). One row; chips that do not fit are not shown.
class FilterChips : public ui::Control {
public:
  explicit FilterChips(FilterSource& source);  // SP.3: the browser panel or the Tab sample picker
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void arrange(ui::LayoutPass& pass) override;
  void invalidateChips();
  // A chip's rect (device px) as laid out: 0 … 3 the filters, 4 + k the k-th tag of BrowserPanel::allTags(); empty when
  // it does not fit.
  ui::IRect chipRect(size_t i) const noexcept;
  std::string chipLabel(size_t i) const;

private:
  void layoutChips() const;
  FilterSource& panel_;
  mutable std::vector<ui::IRect> rects_;  // laid out for the tags the panel had then (relaid when they change)
};

// T5.11: "Hot-Swap: <target>   [×]" above the list while the browser hot-swaps (a click on × or Esc leaves the mode).
class HotSwapBar : public ui::Control {
public:
  explicit HotSwapBar(BrowserPanel& panel);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::IRect closeRect() const noexcept;

private:
  BrowserPanel& panel_;
};

// T5.x-index-progressive: "Indexing Samples: 12,345 / 118,842" under the column header while the indexer probes (or
// lists for more than 300 ms), with a thin progress line along its bottom edge. Hidden otherwise.
class IndexStatus : public ui::Control {
public:
  explicit IndexStatus(BrowserPanel& panel);
  void paint(ui::PaintContext& ctx) override;

private:
  BrowserPanel& panel_;
};

// T5.11: the browser's right edge: drag to resize (the width goes to ViewPrefs::browserWidth; double-click: default).
class WidthHandle : public ui::Control {
public:
  WidthHandle(ViewContext& ctx, ui::Widget& slot);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::Cursor cursorAt(ui::Vec2) const override { return ui::Cursor::ResizeEW; }

private:
  ViewContext& ctx_;
  ui::Widget& slot_;
  float pressX_ = 0, startW_ = 0;
  bool dragging_ = false;
};

class Sidebar : public ui::Control {
public:
  explicit Sidebar(SourceHost& host);  // BR17.D: the browser panel, or the Tab sample picker
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  // The items in display order (headers have header = true).
  struct Item {
    std::string label;
    bool header = false;
    BrowserSource source{};
    ui::Rgba swatch = 0;
  };
  const std::vector<Item>& items() const noexcept { return items_; }
  void rebuild();
  ui::IRect itemRect(size_t i) const noexcept;

private:
  SourceHost& panel_;
  std::vector<Item> items_;
};

class ColumnHeader : public ui::Control {
public:
  explicit ColumnHeader(BrowserPanel& panel);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  // Device-px x ranges of the columns within `r` (Name first).
  static void columns(const ui::IRect& r, float scale, int32_t (&x0)[5], int32_t (&x1)[5]) noexcept;
  ui::IRect columnRect(BrowserColumn c) const noexcept;

private:
  BrowserPanel& panel_;
};

class List : public ui::Widget {
public:
  explicit List(BrowserPanel& panel);
  ui::ISize contentExtent(ui::ISize viewport) const override;
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override { pressed_ = -1; }
  void arrange(ui::LayoutPass& pass) override;
  void onTimer(uint32_t id) override;
  // Row under a device-px point (−1: none) and a row's rect.
  int32_t rowAt(ui::Vec2 p) const noexcept;
  ui::IRect rowRect(int32_t row) const noexcept;
  int32_t rowHeight() const noexcept;
  // Scrolls the row into view.
  void reveal(int32_t row);
  // Inline rename of a row (User Library files): a text field over its name; Enter renames the file.
  void beginRename(int32_t row);
  // T5.11: a new free tag for the row's file, typed in the same kind of field (Enter adds it).
  void beginTagEdit(int32_t row);
  bool renaming() const noexcept { return rename_ != nullptr; }
  // The panel's rows were rebuilt: the content height, and an open rename field's row (SW.6), are laid out again.
  void rowsChanged() noexcept {
    invalidateLayout();
    if (rename_) invalidateArrange();
  }
  ui::TextEdit* renameField() const noexcept { return rename_; }
  // PB.2: a plugin row's format tag column `column` (BrowserPanel::pluginTags order) inside its row rect, and the ref of
  // the tag under a point of row `row` (−1: none).
  static ui::IRect tagRect(const ui::IRect& rowRect, float scale, size_t column) noexcept;
  int32_t tagAt(int32_t row, ui::Vec2 p) const;
  // PB.2: the tooltip a row shows after the overlay's rest delay (a Couldn't load file's reason; "" none).
  std::string_view rowTooltip(int32_t row) const;

private:
  void endRename(bool commit);
  void hoverTip(int32_t row, ui::Vec2 at);
  void hideTip();
  uint32_t tipTimer_ = 0;
  int32_t tipRow_ = -1;
  ui::Vec2 tipAt_{0, 0};
  bool tipShown_ = false;
  BrowserPanel& panel_;
  int32_t pressed_ = -1;
  ui::Vec2 pressAt_{0, 0};
  bool dragStarted_ = false;
  ui::TextEdit* rename_ = nullptr;
  ui::Widget* doomed_ = nullptr;  // a finished rename field, removed on the next timer
  // SW.6 (SW-A-18): the renamed / tagged file by its path (a search result or a rescan re-sorts the rows under the
  // field): its row is found again at each layout, and the field is cancelled when the file is no longer listed.
  std::string renamePath_;
  int32_t renameRow_ = -1;  // the row it was found at last
  bool renameLost_ = false;  // not listed any more: cancelled on the next timer
  int32_t findRenameRow() const;
  bool tagEdit_ = false;  // the field adds a tag instead of renaming
};

// The selected sample's waveform: click = scrub (or start the preview there), the playhead while it plays.
// SP.2: over a PreviewSource (the browser panel, the Tab sample picker).
class Waveform : public ui::Control {
public:
  explicit Waveform(PreviewSource& source);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;

private:
  PreviewSource& panel_;
};

class PreviewStrip : public ui::Widget {
public:
  explicit PreviewStrip(PreviewSource& source);
  void paint(ui::PaintContext& ctx) override;
  void sync();  // toggles / volume from the panel's state
  ui::Toggle& previewToggle() const noexcept { return *preview_; }
  ui::Toggle& syncToggle() const noexcept { return *sync_; }
  ui::DragBox& volume() const noexcept { return *volume_; }
  Waveform& waveform() const noexcept { return *wave_; }

private:
  PreviewSource& panel_;
  ui::Toggle* preview_ = nullptr;
  ui::Toggle* sync_ = nullptr;
  ui::DragBox* volume_ = nullptr;
  Waveform* wave_ = nullptr;
};

}  // namespace pq::views::browser
