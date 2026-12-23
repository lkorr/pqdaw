#pragma once

// The sample picker (SP.1): Tab in the arrangement — type, hear, place. The Tab menu of the circuit / patch views
// (pq/views/circuit/node_menu.h) for the library's samples: the same panel, search field, highlighted row and open
// animation (views/src/common/menu_parts.h draws both), keyboard first:
//
//   search box   focused: typing goes straight in. library::Searcher (the browser's fuzzy search) restricted to
//                samples, on its worker thread: a keystroke submits and returns; the rows shown are the last finished
//                result's until the new one arrives (through the context's UI poster).
//   sort         Relevance (the search's order) | Most used (use count descending, then the search's order), in the
//                header (a click); the choice is ViewPrefs::samplePickerSort (the app saves it). It orders the
//                flat lists and, in a searched tree, the samples within each folder; with no text it is inert
//                (quiet: BR.X).
//   sidebar      BR17.D: a left column — the browser's own sidebar (browser_parts.h Sidebar over this picker as its
//                SourceHost): All, Collections and Places (no Categories). A click chooses what the list shows. It starts on
//                the place of the library's Samples folder (else the first place), or on All when that was used last
//                (SP.4; ViewPrefs::samplePickerAll).
//   list         BR17.D: a place's FOLDER TREE (the browser's buildPlaceTree): its folders, pruned to those that hold
//                samples, foldable (a click, Enter, Right / Left), and their samples. SP.4: a search text NARROWS the
//                tree (SearchQuery::folders): a folder whose name matches stays with everything in it, any other folder
//                stays while a sample below it matches and shows only those. Folders start closed; the ones above a
//                folder found by its name are open, and a single match is shown opened up (type, Enter). What is folded
//                during a search is forgotten with its text; the tree behind it keeps its own open folders.
//                All (every place) and a collection give a flat list: with no text the most-used samples first, then the rest; with text the
//                search's ranking. A sample row: its name, and
//                quiet secondary text — its folder (flat lists only), length, tempo and root key when the probe knows
//                them, and how often it was used. Up / Down / PageUp / PageDown / Ctrl+Home / Ctrl+End
//                move the highlight, hovering moves it too (once the pointer has moved a few px since the keys moved
//                it: a nudge of the mouse does not take the highlight back), the wheel scrolls. A new index from the
//                indexer (a background scan) re-runs the search and keeps the highlighted sample and the scroll.
//   audition     SP.2 (D2): a click on a row plays it (whatever the preview switch says; a click on the row that is
//                playing stops it); the highlight moving by keys plays it when the preview is on (hover only
//                highlights) — Library::playPreview: Raw / Sync, volume, cue bus; closing stops it. The strip at the
//                bottom (the browser's PreviewStrip over this picker as its PreviewSource) shows the auditioned
//                sample's waveform (OverviewLoader, off the UI thread) with its playhead, scrubs on a click, and holds
//                the Prev / Sync switches and the preview volume.
//   place        Enter or a double-click places the highlighted sample (CV.2: or hands it to
//                SamplePickerOptions::onChoose) through placeSample (pq/views/sample_drop.h: the browser's Enter) — at
//                `where` (the lane under the pointer when the picker opened, snapped like a drop there) or on the
//                selected track at the insert marker. One undo step. A row dragged out of the picker travels as the
//                browser's drag (a BrowserItems payload: dropped on a lane it places there). Esc closes without placing.
//   filters      SP.3: under the header, the browser's filter chips (duration, BPM, rate, channels, the library's tags:
//                browser_parts.h FilterChips over this picker as its FilterSource; chips that do not fit are not
//                shown). They narrow the search and the tree alike. Session state: a new picker starts unfiltered.
//   Tab          BR17.D: closes the picker (as Esc; its auto-repeat — the Tab that opened it, held — does not).
//   size         SP.2: the right and bottom edges (and their corner) drag the picker wider / taller (ViewPrefs
//                samplePickerWidth / Height: the app saves them). A name too long for its row is shortened in the
//                middle ("Long kick ... room.wav") and shown whole in the tooltip and the info view; the row's
//                secondary text gives way first.
//
// CPU: nothing here is proportional to the index on the UI thread — a keystroke is a submit; a result builds at most
// kMaxRows rows (a hash lookup per row for its use count; Most used is a stable sort of those; the tree adds a pass over
// the folders and the matches); painting shapes the visible rows only. No timers; frames only during the open animation; idle, it repaints nothing.
// Keys: it keeps every key from the arrangement behind except what a focused text field lets through (ui::passesTextField:
// F-keys such as F12's bug report, Ctrl+S, Ctrl+Shift+Space panic).
// UI thread only (the Searcher's worker apart).

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/library/search.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/views/browser/browser_panel.h"  // BrowserFilters, FilterSource (SP.3)
#include "pq/views/browser/preview_source.h"
#include "pq/views/sample_drop.h"
#include "pq/views/view_context.h"

