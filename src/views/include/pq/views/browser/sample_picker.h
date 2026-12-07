#pragma once

// The sample picker (SP.1): Tab in the arrangement — type, hear, place. The Tab menu of the circuit / patch views
// (pq/views/circuit/node_menu.h) for the library's samples: the same panel, search field, highlighted row and open
// animation (views/src/common/menu_parts.h draws both), keyboard first:
//
//   search box   focused: typing goes straight in. library::Searcher (the browser's fuzzy search) restricted to
//                samples, on its worker thread: a keystroke submits and returns; the rows shown are the last finished
//                result's until the new one arrives (through the context's UI poster).
//   sort         Relevance (the search's order) | Most used (use count descending, then the search's order), in the
//                header (a click, or Tab / Shift+Tab); the choice is ViewPrefs::samplePickerSort (the app saves it).
//                With no text the list is the most-used samples first (Library::usedSamples), then the rest in index
//                order, whichever sort is chosen.
//   list         one row per sample: its name, and quiet secondary text — its folder, length, tempo and root key when
//                the probe knows them, and how often it was used. Up / Down / PageUp / PageDown / Ctrl+Home / Ctrl+End
//                move the highlight, hovering moves it too, the wheel scrolls.
//   audition     the highlight moving (keys or hover) plays that sample through the browser's preview
//                (Library::playPreview: the same on / off setting, Raw / Sync, volume, cue bus); closing stops it.
//   place        Enter or a click places the highlighted sample (CV.2: or hands it to SamplePickerOptions::onChoose) through placeSample (pq/views/sample_drop.h: the
//                browser's Enter) — at `where` (the lane under the pointer when the picker opened, snapped like a drop
//                there) or on the selected track at the insert marker. One undo step. Esc closes without placing.
//
// CPU: nothing here is proportional to the index on the UI thread — a keystroke is a submit; a result builds at most
// kMaxRows rows (a hash lookup per row for its use count; Most used is a stable sort of those); painting shapes the
// visible rows only. No timers; frames only during the open animation; idle, it repaints nothing.
// UI thread only (the Searcher's worker apart).

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/library/search.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/views/sample_drop.h"
#include "pq/views/view_context.h"

namespace pq::views {

struct SamplePickerOptions {
  std::optional<SamplePlace> where;  // the lane spot under the pointer; none: the selected track at the insert marker
  std::function<void(const std::vector<doc::ClipRef>&)> onPlaced;  // the clips made (the opener selects them)
  std::function<void()> onClosed;                                  // closed for any reason (before a placement's onPlaced)
  // CV.2: set, choosing a sample hands its file here INSTEAD of placing a clip (the Convolution Reverb's IR menu).
  std::function<void(const std::string& path)> onChoose;
};

class SamplePicker : public ui::Control {
public:
  SamplePicker(ViewContext& ctx, SamplePickerOptions options);
  ~SamplePicker() override;

  // ---- state (tests, scenes) ----
  const std::string& query() const noexcept { return buf_.text(); }
  void setQuery(std::string q);
  SampleSort sort() const noexcept;
  void setSort(SampleSort s);  // also ViewPrefs::samplePickerSort
  struct Row {
    uint32_t entry = 0;  // of index()
    uint32_t uses = 0;
  };
  const std::vector<Row>& rows() const noexcept { return rows_; }
  const std::shared_ptr<const library::Index>& index() const noexcept { return index_; }
  std::string rowName(int32_t row) const;       // the file name
  std::string rowDetail(int32_t row) const;     // the secondary text
  int32_t highlighted() const noexcept { return hi_; }  // −1 none
  // Moves the highlight; `audition`: as a key does (plays it when the preview is on).
  void setHighlighted(int32_t row, bool audition = false);
  // Places the highlighted row (as Enter does). False: nothing highlighted.
  bool choose();
  // Blocks until the search in flight has delivered and applies it (tests and scenes: without a UI poster results are
  // applied only here).
  void waitForSearch();
  uint64_t searches() const noexcept { return ticket_; }  // queries submitted so far
  // Device-px rects from the last layout: a list row (scrolled; empty when out of range), a sort choice.
  ui::IRect rowRect(int32_t row) const noexcept;
  ui::IRect sortRect(SampleSort s) const noexcept;

  static constexpr uint32_t kMaxRows = library::kMaxResults;
  static constexpr float kWidth = 580.0f, kHeight = 452.0f;  // logical px (at most the window less a margin)
  static constexpr float kPointerGap = 12.0f;                // as the node menu's
  void finishOpening() noexcept;        // shown at once (scenes, goldens)
  float openProgress() const noexcept;  // 0 … 1

  ui::ISize contentExtent(ui::ISize viewport) const override;
  void paint(ui::PaintContext& ctx) override;
  void onFrame(double now) override;
  bool onPointer(const ui::PointerEvent& e) override;
  bool onKey(const ui::KeyEvent& e) override;
  bool onText(const ui::TextEvent& e) override;
  ui::InfoText info() const override;

private:
  struct Metrics {
    int32_t pad, header, titleW, rowH, sortW, sortH;
  };
  Metrics metrics() const noexcept;
  ui::IRect listRect() const noexcept;
  int32_t contentHeight() const noexcept;
  void submit();                                                  // the query changed (or the index)
  void apply(std::shared_ptr<const library::SearchResult> r);     // a finished result → rows
  void rebuildRows();                                             // from result_ (a new result, another sort)
  void ensureVisible(int32_t row);
  int32_t rowAt(ui::Vec2 p) const noexcept;
  void audition(int32_t row);
  void close();
  void paintMenu(ui::PaintContext& ctx);

  ViewContext& ctx_;
  SamplePickerOptions opt_;
  ui::TextBuffer buf_;
  std::shared_ptr<const library::Index> index_;
  std::shared_ptr<const library::EntryTags> tags_;
  std::unique_ptr<library::Searcher> searcher_;
  std::shared_ptr<const library::SearchResult> result_;  // the last finished one (of index_)
  uint64_t ticket_ = 0;
  std::vector<Row> rows_;
  int32_t hi_ = -1;
  int32_t scroll_ = 0;  // device px
  bool closing_ = false;
  double openAt_ = -1.0;  // the open animation's clock (menu_parts)
  ViewContext::Subscription libSub_;
  std::shared_ptr<char> life_ = std::make_shared<char>();
};

// Opens the picker in `from`'s tree's overlay layer, focused, beside device point `at` exactly as openNodeMenu places
// its menu (kPointerGap right of and below it, left of it when there is no room). Null when there is no overlay layer.
SamplePicker* openSamplePicker(ui::Widget& from, ui::Vec2 at, ViewContext& ctx, SamplePickerOptions options);

}  // namespace pq::views
