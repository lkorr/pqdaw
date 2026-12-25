#pragma once

// The browser panel (T5.10; SPEC §9.1; docs/plans/M5.md T5.10), in ShellSlot::Browser (Ctrl+Alt+B; View > Browser):
//
//   ┌ [ Search (Ctrl+F)                 ] ┐   main/body/top/browser/browser/search
//   │ ● ● ● ● ● ● ●  (colour collections) │   …/chips        a chip filters the list by its collection (click)
//   ├────────────┬────────────────────────┤
//   │ COLLECTIONS│ Name   Type Dur BPM Hz │   …/sidebar      a click selects the source of the list
//   │  Red …     │ ▾ Drums                │   …/list         the list: a virtualised tree (a place: its folders and
//   │ CATEGORIES │     Kick.wav  …        │                  files) or a flat result list (a category, a collection,
//   │  Samples … │     Snare.wav …        │                  or any search text: best matches first); columns sort
//   │ PLACES     │                        │                  by a click on their header (again: descending)
//   │  User Lib… │                        │
//   ├────────────┴────────────────────────┤
//   │ [Prev] ▁▃▅▇▅▃▁ waveform   [-6 dB] [Sync] │  …/preview      scrub on click; preview on/off; volume; Raw / Sync
//   └──────────────────────────────────────┘
//
// Keys (the panel's own, while focus is inside it; HOTKEYS "Browser"): Up / Down select (with preview on, a sample
// starts playing); Left / Right fold / unfold a folder (Left on a file: its folder); Enter loads the selection (a
// sample becomes a clip at the start marker on the selected audio track, else on a new one; presets and devices load
// with T5.11); Esc stops the preview; typing a printable character goes to the search field. Ctrl+F (browser.search)
// shows the browser and focuses the search field.
// Mouse: click selects (and previews), double-click loads, a drag carries the selection as a BrowserItems payload
// (pq/ui/drag.h: the arrangement takes it like files from Explorer), right-click opens the item's menu (collections,
// Show in Explorer, Rename / Delete in the User Library). A folder from Explorer dropped on the panel becomes a place.
//
// Cost: rows are an index array (4 bytes each) rebuilt only when the index, the source, the query, the sort or a fold
// changes; a paint draws only the visible rows (≤ 1 ms for a 200k-row list: row paint is O(visible)). Searching runs
// on library::Searcher's worker when the app installed a UI poster (a newer keystroke cancels the stale query; typing
// more narrows the previous result), synchronously otherwise (tests, scenes). The preview waveform is built on a
// background thread (media's loadOrBuildOverview into the shared waveform cache) and drawn from its overview levels.
//
// UI thread only.

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "pq/document/model.h"
#include "pq/library/index.h"
#include "pq/library/plugins.h"
#include "pq/library/search.h"
#include "pq/media/waveform.h"
#include "pq/ui/controls.h"
#include "pq/ui/widget.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/preview_source.h"
#include "pq/views/prefs/plugin_prefs.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;
class Library;

// Where the list comes from.
struct BrowserSource {
  enum class Kind : uint8_t { Place, Category, Collection, All };  // SP.4: All: every place, one flat list
  Kind kind = Kind::Category;
  uint32_t index = static_cast<uint32_t>(library::Category::Samples);  // place index / Category / collection 0..6
  bool operator==(const BrowserSource&) const = default;
};

enum class BrowserColumn : uint8_t { Name, Type, Duration, Bpm, Rate, Relevance };

struct BrowserRow {
  uint32_t id = 0;     // an entry, or (dir) a directory of the index, or (device) a catalog device (deviceRows())
  uint16_t depth = 0;  // tree indent
  bool dir = false;
  bool device = false;  // T5.11: a catalog device (Instruments / Audio Effects list its presets under it)
  bool plugin = false;  // VP.7: a row of the Plugins category (id: pluginRows())
  bool factory = false;  // PS.1: a preset that ships with the program (id: doc::factoryPresets(); path: factoryPresetPath)
  bool virtualRow() const noexcept { return device || plugin || factory; }  // no file of the index
};

