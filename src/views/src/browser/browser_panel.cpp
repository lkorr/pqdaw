// T5.10: the browser panel's state and logic (pq/views/browser/browser_panel.h); its parts paint in browser_parts.cpp.

#include "pq/views/browser/browser_panel.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>

#include "browser_parts.h"
#include "pq/core/file_io.h"
#include "pq/document/model.h"
#include "pq/library/indexer.h"
#include "pq/library/tags.h"
#include "pq/ui/overlay.h"
#include "pq/ui/theme.h"
#include "pq/document/devices.h"
#include "pq/document/module_presets.h"
#include "pq/document/modules.h"
#include "pq/document/note_devices.h"
#include "pq/document/plugin_devices.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/browser/preview_port.h"
#include "pq/views/file_probes.h"
#include "pq/views/midi_import.h"
#include "pq/views/mos_wheel/mos_wheel.h"
#include "pq/views/sample_drop.h"
#include "pq/views/shell/shell.h"
#include "pq/views/waveforms.h"

namespace pq::views {

using namespace pq::ui;
namespace bm = browser::metrics;

namespace {

constexpr uint32_t kPollTimer = 1;
constexpr double kPollSeconds = 1.0 / 30.0;

bool isSample(const library::Index& ix, uint32_t e) { return ix.kind(e) == library::ItemKind::Sample; }

std::string extensionOf(std::string_view name) {
  const size_t dot = name.find_last_of('.');
  if (dot == std::string_view::npos) return {};
  std::string e(name.substr(dot + 1));
  for (char& c : e) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
  return e;
}

}  // namespace

// --- construction ---------------------------------------------------------------------------------------------------

BrowserPanel::BrowserPanel(Shell& shell)
    : Widget("browser"), shell_(shell), ctx_(shell.context()), lib_(shell.context().library()) {
  setLayout(LayoutKind::Column);
  setFocusable(true);
  setClipChildren(true);
  auto& top = add<Widget>("top");
  top.setLayout(LayoutKind::Column);
  top.setHeight(Length::fixed(66));
  top.setPadding({6, 6, 6, 2});
  top.setGap(4);
  search_ = &top.add<TextEdit>("search");
  search_->setHeight(Length::fixed(20));
  search_->setPlaceholder("Search (Ctrl+F)");
  search_->setInfo("Search", "Finds files by name and tag as you type; a place keeps its folders, narrowed (a folder found by "
                            "its name shows all it holds), All gives one list, best match first (letters in order; word starts count most). "
                             "Up / Down move the selection, Enter loads it.");
  search_->onChange = [this](const std::string& t) { setQuery(t); };
  // M5 review H5: Enter in the field loads the selection ("type, then Enter"); Esc stops the preview (then leaves
  // hot-swap), and only an Esc with nothing else to stop clears the query.
  search_->onEnter = [this] { (void)loadSelection(); };
  search_->revertOnEscape = false;
  search_->onCancel = [this] {
    if (previewPlaying()) stopPreview();
    else if (hotSwap_.kind != HotSwapTarget::Kind::None) setHotSwap({});
    else if (!query_.empty()) {
      search_->setText({});
      setQuery({});
    }
  };
  chips_ = &top.add<browser::Chips>(*this);
  chips_->setHeight(Length::fixed(bm::kChipSize + 2));
  filterChips_ = &top.add<browser::FilterChips>(*this);  // T5.11
  filterChips_->setHeight(Length::fixed(bm::kFilterChipHeight));
  hotSwapBar_ = &add<browser::HotSwapBar>(*this);  // T5.11: shown while hot-swapping
  hotSwapBar_->setHeight(Length::fixed(bm::kRowHeight + 4));
  hotSwapBar_->setVisible(false);

  auto& body = add<Widget>("body");
  body.setLayout(LayoutKind::Row);
  body.setHeight(Length::flex(1));
  body.setGap(1);
  sidebar_ = &body.add<browser::Sidebar>(*this);
  sidebar_->setWidth(Length::fixed(bm::kSidebarWidth));
  auto& content = body.add<Widget>("content");
  content.setLayout(LayoutKind::Column);
  content.setWidth(Length::flex(1));
  content.add<browser::ColumnHeader>(*this).setHeight(Length::fixed(bm::kHeaderHeight));
  indexStatus_ = &content.add<browser::IndexStatus>(*this);  // T5.x-index-progressive: shown while indexing
  indexStatus_->setHeight(Length::fixed(bm::kRowHeight));
  indexStatus_->setVisible(false);
  auto& scroll = content.add<ScrollView>("scroll", false, true);
  scroll.setHeight(Length::flex(1));
  scroll.setWheelStep(bm::kRowHeight * 3);
  list_ = &scroll.add<browser::List>(*this);

  strip_ = &add<browser::PreviewStrip>(*this);
  strip_->setHeight(Length::fixed(bm::kStripHeight));

  if (ctx_.uiPoster()) {
    searcher_ = std::make_unique<library::Searcher>();
    searcher_->setOnResult([post = ctx_.uiPoster(), alive = std::weak_ptr<char>(life_), this](uint64_t) {
      post([alive, this] {
        if (!alive.lock()) return;
        if (auto r = searcher_->latest(); r && r->ticket == ticket_) applyResult(std::move(r));
      });
    });
  }
  libSub_ = ctx_.observe([this](uint32_t bits) {
    if (bits & view_change::kLibrary) onLibrary();
  });
  onLibrary();
}

BrowserPanel::~BrowserPanel() {
  lib_.setHotSwapHandler(nullptr);
  if (pollTimer_) cancelTimer(pollTimer_);
  if (indexTimer_) cancelTimer(indexTimer_);
  if (PreviewPort* p = lib_.preview(); p && p->playing()) p->stop();
}

void BrowserPanel::paint(PaintContext& ctx) {
  if (const Theme* th = ctx.res.theme) ctx.dl.addRectFilled(rect().toRect(), th->surface.panel);
}

// --- state ---------------------------------------------------------------------------------------------------------

void BrowserPanel::onLibrary() {
  const auto idx = lib_.index();
  const auto tags = lib_.entryTags(idx);  // M5 review M15: the tags of this very index
  if (std::vector<std::string> all = lib_.tags().allTags(); all != allTags_) {  // T5.11: the tag chips
    std::sort(all.begin(), all.end(), [](const std::string& a, const std::string& b) { return library::compareFolded(a, b) < 0; });
    allTags_ = std::move(all);
    std::erase_if(filters_.tags, [&](const std::string& t) {
      return std::none_of(allTags_.begin(), allTags_.end(), [&](const std::string& a) { return a == t; });
    });
    filterChips_->invalidateChips();
  }
  // The places are the index's (the indexer was given the library's; a fixed index brings its own).
  const size_t places = idx ? idx->places.size() : lib_.places().size();
  if (source_.kind == BrowserSource::Kind::Place && source_.index >= places)
    source_ = {BrowserSource::Kind::Category, static_cast<uint32_t>(library::Category::Samples)};
  if (!index_ && idx && !idx->places.empty() && source_.kind == BrowserSource::Kind::Category && rows_.empty())
    source_ = {BrowserSource::Kind::Place, 0};  // the first index: start on the first place (the User Library)
  updateIndexing();
  if (idx == index_ && tags == tags_) {
    sidebar_->rebuild();
    if (pluginMode() && pluginsStale()) refresh();  // VP.7: a plugin scan finished
    takePendingRename();
    return;
  }
  if (index_ && idx && idx != index_) {  // SP.4: the folds are kept by path (a scan that found a folder moves the ids)
    const auto moved = [&](uint32_t d) {
      if (d >= index_->dirCount()) return library::Index::kNone;
      const std::string& root = index_->places[index_->dirs.place[d]].root;
      for (uint32_t pl = 0; pl < idx->places.size(); ++pl)
        if (idx->places[pl].root == root) return idx->findDir(pl, index_->dirRelPath(d));
      return library::Index::kNone;
    };
    std::vector<uint32_t> open;
    for (const uint32_t d : openDirs_)
      if (const uint32_t n = moved(d); n != library::Index::kNone) open.push_back(n);
    std::sort(open.begin(), open.end());
    openDirs_ = std::move(open);
    std::map<uint32_t, bool> folds;
    for (const auto& [d, on] : searchDirs_)
      if (const uint32_t n = moved(d); n != library::Index::kNone) folds.emplace(n, on);
    searchDirs_ = std::move(folds);
    searchOpen_.clear();  // (the rows are rebuilt below; a search's when it arrives)
    if (searching()) {  // never old ids over the new index (the layout, and so the scroll, waits for the result)
      rows_.clear();
      selected_ = -1;
    }
  }
  index_ = idx;
  sidebar_->rebuild();
  tags_ = tags;
  result_.reset();
  refresh();
  takePendingRename();
}

namespace {

std::string withThousands(uint32_t n) {
  std::string digits = std::to_string(n);
  std::string out;
  for (size_t i = 0; i < digits.size(); ++i) {
    if (i > 0 && (digits.size() - i) % 3 == 0) out.push_back(',');
    out.push_back(digits[i]);
  }
  return out;
}

}  // namespace

bool BrowserPanel::indexingShown() const noexcept { return indexStatus_->visible(); }

void BrowserPanel::updateIndexing() {
  std::string text;
  float frac = -1.0f;
  bool busy = false;
  if (const library::Indexer* ix = lib_.indexer()) {
    const library::IndexerProgress p = ix->progress();
    busy = p.busy();
    const std::string& name = p.placeName.empty() ? p.placeRoot : p.placeName;
    if (p.phase == library::IndexerProgress::Phase::Probing && p.filesToProbe > 0) {
      text = "Indexing " + name + ": " + withThousands(p.filesProbed) + " / " + withThousands(p.filesToProbe);
      frac = static_cast<float>(p.filesProbed) / static_cast<float>(p.filesToProbe);
    } else if (p.phase == library::IndexerProgress::Phase::Listing && p.phaseMs >= 300.0) {
      text = "Listing " + name + ": " + withThousands(p.filesListed) + " files";
    }
  }
  if (text != indexingText_ || frac != indexingFraction_) {
    if (text.empty() != indexingText_.empty()) {
      indexStatus_->setVisible(!text.empty());
      invalidateLayout();
    }
    indexingText_ = std::move(text);
    indexingFraction_ = frac;
    indexStatus_->markDirty();
  }
  if (busy && !indexTimer_) indexTimer_ = requestTimer(0.25);
}

// T5.11: a file just saved ("Save Preset", "Save as New Device", "Save to Library") is renamed inline once the index
// has it: the browser shows it (its place's tree, its folders unfolded) and opens the name field.
void BrowserPanel::takePendingRename() {
  if (lib_.pendingRename.empty() || !index_ || hotSwap_.kind != HotSwapTarget::Kind::None) return;
  const uint32_t e = index_->findPath(lib_.pendingRename);
  if (e == library::Index::kNone) return;
  lib_.pendingRename.clear();
  ctx_.setBrowserVisible(true);
  query_.clear();
  if (search_->text() != query_) search_->setText(query_);
  collections_ = 0;
  filters_ = {};
  source_ = {BrowserSource::Kind::Place, index_->placeOf(e)};
  sidebar_->markDirty();
  for (uint32_t d = index_->entries.dir[e]; d != library::Index::kNone; d = index_->dirs.parent[d]) {
    const auto it = std::lower_bound(openDirs_.begin(), openDirs_.end(), d);
    if (it == openDirs_.end() || *it != d) openDirs_.insert(it, d);
  }
  openFor_ = index_->places[index_->placeOf(e)].root;
  buildTree();
  const int32_t row = rowOf(index_->path(e));
  if (row < 0) return;
  select(row, false);
  if (UiTree* t = tree()) t->layoutNow();
  list_->beginRename(row);
}

void BrowserPanel::setSource(BrowserSource s) {
  if (s == source_) return;
  source_ = s;
  result_.reset();
  searchDirs_.clear();
  selected_ = -1;
  selectedKey_.clear();
  sidebar_->markDirty();
  refresh(false);
  list_->reveal(0);
}

void BrowserPanel::setQuery(std::string text) {
  if (text == query_) return;
  query_ = std::move(text);
  if (search_->text() != query_) search_->setText(query_);
  if (query_.find_first_not_of(' ') == std::string::npos) searchDirs_.clear();
  refresh();
}

void BrowserPanel::setCollectionFilter(uint8_t bits) {
  if (bits == collections_) return;
  collections_ = bits;
  chips_->markDirty();
  result_.reset();
  refresh();
}

void BrowserPanel::setSort(BrowserColumn c, bool descending) {
  if (c == sort_ && descending == descending_) return;
  sort_ = c;
  descending_ = descending;
  refresh();
}

bool BrowserPanel::searching() const noexcept {
  return !query_.empty() || source_.kind != BrowserSource::Kind::Place || collections_ != 0 || filters_.any();
}

// T5.11: Instruments / Audio Effects without a search text or filter: each device with its presets under it (Live).
bool BrowserPanel::deviceTreeMode() const noexcept {
  if (source_.kind != BrowserSource::Kind::Category || !query_.empty() || collections_ != 0 || filters_.any()) return false;
  return source_.index == static_cast<uint32_t>(library::Category::Instruments) ||
         source_.index == static_cast<uint32_t>(library::Category::AudioEffects) ||
         source_.index == static_cast<uint32_t>(library::Category::NoteEffects) ||  // AP.2
         source_.index == static_cast<uint32_t>(library::Category::MetaModules);  // TMM.10
}

void BrowserPanel::setFilters(BrowserFilters f) {
  if (f == filters_) return;
  filters_ = std::move(f);
  filterChips_->invalidateChips();
  result_.reset();
  refresh();
}

void BrowserPanel::setHotSwap(HotSwapTarget t) {
  hotSwap_ = std::move(t);
  hotSwapTuning_ = hotSwap_.kind == HotSwapTarget::Kind::Tuning ? std::make_unique<TuningEdit>(ctx_, hotSwap_.tuning) : nullptr;
  hotSwapLoaded_.clear();
  hotSwapBar_->setVisible(hotSwap_.kind != HotSwapTarget::Kind::None);
  hotSwapBar_->markDirty();
  invalidateLayout();
  if (hotSwap_.kind != HotSwapTarget::Kind::None) ctx_.setBrowserVisible(true);
  selected_ = -1;
  selectedKey_.clear();
  refresh(false);
  list_->reveal(0);
  if (hotSwap_.kind != HotSwapTarget::Kind::None)
    if (UiTree* t2 = tree()) t2->setFocus(list_);
}

int32_t BrowserPanel::rowOf(std::string_view path) const {
  for (size_t i = 0; i < rows_.size(); ++i)  // VP.7: a plugin row's path
    if ((rows_[i].plugin || rows_[i].factory) && rowPath(rows_[i]) == path) return static_cast<int32_t>(i);
  if (!index_) return -1;
  const std::string key = library::foldedPathKey(path);
  for (size_t i = 0; i < rows_.size(); ++i) {
    const BrowserRow& r = rows_[i];
    if (r.plugin || r.factory) continue;
    if (r.device) {
      if (r.id < deviceRows_.size() && catalogItemPath(deviceRows_[r.id].patch) == path) return static_cast<int32_t>(i);
      continue;
    }
    if (library::foldedPathKey(r.dir ? index_->dirPath(r.id) : index_->path(r.id)) == key) return static_cast<int32_t>(i);
  }
  return -1;
}

void applyFilters(const BrowserFilters& f, library::SearchFilter& out) {
  static constexpr double kDur[5][2] = {{0, 0}, {0, 1}, {1, 10}, {10, 60}, {60, 1e300}};
  if (f.duration) {
    out.minSeconds = std::max(1e-9, kDur[f.duration][0]);
    out.maxSeconds = kDur[f.duration][1];
  }
  static constexpr float kBpm[4][2] = {{0, 0}, {1, 99.999f}, {100, 130}, {130.001f, 1e30f}};
  if (f.bpm) {
    out.minBpm = kBpm[f.bpm][0];
    out.maxBpm = kBpm[f.bpm][1];
  }
  switch (f.rate) {
    case 1: out.rates = {44100}; break;
    case 2: out.rates = {48000}; break;
    case 3: out.rates = {88200, 96000}; break;
    case 4: out.rates = {176400, 192000, 352800, 384000}; break;
    default: break;
  }
  out.channels = f.channels;
  out.tags = f.tags;
}

library::SearchQuery BrowserPanel::currentQuery() const {
  library::SearchQuery q;
  q.text = query_;
  q.folders = source_.kind == BrowserSource::Kind::Place;  // SP.4: a place stays its folder tree, narrowed
  q.filter.collections = collections_;
  applyFilters(filters_, q.filter);  // T5.11: the filter chips (SP.3: shared with the sample picker)
  switch (source_.kind) {
    case BrowserSource::Kind::Place: q.filter.places = source_.index < 64 ? (1ull << source_.index) : ~0ull; break;
    case BrowserSource::Kind::Category: q.filter.categories = 1u << source_.index; break;
    case BrowserSource::Kind::Collection: q.filter.collections = static_cast<uint8_t>(collections_ | (1u << source_.index)); break;
    case BrowserSource::Kind::All: break;
  }
  return q;
}

void BrowserPanel::refresh(bool keepSelection) {
  if (!keepSelection) selectedKey_.clear();
  filterChips_->setVisible(!pluginMode());  // VP.13b (L22a): the sample filters mean nothing for plugins
  if (pluginMode()) {  // VP.7: the plugin catalog (and the presets the index has for them)
    buildPluginTree();
    return;
  }
  if (!index_) {
    rows_.clear();
    selected_ = -1;
    list_->rowsChanged();
    list_->markDirty();
    return;
  }
  if (hotSwap_.kind != HotSwapTarget::Kind::None) {
    buildHotSwap();
    return;
  }
  if (!searching()) {
    buildTree();
    return;
  }
  if (deviceTreeMode()) {
    buildDeviceTree();
    return;
  }
  const library::SearchQuery q = currentQuery();
  ++stats_.searches;
  if (searcher_) {
    ticket_ = searcher_->submit(index_, tags_, q);
    return;  // applyResult when it arrives (the rows shown until then are the previous ones)
  }
  auto r = std::make_shared<library::SearchResult>(library::search(index_, tags_, q, result_.get()));
  applyResult(std::move(r));
}

void BrowserPanel::waitForSearch() {
  if (!searcher_ || ticket_ == 0) return;
  if (auto r = searcher_->waitFor(ticket_, std::chrono::seconds(10)); r && r->ticket == ticket_) applyResult(std::move(r));
}

void BrowserPanel::applyResult(std::shared_ptr<const library::SearchResult> r) {
  if (!r || r->index != index_ || pluginMode()) return;  // VP.7: a search sent before the Plugins category was shown
  result_ = std::move(r);
  showResult();
}

void BrowserPanel::showResult() {
  rows_.clear();
  searchOpen_.clear();
  const library::Index& ix = *index_;
  const bool text = result_->query.text.find_first_not_of(' ') != std::string::npos;
  if (result_->query.folders) {  // SP.4: the place's folders that hold a match
    std::unordered_map<uint32_t, uint32_t> rank;
    if (text) {
      searchOpen_ = searchOpenFolders(ix, *result_);
      if (sort_ == BrowserColumn::Relevance) rank = searchRanks(*result_);
    }
    const auto rankOf = [&](uint32_t e) {
      const auto it = rank.find(e);
      return it != rank.end() ? it->second : library::kMaxResults;
    };
    buildPlaceTree(ix, source_.index, [this](uint32_t d) { return folderOpen(d); }, &result_->matches,
                   [&](std::vector<BrowserRow>& v) {
                     if (rank.empty()) sortFiles(v);
                     else std::stable_sort(v.begin(), v.end(), [&](const BrowserRow& a, const BrowserRow& b) { return rankOf(a.id) < rankOf(b.id); });
                   },
                   rows_);
  } else {
    if (text) {  // best matches first (the top kMaxResults)
      rows_.reserve(result_->hits.size());
      for (const library::SearchHit& h : result_->hits) rows_.push_back({h.entry, 0, false});
    } else {  // All, a category or a collection without text: every match, in path order
      rows_.reserve(result_->matches.size());
      for (uint32_t e : result_->matches) rows_.push_back({e, 0, false});
    }
    sortRows();
    if (text) {  // PS.1: the built-in presets the text finds, before the files
      const std::vector<BrowserRow> own = matchingFactoryPresets();
      rows_.insert(rows_.begin(), own.begin(), own.end());
    }
  }
  ++stats_.rebuilds;
  // Keep the selection on the same file (or folder).
  selected_ = -1;
  if (!selectedKey_.empty()) {
    const uint32_t e = ix.findPath(selectedKey_);
    for (size_t i = 0; i < rows_.size(); ++i)
      if (rows_[i].factory ? rowPath(rows_[i]) == selectedKey_
          : rows_[i].dir   ? e == library::Index::kNone && ix.dirPath(rows_[i].id) == selectedKey_
                           : rows_[i].id == e) {
        selected_ = static_cast<int32_t>(i);
        break;
      }
  }
  list_->rowsChanged();
  list_->markDirty();
}

// PS.1: every word of the text in the preset's or its module's name (they are few: no index). A category of devices shows its
// modules' (instruments apart from the rest), All every one; the other categories, the filters and the collections none.
std::vector<BrowserRow> BrowserPanel::matchingFactoryPresets() const {
  std::vector<BrowserRow> out;
  if (filters_.any()) return out;
  using library::Category;
  const auto is = [&](Category c) { return source_.kind == BrowserSource::Kind::Category && source_.index == static_cast<uint32_t>(c); };
  const bool all = source_.kind == BrowserSource::Kind::All, instruments = is(Category::Instruments);
  if (!all && !instruments && !is(Category::AudioEffects) && !is(Category::MetaModules)) return out;
  std::vector<std::string> words;
  bool in = false;
  for (const char c : query_) {
    if (c == ' ') {
      in = false;
      continue;
    }
    if (!in) words.emplace_back();
    in = true;
    words.back() += library::foldChar(c);
  }
  const std::vector<doc::FactoryPreset>& presets = doc::factoryPresets();
  for (uint32_t i = 0; i < presets.size(); ++i) {
    const doc::ModuleInfo* m = doc::findModule(presets[i].module);
    if (m == nullptr || (!all && m->instrument != instruments)) continue;
    std::string text;
    for (const char c : presets[i].name + " " + std::string(m->name)) text += library::foldChar(c);
    if (std::all_of(words.begin(), words.end(), [&](const std::string& w) { return text.find(w) != std::string::npos; }))
      out.push_back({i, 0, false, false, false, true});
  }
  return out;
}

void BrowserPanel::sortRows() { sortFiles(rows_); }

void BrowserPanel::sortFiles(std::vector<BrowserRow>& v) const {
  if (sort_ == BrowserColumn::Relevance || !index_ || v.size() < 2) return;
  const library::Index& ix = *index_;
  const BrowserColumn col = sort_;
  auto key = [&](const BrowserRow& a, const BrowserRow& b) -> bool {
    switch (col) {
      case BrowserColumn::Name: return library::compareFolded(ix.name(a.id), ix.name(b.id)) < 0;
      case BrowserColumn::Type: {
        const int c = library::compareFolded(extensionOf(ix.name(a.id)), extensionOf(ix.name(b.id)));
        return c != 0 ? c < 0 : library::compareFolded(ix.name(a.id), ix.name(b.id)) < 0;
      }
      case BrowserColumn::Duration: return ix.seconds(a.id) < ix.seconds(b.id);
      case BrowserColumn::Bpm: return ix.entries.bpm[a.id] < ix.entries.bpm[b.id];
      case BrowserColumn::Rate: return ix.entries.rate[a.id] < ix.entries.rate[b.id];
      case BrowserColumn::Relevance: break;
    }
    return false;
  };
  if (descending_) std::stable_sort(v.begin(), v.end(), [&](const BrowserRow& a, const BrowserRow& b) { return key(b, a); });
  else std::stable_sort(v.begin(), v.end(), key);
}

std::vector<uint8_t> foldersHolding(const library::Index& ix, const std::vector<uint32_t>& keep) {
  std::vector<uint8_t> holds(ix.dirCount(), 0);
  for (const uint32_t e : keep)  // up to the first folder already known to hold one
    for (uint32_t d = ix.entries.dir[e]; d != library::Index::kNone && !holds[d]; d = ix.dirs.parent[d]) holds[d] = 1;
  return holds;
}

std::vector<uint8_t> searchOpenFolders(const library::Index& ix, const library::SearchResult& r) {
  std::vector<uint8_t> open(ix.dirCount(), 0);
  if (r.named.size() != open.size()) return open;
  const std::vector<uint8_t> holds = foldersHolding(ix, r.matches);
  std::vector<uint8_t> inside(ix.dirCount(), 0);  // a folder found by its name, or below one (parents first)
  for (uint32_t d = 0; d < ix.dirCount(); ++d) {
    const uint32_t up = ix.dirs.parent[d];
    inside[d] = r.named[d] || (up != library::Index::kNone && inside[up]);
    // Found by its name, and in no other such folder: what is above it opens.
    if (r.named[d] && holds[d] && !inside[up])
      for (uint32_t p = up; p != library::Index::kNone && !open[p]; p = ix.dirs.parent[p]) open[p] = 1;
  }
  if (r.matches.size() == 1)  // one match: right there
    for (uint32_t p = ix.entries.dir[r.matches[0]]; p != library::Index::kNone; p = ix.dirs.parent[p]) open[p] = 1;
  return open;
}

std::unordered_map<uint32_t, uint32_t> searchRanks(const library::SearchResult& r) {
  std::unordered_map<uint32_t, uint32_t> rank;
  rank.reserve(r.hits.size());
  for (const library::SearchHit& h : r.hits) rank.emplace(h.entry, static_cast<uint32_t>(rank.size()));
  return rank;
}

void buildPlaceTree(const library::Index& ix, uint32_t place, const std::function<bool(uint32_t)>& open,
                    const std::vector<uint32_t>* keep, const std::function<void(std::vector<BrowserRow>&)>& sortFiles,
                    std::vector<BrowserRow>& out) {
  out.clear();
  // Children of every directory of the place (dirs are depth-first, each one's children in name order).
  uint32_t root = library::Index::kNone;
  std::vector<std::vector<uint32_t>> kids(ix.dirCount());
  for (uint32_t d = 0; d < ix.dirCount(); ++d) {
    if (ix.dirs.place[d] != place) continue;
    if (ix.dirs.parent[d] == library::Index::kNone) {
      if (root == library::Index::kNone) root = d;
    } else {
      kids[ix.dirs.parent[d]].push_back(d);
    }
  }
  if (root == library::Index::kNone) return;
  const std::vector<uint8_t> holds = keep ? foldersHolding(ix, *keep) : std::vector<uint8_t>();
  std::vector<BrowserRow> files;
  auto emit = [&](auto&& self, uint32_t d, uint16_t depth) -> void {
    for (uint32_t c : kids[d]) {
      if (keep && !holds[c]) continue;
      out.push_back({c, depth, true});
      if (open(c)) self(self, c, static_cast<uint16_t>(depth + 1));
    }
    const uint32_t f0 = ix.dirs.firstEntry[d], n = ix.dirs.entryCount[d];
    files.clear();
    if (keep) {
      for (auto it = std::lower_bound(keep->begin(), keep->end(), f0); it != keep->end() && *it < f0 + n; ++it)
        files.push_back({*it, depth, false});
    } else {
      for (uint32_t e = f0; e < f0 + n; ++e) files.push_back({e, depth, false});
    }
    if (sortFiles) sortFiles(files);  // folders first (by name), then the folder's files in the chosen order
    out.insert(out.end(), files.begin(), files.end());
  };
  emit(emit, root, 0);
}

void BrowserPanel::buildTree() {
  rows_.clear();
  searchOpen_.clear();
  const library::Index& ix = *index_;
  const uint32_t place = source_.index;
  const std::string placeRoot = place < ix.places.size() ? ix.places[place].root : std::string();
  if (openFor_ != placeRoot) {
    openDirs_.clear();
    openFor_ = placeRoot;
  }
  buildPlaceTree(ix, place, [this](uint32_t d) { return folderOpen(d); }, nullptr,
                 [this](std::vector<BrowserRow>& v) { sortFiles(v); }, rows_);
  ++stats_.rebuilds;
  selected_ = -1;
  if (!selectedKey_.empty())
    for (size_t i = 0; i < rows_.size(); ++i) {
      const BrowserRow& r = rows_[i];
      if ((r.dir ? ix.dirPath(r.id) : ix.path(r.id)) == selectedKey_) {
        selected_ = static_cast<int32_t>(i);
        break;
      }
    }
  list_->rowsChanged();
  list_->markDirty();
}

// Keeps the selection on the same item after a rebuild (selectedKey_).
static int32_t findKey(const library::Index& ix, std::span<const BrowserRow> rows, const std::vector<BrowserDeviceRow>& devs,
                       const std::string& key) {
  if (key.empty()) return -1;
  for (size_t i = 0; i < rows.size(); ++i) {
    const BrowserRow& r = rows[i];
    const std::string p = r.factory ? factoryPresetPath(doc::factoryPresets()[r.id])
                          : r.device ? catalogItemPath(devs[r.id].patch) : r.dir ? ix.dirPath(r.id) : ix.path(r.id);
    if (p == key) return static_cast<int32_t>(i);
  }
  return -1;
}

void BrowserPanel::buildDeviceTree() {
  rows_.clear();
  deviceRows_.clear();
  const library::Index& ix = *index_;
  const bool instruments = source_.index == static_cast<uint32_t>(library::Category::Instruments);
  const doc::DeviceKind kind = instruments ? doc::DeviceKind::Instrument : doc::DeviceKind::AudioEffect;
  const bool metaModules = source_.index == static_cast<uint32_t>(library::Category::MetaModules);
  const bool noteEffects = source_.index == static_cast<uint32_t>(library::Category::NoteEffects);  // AP.2
  // GU.11: every item is a built-in module (a group preset) or a native engine. Instruments: the instrument modules;
  // Audio Effects: the effect modules that were stock devices (Utility, Saturator, LFO); Meta Modules: the native
  // engines and the other modules (the Phase Accumulator, the VCA, the engines' groups, the analysers).
  auto stockEffect = [](const doc::ModuleInfo& m) {
    return m.kind == doc::ModuleKind::Utility || m.kind == doc::ModuleKind::Saturator || m.kind == doc::ModuleKind::Lfo;
  };
  const bool drumMachine = !ctx_.shelved().drumMachine;  // (pq/views/shelved.h)
  if (noteEffects) {  // AP.2: the note devices (note_devices.h: onto a MIDI track's notes link)
    for (const doc::NoteDeviceType& t : drumMachine ? doc::allNoteDeviceTypes() : doc::noteDeviceTypes())
      deviceRows_.push_back({t.name, doc::noteDevicePatch(t.id), doc::DeviceKind::AudioEffect});
  } else if (metaModules) {  // TMM.10: the meta modules (a chain meta device: the kind follows where it lands)
    for (const meta::Type* t : metaModuleTypes(true))
      deviceRows_.push_back({std::string(t->name), std::string(doc::kMetaDevicePrefix) + std::string(t->id),
                             doc::DeviceKind::Instrument});
    for (const doc::ModuleInfo& m : doc::moduleInfos())  // GU.4: the modules (group presets) beside them
      if (!m.instrument && !stockEffect(m))
        deviceRows_.push_back({std::string(m.name), std::string(doc::kModuleItemPrefix) + std::string(m.key), doc::DeviceKind::AudioEffect});
  } else {
    for (const doc::ModuleInfo& m : doc::moduleInfos())
      if (instruments ? m.instrument : (!m.instrument && stockEffect(m)))
        deviceRows_.push_back({std::string(m.name), std::string(doc::kModuleItemPrefix) + std::string(m.key), kind});
    if (drumMachine && instruments)  // (an instrument: beside the others of the table)
      for (const doc::ModuleInfo& m : doc::shelvedModuleInfos())
        deviceRows_.push_back({std::string(m.name), std::string(doc::kModuleItemPrefix) + std::string(m.key), kind});
  }
  if (!metaModules && !noteEffects)
    deviceRows_.push_back({instruments ? "Instrument Rack" : "Audio Effect Rack",
                           std::string(instruments ? doc::kInstrumentRack : doc::kAudioEffectRack), kind});
  // Presets by the patch they are for; presets of unknown devices after the devices.
  std::vector<std::vector<BrowserRow>> presets(deviceRows_.size());
  std::vector<BrowserRow> rest;
  const auto cat = static_cast<library::Category>(source_.index);
  for (uint32_t e = 0; e < ix.entryCount(); ++e) {
    const library::ItemKind k = ix.kind(e);
    if (k == library::ItemKind::Preset) {
      const std::string patch = lib_.presetPatch(ix.path(e));
      bool placed = false;
      for (size_t d = 0; d < deviceRows_.size() && !placed; ++d)
        if (!patch.empty() && deviceRows_[d].patch == patch) {
          presets[d].push_back({e, 1, false, false});
          placed = true;
        }
      if (!placed && ix.category(e) == cat) rest.push_back({e, 0, false, false});
    }
  }
  for (size_t d = 0; d < deviceRows_.size(); ++d) {
    const BrowserRow dr{static_cast<uint32_t>(d), 0, false, true};
    rows_.push_back(dr);
    if (!rowOpen(dr)) continue;
    std::sort(presets[d].begin(), presets[d].end(),
              [&](const BrowserRow& a, const BrowserRow& b) { return library::compareFolded(ix.name(a.id), ix.name(b.id)) < 0; });
    if (const std::string& patch = deviceRows_[d].patch; patch.starts_with(doc::kModuleItemPrefix)) {  // PS.1: the built-in ones first
      const std::vector<doc::FactoryPreset>& own = doc::factoryPresets();
      for (uint32_t i = 0; i < own.size(); ++i)
        if (std::string_view(patch).substr(doc::kModuleItemPrefix.size()) == own[i].module) rows_.push_back({i, 1, false, false, false, true});
    }
    rows_.insert(rows_.end(), presets[d].begin(), presets[d].end());
  }
  sortFiles(rest);
  rows_.insert(rows_.end(), rest.begin(), rest.end());
  ++stats_.rebuilds;
  selected_ = findKey(ix, rows_, deviceRows_, selectedKey_);
  list_->rowsChanged();
  list_->markDirty();
}

// ---- VP.7: the Plugins category ------------------------------------------------------------------------------------------

bool BrowserPanel::pluginMode() const noexcept {
  return hotSwap_.kind == HotSwapTarget::Kind::None && source_.kind == BrowserSource::Kind::Category &&
         source_.index == static_cast<uint32_t>(library::Category::Plugins);
}

namespace {
constexpr std::string_view kFailedSection = "plugins:failed";
}  // namespace

bool BrowserPanel::pluginsStale() const {
  if (ctx_.pluginCatalogGeneration() != pluginsGen_) return true;
  PluginScanPort* scan = ctx_.pluginScanPort();
  return (scan ? scan->revision() : 0) != pluginScanRev_;
}

void BrowserPanel::syncPlugins() {
  if (ctx_.pluginCatalogGeneration() != pluginsGen_) {
    pluginsGen_ = ctx_.pluginCatalogGeneration();
    plugins_ = library::buildPluginList(ctx_.pluginCatalog());
  }
  PluginScanPort* scan = ctx_.pluginScanPort();
  if (const uint64_t rev = scan ? scan->revision() : 0; rev != pluginScanRev_) {
    pluginScanRev_ = rev;
    pluginFailed_ = scan ? scan->state().failed : std::vector<PluginScanFile>{};  // (PB.1: Skipped builds are not in it)
  }
}

std::string BrowserPanel::pluginItemPath(const library::PluginItem& it, int32_t ref) const {
  const int32_t r = ref >= 0 ? ref : it.preferred;
  if (r < 0 || static_cast<size_t>(r) >= plugins_.refs.size()) return {};
  const doc::PluginRef& pr = plugins_.refs[static_cast<size_t>(r)];
  return catalogItemPath(doc::pluginDevicePatch(pr.format, pr.uid));
}

std::array<BrowserPluginTag, BrowserPanel::kPluginTagColumns> BrowserPanel::pluginTags(const BrowserRow& r) const {
  std::array<BrowserPluginTag, kPluginTagColumns> out{BrowserPluginTag{"VST3"}, BrowserPluginTag{"CLAP"}};
  if (!r.plugin || r.id >= pluginRows_.size() || pluginRows_[r.id].item < 0) return out;
  const library::PluginItem& it = plugins_.items[static_cast<size_t>(pluginRows_[r.id].item)];
  out[0].ref = it.vst3;
  out[1].ref = it.clap;
  for (BrowserPluginTag& t : out) t.isDefault = t.ref >= 0 && t.ref == it.preferred;
  return out;
}

// Instruments / Effects → vendors → plugins (→ their presets in the index); with a search text, the matching plugins.
void BrowserPanel::buildPluginTree() {
  syncPlugins();
  rows_.clear();
  deviceRows_.clear();
  pluginRows_.clear();
  auto addRow = [&](BrowserPluginRow pr, uint16_t depth) {
    rows_.push_back({static_cast<uint32_t>(pluginRows_.size()), depth, false, false, true});
    pluginRows_.push_back(std::move(pr));
    return rows_.back();
  };
  if (!query_.empty()) {
    for (const uint32_t i : library::searchPlugins(plugins_, query_)) {
      const library::PluginItem& it = plugins_.items[i];
      (void)addRow({BrowserPluginRow::Kind::Plugin, it.name, static_cast<int32_t>(i), pluginItemPath(it), false, false, {}}, 0);
    }
  } else {
    // The presets of the plugins (the index's Plugins presets, by the patch they are for).
    std::vector<std::pair<std::string, uint32_t>> presets;  // (patch, entry)
    if (index_)
      for (uint32_t e = 0; e < index_->entryCount(); ++e)
        if (index_->kind(e) == library::ItemKind::Preset && index_->category(e) == library::Category::Plugins)
          if (std::string patch = lib_.presetPatch(index_->path(e)); !patch.empty()) presets.emplace_back(std::move(patch), e);
    std::sort(presets.begin(), presets.end(), [&](const auto& a, const auto& b) {
      return a.first != b.first ? a.first < b.first : library::compareFolded(index_->name(a.second), index_->name(b.second)) < 0;
    });
    auto presetsOf = [&](const library::PluginItem& it) {
      std::vector<uint32_t> out;
      for (const int32_t ref : {it.vst3, it.clap}) {
        if (ref < 0) continue;
        const doc::PluginRef& pr = plugins_.refs[static_cast<size_t>(ref)];
        const std::string patch = doc::pluginDevicePatch(pr.format, pr.uid);
        auto lo = std::lower_bound(presets.begin(), presets.end(), patch, [](const auto& p, const std::string& k) { return p.first < k; });
        for (; lo != presets.end() && lo->first == patch; ++lo) out.push_back(lo->second);
      }
      return out;
    };
    for (const bool inst : {true, false}) {
      const std::string sectionKey = inst ? "plugins:i" : "plugins:e";
      bool any = false;
      for (const library::PluginItem& it : plugins_.items) any = any || it.instrument == inst;
      if (!any) continue;
      const BrowserRow section = addRow({BrowserPluginRow::Kind::Section, inst ? "Instruments" : "Effects", -1, sectionKey, true, true, {}}, 0);
      const bool sectionOpen = rowOpen(section);
      std::string vendor;
      bool vendorOpen = false, first = true;
      for (size_t i = 0; i < plugins_.items.size(); ++i) {
        const library::PluginItem& it = plugins_.items[i];
        if (it.instrument != inst || !sectionOpen) continue;
        std::string v = it.vendor.empty() ? std::string(library::kUnknownVendor) : it.vendor;
        std::string folded = v;
        for (char& c : folded) c = library::foldChar(c);
        if (first || folded != vendor) {
          first = false;
          vendor = folded;
          vendorOpen = rowOpen(addRow({BrowserPluginRow::Kind::Vendor, std::move(v), -1, sectionKey + "/" + folded, true, true, {}}, 1));
        }
        if (!vendorOpen) continue;
        const std::vector<uint32_t> own = presetsOf(it);
        const BrowserRow pr = addRow({BrowserPluginRow::Kind::Plugin, it.name, static_cast<int32_t>(i), pluginItemPath(it), !own.empty(), false, {}}, 2);
        if (rowOpen(pr))
          for (const uint32_t e : own) rows_.push_back({e, 3, false, false, false});
      }
    }
    // PB.2: the files the scan could not load, closed at the bottom (the reason on hover).
    if (!pluginFailed_.empty()) {
      const BrowserRow section = addRow({BrowserPluginRow::Kind::Section, "Couldn't load (" + std::to_string(pluginFailed_.size()) + ")",
                                         -1, std::string(kFailedSection), true, false, {}}, 0);
      if (rowOpen(section))
        for (const PluginScanFile& f : pluginFailed_) {
          const size_t slash = f.path.find_last_of("\\/");
          std::string why = f.timedOut ? "timed out" : f.reason.empty() ? std::string("failed to load") : f.reason;
          (void)addRow({BrowserPluginRow::Kind::Failed, slash == std::string::npos ? f.path : f.path.substr(slash + 1), -1,
                        "failed:" + f.path, false, false, "Couldn't load: " + why + "\n" + f.path}, 1);
        }
    }
  }
  ++stats_.rebuilds;
  selected_ = findRow(selectedKey_);
  list_->rowsChanged();
  list_->markDirty();
}

bool BrowserPanel::loadPlugin(int32_t row, int32_t ref) {
  if (row < 0 || static_cast<size_t>(row) >= rows_.size() || !rows_[static_cast<size_t>(row)].plugin) return false;
  const BrowserPluginRow& pr = pluginRows_[rows_[static_cast<size_t>(row)].id];
  if (pr.item < 0) return false;
  const library::PluginItem& it = plugins_.items[static_cast<size_t>(pr.item)];
  const std::string name = pr.label;
  const doc::TrackId track = ctx_.selectedTrack();
  if (!track.valid()) {
    ctx_.setStatus("Select a track to load " + name + " into");
    return false;
  }
  auto d = loadDeviceItem(ctx_, pluginItemPath(it, ref), DeviceSlot{track, doc::kAppend});
  ctx_.setStatus(d ? name + " loaded" : "Could not load " + name + ": " + d.error().message);
  return d.ok();
}

void BrowserPanel::openPluginMenu(int32_t row, Vec2 at) {
  const BrowserPluginRow& pr = pluginRows_[rows_[static_cast<size_t>(row)].id];
  if (pr.item < 0) return;
  const library::PluginItem& it = plugins_.items[static_cast<size_t>(pr.item)];
  std::vector<MenuItem> items;
  for (const int32_t ref : {it.clap, it.vst3}) {
    if (ref < 0) continue;
    const bool clap = ref == it.clap;
    MenuItem mi = MenuItem::item(clap ? "Add as CLAP" : "Add as VST3", [this, row, ref] { (void)loadPlugin(row, ref); });
    mi.checked = ref == it.preferred;  // the default (double-click, drag)
    items.push_back(std::move(mi));
  }
  (void)ui::openContextMenu(*list_, at, std::move(items));
}

void BrowserPanel::buildHotSwap() {
  rows_.clear();
  deviceRows_.clear();
  const library::Index& ix = *index_;
  const std::vector<doc::FactoryPreset>& own = doc::factoryPresets();
  size_t builtIn = 0;  // PS.1: the built-in presets first, in their table's order
  if (hotSwap_.kind == HotSwapTarget::Kind::Device && hotSwap_.patch.starts_with(doc::kModuleItemPrefix))
    for (uint32_t i = 0; i < own.size(); ++i)
      if (std::string_view(hotSwap_.patch).substr(doc::kModuleItemPrefix.size()) == own[i].module)
        rows_.push_back({i, 0, false, false, false, true});
  for (uint32_t e = 0; e < ix.entryCount(); ++e) {
    const library::ItemKind k = ix.kind(e);
    if (hotSwap_.kind == HotSwapTarget::Kind::Tuning) {
      if (k == library::ItemKind::Tuning) rows_.push_back({e, 0, false, false});
      continue;
    }
    if (k == library::ItemKind::Preset && lib_.presetPatch(ix.path(e)) == hotSwap_.patch) rows_.push_back({e, 0, false, false});
  }
  if (!query_.empty()) {  // the search text narrows the list (fuzzy, as the search scores names)
    std::string folded;
    for (char c : query_)
      if (c != ' ') folded += library::foldChar(c);
    std::vector<int32_t> scratch;
    if (!folded.empty())
      std::erase_if(rows_, [&](const BrowserRow& r) { return library::fuzzyScore(folded, r.factory ? std::string_view(own[r.id].name) : ix.stem(r.id), scratch) == library::kNoMatch; });
  }
  while (builtIn < rows_.size() && rows_[builtIn].factory) ++builtIn;
  std::stable_sort(rows_.begin() + static_cast<std::ptrdiff_t>(builtIn), rows_.end(),
                   [&](const BrowserRow& a, const BrowserRow& b) { return library::compareFolded(ix.name(a.id), ix.name(b.id)) < 0; });
  ++stats_.rebuilds;
  selected_ = findKey(ix, rows_, deviceRows_, selectedKey_);
  list_->rowsChanged();
  list_->markDirty();
}

bool BrowserPanel::rowFoldable(const BrowserRow& r) const noexcept {
  if (r.plugin) return r.id < pluginRows_.size() && pluginRows_[r.id].foldable;
  return r.dir || r.device;
}

bool BrowserPanel::rowOpen(const BrowserRow& r) const noexcept {
  if (r.plugin) {  // VP.7: sections and vendors open, plugins (their presets) closed, unless folded the other way
    if (r.id >= pluginRows_.size() || !pluginRows_[r.id].foldable) return false;
    const BrowserPluginRow& pr = pluginRows_[r.id];
    const bool flipped = std::find(pluginFolds_.begin(), pluginFolds_.end(), pr.key) != pluginFolds_.end();
    return pr.startsOpen != flipped;
  }
  if (r.device)
    return r.id < deviceRows_.size() &&
           std::find(openDevices_.begin(), openDevices_.end(), deviceRows_[r.id].patch) != openDevices_.end();
  return r.dir && folderOpen(r.id);
}

void BrowserPanel::setRowOpen(const BrowserRow& r, bool open) {
  if (r.dir) {
    setFolderOpen(r.id, open);
    return;
  }
  if (r.plugin) {  // VP.7
    if (!rowFoldable(r) || rowOpen(r) == open) return;
    const std::string key = pluginRows_[r.id].key;
    if (const auto it = std::find(pluginFolds_.begin(), pluginFolds_.end(), key); it != pluginFolds_.end()) pluginFolds_.erase(it);
    else pluginFolds_.push_back(key);
    if (pluginMode()) buildPluginTree();
    return;
  }
  if (!r.device || r.id >= deviceRows_.size() || rowOpen(r) == open) return;
  const std::string patch = deviceRows_[r.id].patch;
  if (open) openDevices_.push_back(patch);
  else std::erase(openDevices_, patch);
  if (deviceTreeMode()) buildDeviceTree();
}

bool BrowserPanel::folderOpen(uint32_t dir) const noexcept {
  if (searchOpen_.empty()) return std::binary_search(openDirs_.begin(), openDirs_.end(), dir);
  if (const auto it = searchDirs_.find(dir); it != searchDirs_.end()) return it->second;
  return dir < searchOpen_.size() && searchOpen_[dir] != 0;
}

void BrowserPanel::setFolderOpen(uint32_t dir, bool open) {
  if (folderOpen(dir) == open) return;
  if (!searchOpen_.empty()) {
    searchDirs_[dir] = open;  // SP.4: for this search only
  } else if (open) {
    openDirs_.insert(std::lower_bound(openDirs_.begin(), openDirs_.end(), dir), dir);
  } else {
    std::erase(openDirs_, dir);
  }
  if (!searching()) buildTree();
  else if (result_ && result_->query.folders && result_->index == index_) showResult();
}

std::string BrowserPanel::selectedPath() const {
  if (selected_ < 0 || static_cast<size_t>(selected_) >= rows_.size()) return {};
  return rowPath(rows_[static_cast<size_t>(selected_)]);
}

std::string BrowserPanel::rowPath(const BrowserRow& r) const {
  if (r.plugin) return r.id < pluginRows_.size() ? pluginRows_[r.id].key : std::string();  // VP.7
  if (r.device) return r.id < deviceRows_.size() ? catalogItemPath(deviceRows_[r.id].patch) : std::string();
  if (r.factory) return factoryPresetPath(doc::factoryPresets()[r.id]);
  if (!index_) return {};
  return r.dir ? index_->dirPath(r.id) : index_->path(r.id);
}

int32_t BrowserPanel::findRow(const std::string& key) const {
  if (key.empty()) return -1;
  for (size_t i = 0; i < rows_.size(); ++i)
    if (rowPath(rows_[i]) == key) return static_cast<int32_t>(i);
  return -1;
}

void BrowserPanel::select(int32_t row, bool preview) {
  if (rows_.empty()) row = -1;
  else row = std::clamp(row, -1, static_cast<int32_t>(rows_.size()) - 1);
  if (row == selected_) return;
  selected_ = row;
  selectedKey_ = selectedPath();
  list_->markDirty();
  if (row >= 0) list_->reveal(row);
  selectionChanged(preview);
  if (row >= 0 && hotSwap_.kind != HotSwapTarget::Kind::None) loadInPlace();  // T5.11: hot-swap loads on selection
}

// T5.11: the selected item replaces the hot-swap target's preset / tuning (one undo step).
void BrowserPanel::loadInPlace() {
  const std::string path = selectedPath();
  if (path.empty() || selected_ < 0) return;
  hotSwapLoaded_ = path;
  const BrowserRow row = rows_[static_cast<size_t>(selected_)];
  const std::string name = row.factory ? doc::factoryPresets()[row.id].name : std::string(index_->stem(row.id));
  if (hotSwap_.kind == HotSwapTarget::Kind::Device) {
    std::string also;
    if (Status s = hotSwapDevice(ctx_, hotSwap_.device, path, &also); !s) return ctx_.setStatus("Hot-Swap: " + s.error().message);
    const std::string done = "Hot-Swap: " + hotSwap_.label + " \xE2\x86\x90 " + name;
    if (also.empty()) return ctx_.setStatus(done);
    ctx_.setStatus(done + ". " + also, {"Undo", [c = &ctx_, at = ctx_.store().current()] {
                                         if (c->store().current() == at) (void)c->undoEdit();  // (that step, not one that came after it)
                                         else c->setStatus("Something else was done since: undo it first.");
                                       }});
    return;
  }
  auto r = loadTuningItem(ctx_, path, &hotSwap_.tuning, hotSwapTuning_.get());
  ctx_.setStatus(r ? "Hot-Swap: " + *r : "Hot-Swap: " + r.error().message);
}

void BrowserPanel::selectionChanged(bool preview) {
  PreviewPort* port = lib_.preview();
  overviews_.clear();
  if (selected_ < 0 || !index_) {
    strip_->markDirty();
    return;
  }
  const BrowserRow& r = rows_[static_cast<size_t>(selected_)];
  if (r.dir || r.virtualRow() || !isSample(*index_, r.id)) {
    if (port && previewOn() && port->playing()) port->stop();
    strip_->markDirty();
    return;
  }
  const std::string path = index_->path(r.id);
  if (port) port->select(path);  // the head loads now
  requestOverview();
  if (preview && previewOn()) startPreview(0.0);
  strip_->markDirty();
}

void BrowserPanel::requestOverview() {
  overviews_.request(ctx_, selectedPath(), [this] { strip_->markDirty(); });  // SP.2: the loader the picker shares
}

double BrowserPanel::previewLength() const noexcept {
  if (selected_ < 0 || !index_) return 0.0;
  const BrowserRow& r = rows_[static_cast<size_t>(selected_)];
  return r.dir || r.virtualRow() ? 0.0 : index_->seconds(r.id);
}

void BrowserPanel::startPreview(double from) {
  PreviewPort* port = lib_.preview();
  if (!port || selected_ < 0 || !index_) return;
  const BrowserRow& r = rows_[static_cast<size_t>(selected_)];
  if (r.dir || r.virtualRow() || !isSample(*index_, r.id)) return;
  (void)lib_.playPreview(*index_, r.id, from);  // SP.1: one audition path (the sample picker's too)
  if (!pollTimer_) pollTimer_ = requestTimer(kPollSeconds);
  strip_->markDirty();
}

void BrowserPanel::stopPreview() {
  if (PreviewPort* port = lib_.preview()) port->stop();
  strip_->markDirty();
}

bool BrowserPanel::previewPlaying() {
  PreviewPort* port = lib_.preview();
  return port && port->playing();
}

double BrowserPanel::previewPosition() {
  PreviewPort* port = lib_.preview();
  return port ? port->position() : -1.0;
}

void BrowserPanel::scrubTo(double seconds) {
  PreviewPort* port = lib_.preview();
  if (!port) return;
  if (!port->scrub(seconds)) startPreview(seconds);
  strip_->markDirty();
}

void BrowserPanel::onTimer(uint32_t id) {
  if (id != 0 && id == indexTimer_) {
    indexTimer_ = 0;
    updateIndexing();
    return;
  }
  if (id != pollTimer_) return;
  pollTimer_ = 0;
  strip_->markDirty();  // the playhead
  if (previewPlaying()) pollTimer_ = requestTimer(kPollSeconds);
}

void BrowserPanel::setPreviewOn(bool on) {
  if (on == previewOn()) return;
  lib_.setPreviewOn(on);
  if (!on) stopPreview();
  strip_->sync();
}

void BrowserPanel::setSync(bool on) {
  if (on == sync()) return;
  lib_.setPreviewSync(on);
  strip_->sync();
  if (previewPlaying()) startPreview(std::max(0.0, previewPosition()));
}

void BrowserPanel::focusSearch() {
  ctx_.setBrowserVisible(true);
  if (UiTree* t = tree()) {
    t->layoutNow();
    t->setFocus(search_, true);
  }
  search_->buffer().selectAll();
  search_->markDirty();
}

DragPayload BrowserPanel::selectionPayload() const {
  DragPayload p;
  p.kind = DragKind::BrowserItems;
  if (selected_ < 0) return p;
  const BrowserRow& r = rows_[static_cast<size_t>(selected_)];
  if (r.plugin) {  // VP.7: a plugin (its default format) onto a device chain or a track
    if (r.id < pluginRows_.size() && pluginRows_[r.id].kind == BrowserPluginRow::Kind::Plugin) {
      p.paths.push_back(pluginRows_[r.id].key);
      p.ids.push_back(r.id);
      p.label = pluginRows_[r.id].label;
    }
    return p;
  }
  if (!index_) return p;
  if (r.device) {  // T5.11: a catalog device (drag it onto a device chain)
    p.paths.push_back(selectedPath());
    p.ids.push_back(r.id);
    p.label = deviceRows_[r.id].name;
    return p;
  }
  if (r.factory) {
    p.paths.push_back(selectedPath());
    p.ids.push_back(r.id);
    p.label = doc::factoryPresets()[r.id].name;
    return p;
  }
  p.paths.push_back(r.dir ? index_->dirPath(r.id) : index_->path(r.id));
  p.ids.push_back(r.id);
  p.label = std::string(r.dir ? index_->dirName(r.id) : index_->name(r.id));
  return p;
}

std::string BrowserPanel::cellText(const BrowserRow& r, BrowserColumn c) const {
  if (r.plugin) return c == BrowserColumn::Name && r.id < pluginRows_.size() ? pluginRows_[r.id].label : std::string();
  if (!index_) return {};
  const library::Index& ix = *index_;
  if (r.device) {
    if (r.id >= deviceRows_.size()) return {};
    const BrowserDeviceRow& d = deviceRows_[r.id];
    if (c == BrowserColumn::Name) return d.name;
    if (c == BrowserColumn::Type) return d.patch == doc::kAudioEffectRack || d.patch == doc::kInstrumentRack ? "rack" : "device";
    return {};
  }
  if (r.factory) {  // PS.1: named without an extension: it is no file (loose in a search: with its module's name)
    const doc::FactoryPreset& f = doc::factoryPresets()[r.id];
    if (c == BrowserColumn::Type) return "built-in";
    if (c != BrowserColumn::Name) return {};
    const doc::ModuleInfo* m = r.depth == 0 && hotSwap_.kind == HotSwapTarget::Kind::None ? doc::findModule(f.module) : nullptr;
    return m != nullptr ? f.name + " (" + std::string(m->name) + ")" : f.name;
  }
  if (r.dir) return c == BrowserColumn::Name ? std::string(ix.dirName(r.id)) : std::string();
  char buf[32];
  switch (c) {
    case BrowserColumn::Name: return std::string(ix.name(r.id));
    case BrowserColumn::Type: return isSample(ix, r.id) ? extensionOf(ix.name(r.id)) : std::string(library::itemKindName(ix.kind(r.id)));
    case BrowserColumn::Duration: {
      const double s = ix.seconds(r.id);
      if (s <= 0) return {};
      if (s < 60.0) std::snprintf(buf, sizeof buf, "%.2f s", s);
      else std::snprintf(buf, sizeof buf, "%d:%02d", static_cast<int>(s / 60.0), static_cast<int>(std::fmod(s, 60.0)));
      return buf;
    }
    case BrowserColumn::Bpm: {
      const float b = ix.entries.bpm[r.id];
      if (b <= 0) return {};
      if (std::fabs(b - std::round(b)) < 0.05f) std::snprintf(buf, sizeof buf, "%d", static_cast<int>(std::lround(b)));
      else std::snprintf(buf, sizeof buf, "%.1f", static_cast<double>(b));
      return buf;
    }
    case BrowserColumn::Rate: {
      const uint32_t hz = ix.entries.rate[r.id];
      if (hz == 0) return {};
      if (hz % 1000 == 0) std::snprintf(buf, sizeof buf, "%uk", hz / 1000);
      else std::snprintf(buf, sizeof buf, "%.1fk", hz / 1000.0);
      return buf;
    }
    case BrowserColumn::Relevance: break;
  }
  return {};
}

// --- loading ---------------------------------------------------------------------------------------------------------

bool BrowserPanel::loadSelection() {
  if (selected_ < 0) return false;
  const BrowserRow r = rows_[static_cast<size_t>(selected_)];
  if (r.plugin) {  // VP.7: a section / vendor folds; a plugin is added
    if (r.id >= pluginRows_.size()) return false;
    if (pluginRows_[r.id].kind == BrowserPluginRow::Kind::Failed) {  // PB.2: nothing to add: why it is not there
      ctx_.setStatus(pluginRows_[r.id].detail.substr(0, pluginRows_[r.id].detail.find('\n')));
      return false;
    }
    if (pluginRows_[r.id].kind != BrowserPluginRow::Kind::Plugin) {
      setRowOpen(r, !rowOpen(r));
      return true;
    }
    return loadPlugin(selected_);
  }
  if (!index_) return false;
  if (r.dir) {
    setFolderOpen(r.id, !folderOpen(r.id));
    return true;
  }
  if (hotSwap_.kind != HotSwapTarget::Kind::None) {  // T5.11: Enter in hot-swap mode: load in place, leave the mode
    // M10: selecting already loaded it; loading again added a second undo step and lost later knob changes.
    if (selectedPath() != hotSwapLoaded_) loadInPlace();
    setHotSwap({});
    return true;
  }
  // T5.11: devices, presets, tunings and clips.
  const std::string item = selectedPath();
  const std::string name = r.device ? deviceRows_[r.id].name : r.factory ? doc::factoryPresets()[r.id].name : std::string(index_->stem(r.id));
  switch (libraryItemOf(item)) {
    case LibraryItem::CatalogDevice:
    case LibraryItem::Preset: {
      const doc::TrackId track = ctx_.selectedTrack();
      if (!track.valid()) {
        ctx_.setStatus("Select a track to load " + name + " into");
        return false;
      }
      std::vector<doc::DeviceId> beside;
      auto d = loadDeviceItem(ctx_, item, DeviceSlot{track, doc::kAppend, {}, &beside});
      if (d && showBeside(ctx_, beside)) return true;
      ctx_.setStatus(d ? name + " loaded" : "Could not load " + name + ": " + d.error().message);
      return d.ok();
    }
    case LibraryItem::Tuning: {
      auto t = loadTuningItem(ctx_, item, nullptr);
      ctx_.setStatus(t ? *t : "Could not load the tuning: " + t.error().message);
      return t.ok();
    }
    case LibraryItem::Clip: {
      if (isMidiFilePath(item)) {  // MF.2: the import's own summary (tracks, notes, tempo, what was dropped)
        const std::string paths[1] = {item};
        auto m = importMidiFiles(ctx_, paths, ctx_.selectedTrack(), ctx_.startMarker());
        ctx_.setStatus(m ? m->status : "Could not import " + name + ": " + m.error().message);
        return m.ok();
      }
      auto c = loadClipItem(ctx_, item, ctx_.selectedTrack(), ctx_.startMarker());
      ctx_.setStatus(c ? name + " added" : "Could not load the clip: " + c.error().message);
      return c.ok();
    }
    case LibraryItem::None: break;
  }
  if (r.virtualRow()) return false;
  const library::ItemKind k = index_->kind(r.id);
  if (k != library::ItemKind::Sample) {
    ctx_.setStatus("This kind of file does not load from the browser yet");
    return false;
  }
  return placeSample(ctx_, index_->path(r.id)).ok();  // SP.1: the sample picker places through the same function
}

// --- keys --------------------------------------------------------------------------------------------------------------

bool BrowserPanel::onKey(const KeyEvent& e) {
  if (!e.down) return false;
  const Mods m = e.mods & mod::kChordMask;
  if (list_->renaming()) return false;
  if (m == mod::kNone || m == mod::kShift) {
    if (e.key == key::kDown || e.key == key::kUp) {
      const int32_t n = static_cast<int32_t>(rows_.size());
      if (n == 0) return true;
      const int32_t step = e.key == key::kDown ? 1 : -1;
      select(selected_ < 0 ? (step > 0 ? 0 : n - 1) : std::clamp(selected_ + step, 0, n - 1));
      return true;
    }
  }
  if (m == mod::kNone) {
    if (e.key == key::kRight || e.key == key::kLeft) {
      if (tree() && tree()->focus() == search_) return false;  // the caret moves in the field
      if (selected_ < 0) return true;
      const BrowserRow r = rows_[static_cast<size_t>(selected_)];
      const bool foldable = rowFoldable(r);
      if (e.key == key::kRight) {
        if (foldable && !rowOpen(r)) setRowOpen(r, true);
        else if (foldable && static_cast<size_t>(selected_) + 1 < rows_.size()) select(selected_ + 1);
      } else {
        if (foldable && rowOpen(r)) {
          setRowOpen(r, false);
        } else {  // to the containing folder (and fold it)
          for (int32_t i = selected_; i-- > 0;)
            if (rowFoldable(rows_[static_cast<size_t>(i)]) &&
                rows_[static_cast<size_t>(i)].depth + 1 == r.depth) {
              select(i, false);
              break;
            }
        }
      }
      return true;
    }
    if (e.key == key::kReturn) {
      (void)loadSelection();
      return true;
    }
    if (e.key == key::kEscape) {
      if (previewPlaying()) {
        stopPreview();
        return true;
      }
      if (hotSwap_.kind != HotSwapTarget::Kind::None) {  // T5.11: leaves hot-swap mode
        setHotSwap({});
        return true;
      }
      return false;
    }
  }
  // HK.1: Shift + a letter opens and closes windows (Shift+B: this panel), here too; the search ignores case anyway.
  if (m == mod::kShift && e.key >= 'a' && e.key <= 'z' && tree() && tree()->focus() != search_) return false;
  // Typing while the browser has focus goes to the search field.
  // M5 review H4: the key is consumed (it used to fall through to the keymaps, so B toggled Draw Mode and a digit ran
  // its binding while also starting a search); the text event that follows lands in the field. Space is left to the
  // transport: a query never starts with one.
  if (isPrintableKey(e) && e.key != key::kSpace && tree() && tree()->focus() != search_) {
    tree()->setFocus(search_, true);
    search_->buffer().end(false);
    return true;
  }
  return false;
}

// --- drops onto the panel (folders become places) ---------------------------------------------------------------------

DropFeedback BrowserPanel::dragOver(const DragPayload& p, Vec2 pos, Mods mods) {
  if (p.kind == DragKind::Clips)  // T5.12
    return {dropFolderAt(pos, (mods & mod::kAlt) != 0).empty() ? DropEffect::None : DropEffect::Copy, Cursor::Arrow};
  if (p.kind != DragKind::Files) return {};
  for (const std::string& s : p.paths) {
    std::error_code ec;
    if (std::filesystem::is_directory(std::filesystem::path(std::u8string(s.begin(), s.end())), ec))
      return {DropEffect::Link, Cursor::Arrow};
  }
  return {};
}

DropEffect BrowserPanel::drop(const DragPayload& p, Vec2 pos, Mods mods) {
  if (p.kind == DragKind::Clips) {  // T5.12: arrangement clips → .pqclip files (Alt: rendered WAV files)
    const bool render = (mods & mod::kAlt) != 0;
    const std::string folder = dropFolderAt(pos, render);
    if (folder.empty()) return DropEffect::None;
    const std::vector<std::string> made = saveDroppedClips(p, folder, render);
    return made.empty() ? DropEffect::None : DropEffect::Copy;
  }
  uint32_t added = 0;
  for (const std::string& s : p.paths) {
    std::error_code ec;
    if (std::filesystem::is_directory(std::filesystem::path(std::u8string(s.begin(), s.end())), ec) && lib_.addPlace(s)) ++added;
  }
  ctx_.setStatus(added ? std::to_string(added) + (added == 1 ? " folder" : " folders") + " added to Places"
                       : "Already in Places");
  return added ? DropEffect::Link : DropEffect::None;
}

// --- T5.12: clips dropped from the arrangement --------------------------------------------------------------------------

std::string BrowserPanel::dropFolderAt(Vec2 pos, bool render) const {
  if (index_ && list_->rect().contains(pos)) {
    const int32_t row = list_->rowAt(pos);
    if (row >= 0) {
      const BrowserRow& r = rows_[static_cast<size_t>(row)];
      if (r.dir) return index_->dirPath(r.id);
      if (!r.virtualRow()) return index_->dirPath(index_->entries.dir[r.id]);
    } else if (source_.kind == BrowserSource::Kind::Place && source_.index < index_->places.size()) {
      return index_->places[source_.index].root;  // empty space below a place's tree: its root
    }
  }
  // Anywhere else on the panel: the User Library's Clips folder; rendered WAV files go to the Samples folder.
  return render ? lib_.samplesFolder() : lib_.userPath("Clips");
}

std::vector<std::string> BrowserPanel::saveDroppedClips(const DragPayload& p, std::string_view folder, bool render) {
  std::vector<std::string> made;
  const doc::Snapshot snap = ctx_.doc();
  std::string error;
  for (const uint64_t packed : p.ids) {
    const doc::ClipRef ref = unpackClipRef(packed);
    const doc::Track* t = doc::findTrackPtr(*snap, ref.track);
    const int32_t i = t ? doc::findClipIndex(*t, ref.clip) : -1;
    if (i < 0) continue;
    const doc::ClipSlot& c = t->clips[static_cast<size_t>(i)];
    Result<std::string> r = Error{ErrorCode::Unknown, "", {}};
    if (render) {
      if (!c.audio) r = Error{ErrorCode::Unsupported, "only audio clips can be rendered to a file here", {}};
      else if (!lib_.clipRenderer()) r = Error{ErrorCode::Unsupported, "rendering is not available here", {}};
      else r = lib_.clipRenderer()(ref, folder);
    } else {
      r = lib_.saveClip(*snap, c, c.audio ? ctx_.samplePath(c.audio->sample) : std::string(), folder);
    }
    if (r) made.push_back(std::move(*r));
    else error = r.error().message;
  }
  if (!made.empty()) {
    lib_.pendingRename = made.size() == 1 ? made.front() : std::string();
    ctx_.setStatus(std::to_string(made.size()) + (made.size() == 1 ? " clip saved to " : " clips saved to ") + std::string(folder) +
                   (error.empty() ? std::string() : " (" + error + ")"));
  } else if (!error.empty()) {
    ctx_.setStatus("Could not save the clip: " + error);
  }
  return made;
}

// --- context menu ---------------------------------------------------------------------------------------------------------

void BrowserPanel::openContextMenu(int32_t row, Vec2 at) {
  if (row < 0 || !index_) return;
  select(row, false);
  const BrowserRow r = rows_[static_cast<size_t>(row)];
  if (r.plugin) {  // VP.7: add it in either format
    openPluginMenu(row, at);
    return;
  }
  if (r.device || r.factory) return;  // T5.11: a catalog device has no file (PS.1: nor a built-in preset)
  std::vector<MenuItem> items;
  const std::string path = r.dir ? index_->dirPath(r.id) : index_->path(r.id);
  if (!r.dir) {
    std::vector<MenuItem> cols;
    const library::TagKey key = library::tagKeyOf(*index_, r.id);
    const library::TagItem* item = lib_.tags().find(key);
    const auto& names = lib_.tags().collectionNames();
    for (uint32_t c = 0; c < library::kCollectionCount; ++c) {
      const bool on = item && (item->collections & (1u << c));
      MenuItem mi = MenuItem::item(names[c], [this, key, c, on] {
        lib_.tags().setCollection(key, c, !on);
        lib_.tagsChanged();
      });
      mi.checked = on;
      cols.push_back(std::move(mi));
    }
    items.push_back(MenuItem::sub("Collections", std::move(cols)));
    // T5.11: free tags (toggle the ones in use; New Tag... edits a name in place).
    std::vector<MenuItem> tagItems;
    for (const std::string& t : allTags_) {
      const bool on = item && std::any_of(item->tags.begin(), item->tags.end(), [&](const std::string& x) { return x == t; });
      MenuItem mi = MenuItem::item(t, [this, key, t, on] {
        if (on) lib_.tags().removeTag(key, t);
        else lib_.tags().addTag(key, t);
        lib_.tagsChanged();
      });
      mi.checked = on;
      tagItems.push_back(std::move(mi));
    }
    if (!tagItems.empty()) tagItems.push_back(MenuItem::sep());
    tagItems.push_back(MenuItem::item("New Tag\xE2\x80\xA6", [this, row] { list_->beginTagEdit(row); }));
    items.push_back(MenuItem::sub("Tags", std::move(tagItems)));
  }
  items.push_back(MenuItem::item("Show in Explorer", [this, path] {
    if (FileDialogs* d = ctx_.fileDialogs()) d->showInExplorer(path);
  }));
  const uint32_t place = r.dir ? index_->dirs.place[r.id] : index_->placeOf(r.id);
  const bool userLib = place < index_->places.size() && index_->places[place].kind == library::PlaceKind::UserLibrary;
  if (!r.dir) {
    MenuItem ren = MenuItem::item("Rename", [this, row] { list_->beginRename(row); });
    ren.enabled = userLib;
    items.push_back(std::move(ren));
    MenuItem del = MenuItem::item("Delete", [this, path] {
      FileDialogs* d = ctx_.fileDialogs();
      if (!d) return;
      if (const Status s = d->recycle(path); s.ok()) {
        ctx_.setStatus("Moved to the Recycle Bin: " + path);
      } else {  // app-10: what the disk says (another program may have taken it, or a slow bin just now)
        std::error_code ec;
        const bool gone = !std::filesystem::exists(pathFromUtf8(path), ec) && !ec;
        ctx_.setStatus(gone ? "No longer there: " + path : "Not deleted, " + s.error().message + ": " + path);
      }
      // The row goes when the index sees the file gone: the watcher's work, except in a place without one.
      if (library::Indexer* ix = lib_.indexer()) ix->rescanUnwatched();
    });
    del.enabled = userLib;
    items.push_back(std::move(del));
  }
  (void)ui::openContextMenu(*list_, at, std::move(items));
}

Widget& BrowserPanel::listWidget() const noexcept { return *list_; }
IRect BrowserPanel::rowRect(int32_t row) const noexcept { return list_->rowRect(row); }
IRect BrowserPanel::pluginTagRect(int32_t row, size_t column) const noexcept {
  return browser::List::tagRect(list_->rowRect(row), list_->tree() ? list_->tree()->scale() : 1.0f, column);
}
std::string BrowserPanel::rowTooltip(int32_t row) const { return std::string(list_->rowTooltip(row)); }

// --- install ---------------------------------------------------------------------------------------------------------------

BrowserPanel& installBrowser(Shell& shell) {
  Widget& slot = shell.slot(ShellSlot::Browser);
  // T5.11: the width is the user's (the handle on the right edge; saved with the view preferences).
  slot.setWidth(Length::fixed(browser::clampBrowserWidth(shell.context().viewPrefs().browserWidth)));
  slot.setClipChildren(true);
  slot.setLayout(LayoutKind::Row);
  auto& panel = slot.add<BrowserPanel>(shell);
  panel.setWidth(Length::flex(1));
  slot.add<browser::WidthHandle>(shell.context(), slot).setWidth(Length::fixed(bm::kHandleWidth));
  BrowserPanel* p = &panel;
  shell.context().setViewAction("browser.search", [p] { p->focusSearch(); });
  shell.context().library().setHotSwapHandler([p](const HotSwapTarget& t) { p->setHotSwap(t); });  // T5.11
  return panel;
}

BrowserPanel* findBrowser(Shell& shell) {
  Widget& slot = shell.slot(ShellSlot::Browser);
  for (size_t i = 0; i < slot.childCount(); ++i)
    if (auto* b = dynamic_cast<BrowserPanel*>(&slot.child(i))) return b;
  return nullptr;
}

}  // namespace pq::views