namespace pq::views {

namespace browser {
class PreviewStrip;
class FilterChips;
class Sidebar;
}

struct SamplePickerOptions {
  std::optional<SamplePlace> where;  // the lane spot under the pointer; none: the selected track at the insert marker
  std::function<void(const std::vector<doc::ClipRef>&)> onPlaced;  // the clips made (the opener selects them)
  std::function<void()> onClosed;                                  // closed for any reason (before a placement's onPlaced)
  // CV.2: set, choosing a sample hands its file here INSTEAD of placing a clip (the Convolution Reverb's IR menu).
  std::function<void(const std::string& path)> onChoose;
  std::string chooseText;  // BR.X: with onChoose, what Enter does, for the help text (e.g. "Set Convolution IR")
};

class SamplePicker : public ui::Control, public PreviewSource, public FilterSource, public SourceHost {
public:
  SamplePicker(ViewContext& ctx, SamplePickerOptions options);
  ~SamplePicker() override;

  // ---- state (tests, scenes) ----
  const std::string& query() const noexcept { return buf_.text(); }
  void setQuery(std::string q);
  SampleSort sort() const noexcept;
  void setSort(SampleSort s);  // also ViewPrefs::samplePickerSort
  struct Row {
    uint32_t entry = 0;  // of index(): a sample, or (dir) a folder of the tree
    uint32_t uses = 0;
    bool dir = false;    // BR17.D
    uint16_t depth = 0;  // BR17.D: the tree's indent
    bool open = false;   // a folder's state
  };
  const std::vector<Row>& rows() const noexcept { return rows_; }
  const std::shared_ptr<const library::Index>& index() const noexcept { return index_; }
  std::string_view shownQuery() const noexcept;  // the text the rows are the result of
  std::string rowName(int32_t row) const;       // the file name
  std::string rowDetail(int32_t row) const;     // the secondary text
  int32_t highlighted() const noexcept { return hi_; }  // −1 none
  SampleSort shownSort() const noexcept;  // BR.X: the order the list is in (Most used with no text): what the pill lights
  // Moves the highlight; `audition`: as a key does (plays it when the preview is on).
  void setHighlighted(int32_t row, bool audition = false);
  // Places the highlighted row (as Enter does). False: nothing highlighted.
  bool choose();
  // SP.2: what a click on a row does: highlights and plays it; on the row that is playing: stops it.
  void clickAudition(int32_t row);
  int32_t auditioned() const noexcept;  // the auditioned sample's row (−1: none, or no longer listed)
  ui::Widget& strip() const noexcept;   // the preview strip ("waveform", "buttons/on", "volume" …)
  ui::IRect stripRect() const noexcept;
  float logicalWidth() const noexcept { return w_; }
  float logicalHeight() const noexcept { return h_; }
  bool nameCut(int32_t row) const noexcept;  // the row's name was shortened in the last paint
  // SP.3: the filter chips. BR17.D: the sidebar (Collections, Places) and what it chose.
  ui::Widget& filterChips() const noexcept;
  ui::Widget& sidebar() const noexcept;
  BrowserSource source() const noexcept { return source_; }
  void setSource(BrowserSource s);
  bool treeShown() const noexcept;               // the rows are a place's folder tree (not All's or a collection's list)
  bool folderOpen(int32_t row) const noexcept;   // a folder row's state
  void setFolderOpen(int32_t row, bool open);    // a folder row (keeps it highlighted)
  ui::IRect listRectForTests() const noexcept { return listRect(); }
  // Blocks until the search in flight has delivered and applies it (tests and scenes: without a UI poster results are
  // applied only here).
  void waitForSearch();
  uint64_t searches() const noexcept { return ticket_; }  // queries submitted so far
  // Device-px rects from the last layout: a list row (scrolled; empty when out of range), a sort choice.
  ui::IRect rowRect(int32_t row) const noexcept;
  ui::IRect sortRect(SampleSort s) const noexcept;