// VP.7: a row of the Plugins category's tree — Instruments / Effects, a vendor in it, a plugin (its presets under it).
// PB.2: and at the bottom the "Couldn't load (n)" section (closed by default) with a Failed row per file the last scan
// could not load (its reason: the row's tooltip; PB.1: builds that are no Windows x64 plugin are Skipped by the scanner,
// never in that list).
struct BrowserPluginRow {
  enum class Kind : uint8_t { Section, Vendor, Plugin, Failed };
  Kind kind = Kind::Plugin;
  std::string label;
  int32_t item = -1;  // Plugin: its library::PluginList item
  std::string key;    // what the fold state and the selection remember ("plugins:i", "plugins:i/<vendor>", the item path)
  bool foldable = false;  // a section, a vendor, a plugin with presets
  bool startsOpen = false;  // its fold state unless flipped (sections and vendors open; plugins, Couldn't load closed)
  std::string detail;       // Failed: the file's path and why it failed (the tooltip)
};

// PB.2: a plugin row's format tags, in fixed columns at the row's end (VST3, then CLAP; a format it lacks: an empty
// column): plain text, the default format marked. A click on one adds that format.
struct BrowserPluginTag {
  std::string_view label;  // "VST3" / "CLAP"
  int32_t ref = -1;        // the PluginList ref (−1: not in that format: an empty column)
  bool isDefault = false;
};

// T5.11: a catalog device as a row of the Instruments / Audio Effects tree.
struct BrowserDeviceRow {
  std::string name;   // "EQ Eight", "Audio Effect Rack"
  std::string patch;
  doc::DeviceKind kind = doc::DeviceKind::AudioEffect;
};

// T5.11: the filter chips (duration, BPM, rate, channels): each cycles through a few ranges (0 = any).
struct BrowserFilters {
  uint8_t duration = 0;  // 0 any, 1 < 1 s, 2 1–10 s, 3 10–60 s, 4 > 60 s
  uint8_t bpm = 0;       // 0 any, 1 < 100, 2 100–130, 3 > 130
  uint8_t rate = 0;      // 0 any, 1 44.1 kHz, 2 48 kHz, 3 88.2 / 96 kHz, 4 above
  uint8_t channels = 0;  // 0 any, 1 mono, 2 stereo
  std::vector<std::string> tags;  // free tags the entries must have (all of them)
  bool any() const noexcept { return duration || bpm || rate || channels || !tags.empty(); }
  bool operator==(const BrowserFilters&) const = default;
};
inline constexpr uint8_t kFilterSteps[4] = {5, 4, 5, 3};  // states per chip (duration, BPM, rate, channels)
// "Dur: 1–10 s", "BPM: Any", … (chip 0 … 3 at state s).
std::string filterChipLabel(uint32_t chip, uint8_t state);
// SP.3: the chips' ranges and tags as a search filter (what the browser and the Tab sample picker search with).
void applyFilters(const BrowserFilters& f, library::SearchFilter& out);

// SP.3: what the filter chips (views/src/browser/browser_parts.h FilterChips) read and edit — the browser panel, the
// Tab sample picker.
class FilterSource {
public:
  virtual ~FilterSource() = default;
  virtual const BrowserFilters& filters() const noexcept = 0;
  virtual const std::vector<std::string>& allTags() const noexcept = 0;  // the library's free tags, sorted
  virtual void setFilters(BrowserFilters f) = 0;
};

// BR17.D: what the browser's sidebar (browser_parts.h Sidebar) lists and drives — the browser panel, the Tab sample
// picker (which shows its Collections and Places, no Categories).
class SourceHost {
public:
  virtual ~SourceHost() = default;
  virtual ViewContext& hostContext() const noexcept = 0;
  virtual const library::Index* hostIndex() const noexcept = 0;
  virtual BrowserSource hostSource() const noexcept = 0;
  virtual void chooseSource(BrowserSource s) = 0;
  virtual bool listsCategories() const noexcept { return true; }
};

// BR17.D: the rows of a place's folder tree (the browser's list and the sample picker's; SP.4: searched too):
// depth-first, each folder's subfolders (by name) and then its files (sortFiles orders them; null: the index's order);
// a folder's contents only when open(dir). `keep` (null: all): the files listed, in index order (a search's matches); a
// folder is then listed only when one of them lies somewhere below it. The cost is the folders and `keep`, not the index.
void buildPlaceTree(const library::Index& ix, uint32_t place, const std::function<bool(uint32_t dir)>& open,
                    const std::vector<uint32_t>* keep, const std::function<void(std::vector<BrowserRow>&)>& sortFiles,
                    std::vector<BrowserRow>& out);
// SP.4: per directory: 1 when one of `keep` lies in it or below it.
std::vector<uint8_t> foldersHolding(const library::Index& ix, const std::vector<uint32_t>& keep);
// SP.4: a searched tree (`r`: a finished SearchQuery::folders search with a text). Per directory: 1 when it starts open —
// what is above a folder found by its name (not that folder itself, nor what is in it), and everything around a single
// match. And the search's order: the place of each of its best matches (entry -> 0, 1, …).
std::vector<uint8_t> searchOpenFolders(const library::Index& ix, const library::SearchResult& r);
std::unordered_map<uint32_t, uint32_t> searchRanks(const library::SearchResult& r);

namespace browser {
class Sidebar;
class List;
class PreviewStrip;
class Chips;
class FilterChips;
class HotSwapBar;
class IndexStatus;
}  // namespace browser

class BrowserPanel : public ui::Widget, public PreviewSource, public FilterSource, public SourceHost {  // SP.2: its preview strip reads it as a PreviewSource
public:
  explicit BrowserPanel(Shell& shell);
  ~BrowserPanel() override;

  // --- state (tests drive these directly as well as through input) ---
  void setSource(BrowserSource s);
  const BrowserSource& source() const noexcept { return source_; }
  void setQuery(std::string text);  // what the search field holds
  const std::string& query() const noexcept { return query_; }
  void setCollectionFilter(uint8_t bits);
  uint8_t collectionFilter() const noexcept { return collections_; }
  void setSort(BrowserColumn c, bool descending);
  BrowserColumn sortColumn() const noexcept { return sort_; }
  bool sortDescending() const noexcept { return descending_; }
  // The rows shown now (after the last search result / tree change).
  std::span<const BrowserRow> rows() const noexcept { return rows_; }
  const library::Index* index() const noexcept { return index_.get(); }
  // Folders: open / closed (a place's root is always open).
  bool folderOpen(uint32_t dir) const noexcept;
  void setFolderOpen(uint32_t dir, bool open);
  // T5.11: a foldable row (a folder, or a catalog device with its presets) open / closed.
  bool rowOpen(const BrowserRow& r) const noexcept;
  void setRowOpen(const BrowserRow& r, bool open);
  bool rowFoldable(const BrowserRow& r) const noexcept;  // a folder, a catalog device, a foldable plugin row
  const std::vector<BrowserDeviceRow>& deviceRows() const noexcept { return deviceRows_; }
  // VP.7: the Plugins category (pq/library/plugins.h): the catalog as listed, the rows of its tree, a plugin row's
  // format tags (PB.2: both columns, VST3 then CLAP; none for another row) and the item path of a plugin in one format
  // (ref: a PluginList ref index; −1 = its default format). Both formats: a tag or the row's menu adds the other one.
  const library::PluginList& plugins() const noexcept { return plugins_; }
  const std::vector<BrowserPluginRow>& pluginRows() const noexcept { return pluginRows_; }
  static constexpr size_t kPluginTagColumns = 2;
  static constexpr float kPluginTagColumn = 34.0f;  // logical px per tag column
  std::array<BrowserPluginTag, kPluginTagColumns> pluginTags(const BrowserRow& r) const;
  // PB.2: the Couldn't load section's files (the scan port's failed files), as listed.
  const std::vector<PluginScanFile>& pluginFailures() const noexcept { return pluginFailed_; }
  size_t failedCount() const noexcept { return pluginFailed_.size(); }
  bool showingPlugins() const noexcept { return pluginMode(); }  // VP.13b: the plugin columns / no sample filters
  std::string pluginItemPath(const library::PluginItem& it, int32_t ref = -1) const;
  // Adds the plugin of row `row` in format `ref` (−1 default) to the selected track (as loadSelection does).
  bool loadPlugin(int32_t row, int32_t ref = -1);
  // The row of a path (an entry's, or a catalog item path), −1 when not shown.
  int32_t rowOf(std::string_view path) const;