  static constexpr uint32_t kMaxRows = library::kMaxResults;
  static constexpr float kWidth = 580.0f, kHeight = 520.0f;  // logical px, the default (at most the window less a margin)
  static constexpr float kMinWidth = 380.0f, kMinHeight = 300.0f, kMaxSize = 4000.0f;
  static constexpr float kStripHeight = 64.0f;  // SP.2: the preview strip
  static constexpr float kEdge = 6.0f;          // SP.2: the resize grip along the right and bottom edges
  static constexpr float kFilterRow = 26.0f;    // SP.3: the places switch and the chips
  static constexpr float kSideWidth = 132.0f;  // BR17.D: the sidebar column
  static constexpr float kIndent = 14.0f;      // BR17.D: a tree level
  static constexpr float kPointerGap = 12.0f;                // as the node menu's
  static constexpr float kHoverSlop = 4.0f;                  // BR.X: logical px the pointer moves before hover takes over
  void finishOpening() noexcept;        // shown at once (scenes, goldens)
  float openProgress() const noexcept;  // 0 … 1

  ui::ISize contentExtent(ui::ISize viewport) const override;
  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  void onFrame(double now) override;
  void onTimer(uint32_t id) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override;
  bool onKey(const ui::KeyEvent& e) override;
  bool onText(const ui::TextEvent& e) override;
  ui::InfoText info() const override;
  std::string_view tooltip() const override { return tip_; }
  ui::Cursor cursorAt(ui::Vec2 pos) const override;

  // ---- PreviewSource (the strip) ----
  ViewContext& previewContext() const override { return ctx_; }
  const media::WaveformOverview* previewOverview() const noexcept override { return overviews_.overview(); }
  const media::SampleWindow* previewSamples() const noexcept override { return overviews_.samples(); }
  bool hasPreviewItem() const noexcept override { return auditionIndex_ != nullptr; }
  double previewLength() const noexcept override { return auditionSeconds_; }
  double previewPosition() override;
  void scrubTo(double seconds) override;
  bool previewOn() const noexcept override;
  void setPreviewOn(bool on) override;
  bool sync() const noexcept override;
  void setSync(bool on) override;
  std::string_view previewHint() const noexcept override { return "Click a sample to hear it"; }

  // ---- FilterSource (the chips) ----
  const BrowserFilters& filters() const noexcept override { return filters_; }
  const std::vector<std::string>& allTags() const noexcept override { return allTags_; }
  void setFilters(BrowserFilters f) override;

  // ---- SourceHost (the sidebar; BR17.D) ----
  ViewContext& hostContext() const noexcept override { return ctx_; }
  const library::Index* hostIndex() const noexcept override { return searchIndex_.get(); }
  BrowserSource hostSource() const noexcept override { return source_; }
  void chooseSource(BrowserSource s) override { setSource(s); }
  bool listsCategories() const noexcept override { return false; }
  bool listsAll() const noexcept override { return true; }

private:
  struct Metrics {
    int32_t pad, header, titleW, rowH, sortW, sortH;
  };
  Metrics metrics() const noexcept;
  ui::IRect listRect() const noexcept;
  int32_t contentHeight() const noexcept;
  void submit();                                                  // the query changed (or the index)
  void apply(std::shared_ptr<const library::SearchResult> r);     // a finished result → rows
  // From result_ (a new result, another sort). `keepPath` set: the same query again (a new index): the highlighted
  // sample (by that path) and the scroll stay; otherwise the first row, from the top.
  void rebuildRows(const std::string* keepPath = nullptr);
  bool sortInert() const noexcept;  // BR.X: no text: the list is Most used whatever the sort
  void ensureVisible(int32_t row);
  int32_t rowAt(ui::Vec2 p) const noexcept;
  void audition(int32_t row, bool play = false);  // loads the head and the waveform; plays when `play` or the preview is on
  void stopAudition();
  void savedSize();                           // SP.2: the size into ViewPrefs (the end of a resize drag)
  uint8_t edgeAt(ui::Vec2 p) const noexcept;  // SP.2: 1 right, 2 bottom, 3 the corner, 0 none
  void libraryLists();                        // SP.3: the sidebar's items and the tags, from the index searched
  bool filtering() const noexcept { return filters_.any(); }
  std::string rowPath(int32_t row) const;     // a sample's path, a folder's path ("" none)
  void toggleFolder(int32_t row);
  void close();
  void paintMenu(ui::PaintContext& ctx);