  // ---- T5.11 ----
  // Hot-swap mode (see HotSwapTarget): shows the browser on the matching items; None leaves it.
  void setHotSwap(HotSwapTarget t);
  const HotSwapTarget& hotSwap() const noexcept { return hotSwap_; }
  // Filter chips (duration, BPM, rate, channels, free tags).
  void setFilters(BrowserFilters f) override;
  const BrowserFilters& filters() const noexcept override { return filters_; }
  // The free tags of the library (the tag chips), sorted.
  const std::vector<std::string>& allTags() const noexcept override { return allTags_; }
  // Selection (−1: none). Selecting a sample loads its head; with preview on it plays.
  int32_t selected() const noexcept { return selected_; }
  void select(int32_t row, bool preview = true);
  std::string selectedPath() const;
  // Loads the selection (Enter / double-click). False when nothing could be loaded.
  bool loadSelection();
  // Waits until the search in flight (if any) has delivered (tests).
  void waitForSearch();
  // Preview settings.
  bool previewOn() const noexcept override { return lib_.previewSettings().on; }  // SP.1: the Library's (the sample picker's too)
  void setPreviewOn(bool on) override;
  bool sync() const noexcept override { return lib_.previewSettings().sync; }
  void setSync(bool on) override;
  void focusSearch();
  // The ghost of a drag of the selection (tests).
  ui::DragPayload selectionPayload() const;
  ui::TextEdit& searchField() const noexcept { return *search_; }
  browser::List& list() const noexcept { return *list_; }
  browser::FilterChips& filterChips() const noexcept { return *filterChips_; }
  browser::HotSwapBar& hotSwapBar() const noexcept { return *hotSwapBar_; }
  // The list widget (focus, scrolling) and a row's device-px rect (tests, scenes).
  ui::Widget& listWidget() const noexcept;
  ui::IRect rowRect(int32_t row) const noexcept;
  // PB.2: a plugin row's format tag column (pluginTags order; a click there adds that format) and the tooltip a row
  // shows on hover (a Couldn't load file's reason).
  ui::IRect pluginTagRect(int32_t row, size_t column) const noexcept;
  std::string rowTooltip(int32_t row) const;
  // T5.x-index-progressive: the indexing line under the column header ("" = hidden): "Indexing Samples: 12,345 /
  // 118,842" while the indexer probes, "Listing Samples: 45,678 files" while a rebuild has listed for > 300 ms.
  // Polled from Indexer::progress() on each library change and every 250 ms while the indexer is busy.
  const std::string& indexingText() const noexcept { return indexingText_; }
  float indexingFraction() const noexcept { return indexingFraction_; }  // probed / to probe; < 0 = no bar
  bool indexingShown() const noexcept;  // the line is visible
  void updateIndexing();

  struct Stats {
    uint64_t rebuilds = 0;     // row arrays built
    uint64_t searches = 0;     // queries run (sync) or submitted (worker)
    uint32_t rowsPainted = 0;  // last list paint
    double lastPaintMs = 0;    // last list paint (CPU, the draw list only)
  };
  const Stats& stats() const noexcept { return stats_; }
  Stats& statsMut() noexcept { return stats_; }

  bool onKey(const ui::KeyEvent& e) override;
  void paint(ui::PaintContext& ctx) override;
  ui::DropFeedback dragOver(const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods) override;
  ui::DropEffect drop(const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods) override;
  // T5.12: arrangement clips dropped on the list: saved as .pqclip files into the folder under the pointer (a folder row,
  // a file's folder, else the place shown / the User Library's Clips folder); Alt = rendered to WAV instead
  // (setClipRenderer; with no folder under the pointer, into the Samples folder). Returns the files written.
  std::vector<std::string> saveDroppedClips(const ui::DragPayload& p, std::string_view folder, bool render);
  // The folder a drop at `pos` (device px) goes to ("" none); `render`: an Alt-drop (rendered WAV files).
  std::string dropFolderAt(ui::Vec2 pos, bool render = false) const;
  void onTimer(uint32_t id) override;

  // --- helpers the parts share ---
  ViewContext& context() const noexcept { return ctx_; }
  // ---- SourceHost (the sidebar; BR17.D) ----
  ViewContext& hostContext() const noexcept override { return ctx_; }
  const library::Index* hostIndex() const noexcept override { return index_.get(); }
  BrowserSource hostSource() const noexcept override { return source_; }
  void chooseSource(BrowserSource s) override { setSource(s); }
  // The text of a column for a row ("" when it has none).
  std::string cellText(const BrowserRow& r, BrowserColumn c) const;
  void openContextMenu(int32_t row, ui::Vec2 at);
  const media::WaveformOverview* previewOverview() const noexcept override { return overviews_.overview(); }
  // WF.1: the selected sample's frames when it is short (≤ kPreviewSampleFrames: its strip is below the overview's
  // resolution, so the waveform is drawn from the samples, never the overview stretched); null: long, or not read yet.
  const media::SampleWindow* previewSamples() const noexcept override { return overviews_.samples(); }
  inline static constexpr uint64_t kPreviewSampleFrames = OverviewLoader::kPreviewSampleFrames;
  double previewLength() const noexcept override;  // seconds of the selected sample (0: none)
  double previewPosition() override;               // seconds (< 0: not playing)
  void scrubTo(double seconds) override;           // click in the preview waveform
  ViewContext& previewContext() const override { return ctx_; }
  bool hasPreviewItem() const noexcept override { return selected_ >= 0; }
  void startPreview(double fromSeconds = 0);
  void stopPreview();
  bool previewPlaying();

private:
  void buildDeviceTree();
  void buildPluginTree();  // VP.7
  void openPluginMenu(int32_t row, ui::Vec2 at);
  bool pluginMode() const noexcept;
  void syncPlugins();      // the catalog again when its generation moved (PB.2: the failed files when the scan's revision did)
  bool pluginsStale() const;
  std::string rowPath(const BrowserRow& r) const;
  int32_t findRow(const std::string& key) const;
  void buildHotSwap();
  bool deviceTreeMode() const noexcept;
  void takePendingRename();
  void loadInPlace();
  void onLibrary();
  void refresh(bool keepSelection = true);   // runs (or submits) the search / rebuilds the tree
  void applyResult(std::shared_ptr<const library::SearchResult> r);
  void buildTree();
  void sortRows();
  void sortFiles(std::vector<BrowserRow>& v) const;
  std::vector<BrowserRow> matchingFactoryPresets() const;  // PS.1: those the search text finds, for the shown category
  bool searching() const noexcept;           // the rows are a search's (flat, or SP.4: a place's tree narrowed)
  void showResult();                         // result_ → rows
  library::SearchQuery currentQuery() const;
  void selectionChanged(bool preview);
  void requestOverview();

  Shell& shell_;
  ViewContext& ctx_;
  Library& lib_;
  ViewContext::Subscription libSub_;
  ui::TextEdit* search_ = nullptr;
  browser::Chips* chips_ = nullptr;
  browser::Sidebar* sidebar_ = nullptr;
  browser::List* list_ = nullptr;
  browser::PreviewStrip* strip_ = nullptr;
  browser::FilterChips* filterChips_ = nullptr;
  browser::HotSwapBar* hotSwapBar_ = nullptr;
  browser::IndexStatus* indexStatus_ = nullptr;
  std::string indexingText_;
  float indexingFraction_ = -1.0f;
  uint32_t indexTimer_ = 0;
  std::vector<BrowserDeviceRow> deviceRows_;
  std::vector<std::string> openDevices_;  // patches of the unfolded device rows
  library::PluginList plugins_;                 // VP.7
  uint64_t pluginsGen_ = ~0ull;
  std::vector<PluginScanFile> pluginFailed_;    // PB.2
  uint64_t pluginScanRev_ = ~0ull;
  std::vector<BrowserPluginRow> pluginRows_;
  std::vector<std::string> pluginFolds_;        // keys whose fold state is not the default (sections / vendors open)
  HotSwapTarget hotSwap_;
  std::string hotSwapLoaded_;  // the item hot-swap last loaded (Enter does not load it again: M5 review M10)
  BrowserFilters filters_;
  std::vector<std::string> allTags_;

  std::shared_ptr<const library::Index> index_;
  std::shared_ptr<const library::EntryTags> tags_;
  BrowserSource source_{};
  std::string query_;
  uint8_t collections_ = 0;
  BrowserColumn sort_ = BrowserColumn::Relevance;
  bool descending_ = false;
  std::vector<BrowserRow> rows_;
  std::vector<uint32_t> openDirs_;  // sorted dir ids (the index's) that are unfolded
  std::map<uint32_t, bool> searchDirs_;  // SP.4: folders the user opened / closed during this search
  std::vector<uint8_t> searchOpen_;      // SP.4: the shown tree is a search's: what starts open (searchOpenFolders); else empty
  std::string openFor_;             // the place root the fold state belongs to (a new index keeps it by path)
  int32_t selected_ = -1;
  std::string selectedKey_;         // the selected row's path: kept across rebuilds
  std::shared_ptr<const library::SearchResult> result_;  // the last finished one (narrowing)
  std::unique_ptr<library::Searcher> searcher_;
  uint64_t ticket_ = 0;

  // SP.2: the selected sample's overview (and WF.1 frames): one worker, the newest selection wins (M5 review H6).
  OverviewLoader overviews_;
  uint32_t pollTimer_ = 0;
  std::shared_ptr<char> life_ = std::make_shared<char>();
  Stats stats_;
};

// Installs the panel into ShellSlot::Browser (widens the slot) and the browser.search action (installDefaultContent).
BrowserPanel& installBrowser(Shell& shell);
// The installed panel (null when none).
BrowserPanel* findBrowser(Shell& shell);

}  // namespace pq::views