  ViewContext& ctx_;
  SamplePickerOptions opt_;
  ui::TextBuffer buf_;
  std::shared_ptr<const library::Index> index_;        // the rows' (the last applied result's)
  std::shared_ptr<const library::Index> searchIndex_;  // the one searched (index_ once its result arrives: BR.X)
  std::shared_ptr<const library::EntryTags> searchTags_;
  std::unique_ptr<library::Searcher> searcher_;
  std::shared_ptr<const library::SearchResult> result_;  // the last finished one (of index_)
  uint64_t ticket_ = 0;
  std::vector<Row> rows_;
  int32_t hi_ = -1;
  int32_t scroll_ = 0;  // device px
  bool hoverArmed_ = true;  // BR.X: false after a key moved the highlight, until the pointer moves kHoverSlop from armAt_
  ui::Vec2 armAt_{}, pointer_{-1e9f, -1e9f};
  bool closing_ = false;
  double openAt_ = -1.0;  // the open animation's clock (menu_parts)
  ViewContext::Subscription libSub_;
  mutable std::string infoBody_;  // (info()'s text: InfoText holds views)
  std::shared_ptr<char> life_ = std::make_shared<char>();
  // SP.2
  float w_ = kWidth, h_ = kHeight;  // logical px
  browser::PreviewStrip* strip_ = nullptr;
  OverviewLoader overviews_;
  std::shared_ptr<const library::Index> auditionIndex_;  // the auditioned sample (its index and entry)
  uint32_t auditionEntry_ = 0;
  double auditionSeconds_ = 0.0;
  uint32_t pollTimer_ = 0;
  uint8_t resize_ = 0;  // the edges a drag moves
  ui::Vec2 resizeAt_{};
  float resizeW0_ = 0.0f, resizeH0_ = 0.0f;
  int32_t pressRow_ = -1;  // a press on a row (a drag out starts from it)
  ui::Vec2 pressAt_{};
  bool dragStarted_ = false;
  int32_t hoverRow_ = -1;
  std::vector<uint8_t> cut_;  // per row: its name was shortened in the last paint
  std::string tip_;           // the hovered row's whole name when it was shortened
  // SP.3
  browser::FilterChips* chips_ = nullptr;
  BrowserFilters filters_;
  std::vector<std::string> allTags_;
  // BR17.D
  browser::Sidebar* side_ = nullptr;
  BrowserSource source_{BrowserSource::Kind::Place, 0};
  bool sourceChosen_ = false;           // false: the default (the Samples folder's place) once an index is known
  std::vector<std::string> openDirs_;   // the open folders, by path (sorted)
  std::map<std::string, bool> searchDirs_;  // SP.4: folders the user opened (true) or closed during this search, by path
  bool listKeys_ = false;  // SP.4: the arrows were last used on the list (Right / Left are the tree's), not the text
};

// Opens the picker in `from`'s tree's overlay layer, focused, beside device point `at` exactly as openNodeMenu places
// its menu (kPointerGap right of and below it, left of it when there is no room). Null when there is no overlay layer.
SamplePicker* openSamplePicker(ui::Widget& from, ui::Vec2 at, ViewContext& ctx, SamplePickerOptions options);

}  // namespace pq::views
