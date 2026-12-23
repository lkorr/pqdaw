// The sample picker (SP.1): pq/views/browser/sample_picker.h.

#include "pq/views/browser/sample_picker.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <unordered_map>
#include <utility>

#include "../common/menu_parts.h"
#include "../common/paint.h"
#include "browser_parts.h"
#include "pq/library/index.h"
#include "pq/library/tags.h"
#include "pq/library/usage.h"
#include "pq/ui/drag.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/preview_port.h"

namespace pq::views {

using ui::IRect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr const char* kSortNames[] = {"Relevance", "Most used"};

bool blank(std::string_view s) noexcept { return s.find_first_not_of(' ') == std::string_view::npos; }

// "0.42 s", "1:07".
std::string lengthText(double s) {
  if (s <= 0) return {};
  char buf[32];
  if (s < 60.0) std::snprintf(buf, sizeof buf, "%.2f s", s);
  else std::snprintf(buf, sizeof buf, "%d:%02d", static_cast<int>(s / 60.0), static_cast<int>(std::fmod(s, 60.0)));
  return buf;
}

std::string bpmText(float b) {
  if (b <= 0) return {};
  char buf[32];
  if (std::fabs(b - std::round(b)) < 0.05f) std::snprintf(buf, sizeof buf, "%d bpm", static_cast<int>(std::lround(b)));
  else std::snprintf(buf, sizeof buf, "%.1f bpm", static_cast<double>(b));
  return buf;
}

constexpr double kPollSeconds = 1.0 / 30.0;  // the playhead while the audition plays (as the browser's)

// SP.2: `s` shortened in the middle to fit `avail` px ("Long kick … room.wav"); whole when it fits. Cuts at UTF-8
// character boundaries; O(log n) measures.
std::string middleEllipsis(ui::TextSystem& ts, ui::FontId font, std::string_view s, int32_t avail) {
  if (ts.measure(font, s) <= avail) return std::string(s);
  static constexpr std::string_view kDots = "\xE2\x80\xA6";
  auto boundary = [&](size_t i) {  // back to a character start
    while (i > 0 && i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
    return i;
  };
  std::string best(kDots);
  size_t lo = 0, hi = s.size();
  while (lo < hi) {  // the most bytes kept (half from each end) that fit
    const size_t keep = (lo + hi + 1) / 2;
    const size_t head = boundary(keep / 2 + keep % 2), tail = boundary(s.size() - keep / 2);
    std::string t = std::string(s.substr(0, head)) + std::string(kDots) + std::string(s.substr(std::max(tail, head)));
    if (ts.measure(font, t) <= avail) {
      best = std::move(t);
      lo = keep;
    } else {
      hi = keep - 1;
    }
  }
  return best;
}

// A file's root key (a MIDI note from its sampler chunk) as a name: 60 → "C4".
std::string keyText(int8_t note) {
  if (note < 0) return {};
  static constexpr const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  return std::string(kNames[note % 12]) + std::to_string(note / 12 - 1);
}

}  // namespace

SamplePicker::SamplePicker(ViewContext& ctx, SamplePickerOptions options)
    : ui::Control("sample-picker"), ctx_(ctx), opt_(std::move(options)) {
  setFocusable(true);
  setAcceptsTextInput(true);
  setVisualOverflow(ui::Insets::all(8));
  setLayout(ui::LayoutKind::Custom);
  // SP.2: the remembered size, and the browser's preview strip at the bottom over this picker.
  if (const ViewPrefs& vp = ctx_.viewPrefs(); vp.samplePickerWidth > 0.0f) w_ = std::clamp(vp.samplePickerWidth, kMinWidth, kMaxSize);
  if (const ViewPrefs& vp = ctx_.viewPrefs(); vp.samplePickerHeight > 0.0f) h_ = std::clamp(vp.samplePickerHeight, kMinHeight, kMaxSize);
  if (ctx_.viewPrefs().samplePickerAll) source_ = {BrowserSource::Kind::All, 0};  // SP.4
  strip_ = &add<browser::PreviewStrip>(*this);
  // SP.3: the browser's filter chips (over this picker). BR17.D: the browser's sidebar (over this picker).
  chips_ = &add<browser::FilterChips>(*this);
  side_ = &add<browser::Sidebar>(*this);
  side_->setFocusable(false);  // the search field keeps the keys
  strip_->waveform().setInfo("Preview", "The sample you clicked. Click in it to play from there (scrub); the line follows the "
                                        "preview.");
  searcher_ = std::make_unique<library::Searcher>();
  // The worker's result comes back through the UI poster (the app's; without one — tests, scenes — waitForSearch()).
  searcher_->setOnResult([post = ctx_.uiPoster(), alive = std::weak_ptr<char>(life_), this](uint64_t) {
    if (!post) return;
    post([alive, this] {
      if (!alive.lock()) return;
      if (auto r = searcher_->latest(); r && r->ticket == ticket_) apply(std::move(r));
    });
  });
  libSub_ = ctx_.observe([this](uint32_t bits) {
    if (!(bits & view_change::kLibrary)) return;
    if (ctx_.library().index() != searchIndex_) submit();  // the indexer published
    else libraryLists();  // SP.3: a tag edit (the chips follow)
  });
  submit();
}

SamplePicker::~SamplePicker() {
  if (pollTimer_) cancelTimer(pollTimer_);
}

SampleSort SamplePicker::sort() const noexcept { return ctx_.viewPrefs().samplePickerSort; }

void SamplePicker::setSort(SampleSort s) {  // (with no text the order is Most used whatever this says)
  if (s == sort()) return;
  ViewPrefs p = ctx_.viewPrefs();
  p.samplePickerSort = s;
  ctx_.setViewPrefs(p);
  rebuildRows();  // the last result in the other order: no new search
}

void SamplePicker::setQuery(std::string q) {
  buf_.setText(std::move(q));
  submit();
}

void SamplePicker::submit() {
  // BR.X: a new index is searched while the rows stay those of the old one (with its index) until the result comes.
  Library& lib = ctx_.library();
  if (const std::shared_ptr<const library::Index> idx = lib.index(); idx != searchIndex_) {
    searchIndex_ = idx;
    searchTags_ = lib.entryTags(idx);
    libraryLists();  // SP.3
  }
  if (!searchIndex_) {
    index_.reset();
    result_.reset();
    rows_.clear();
    hi_ = -1;
    scroll_ = 0;
    markDirty();
    return;
  }
  if (blank(buf_.text())) searchDirs_.clear();
  library::SearchQuery q;
  q.text = buf_.text();
  q.folders = source_.kind == BrowserSource::Kind::Place;  // SP.4: the tree
  q.filter.kinds = 1u << static_cast<uint32_t>(library::ItemKind::Sample);
  applyFilters(filters_, q.filter);  // SP.3: the chips, as the browser's
  // BR17.D: the sidebar's place or collection.
  if (source_.kind == BrowserSource::Kind::Place) q.filter.places = source_.index < 64 ? (1ull << source_.index) : ~0ull;
  else if (source_.kind == BrowserSource::Kind::Collection) q.filter.collections = static_cast<uint8_t>(1u << source_.index);
  ticket_ = searcher_->submit(searchIndex_, searchTags_, std::move(q));
}

void SamplePicker::libraryLists() {
  // BR17.D: the sidebar's places (a chosen place still there; by default the Samples folder's, else the first).
  if (searchIndex_ && source_.kind == BrowserSource::Kind::Place) {
    const auto& places = searchIndex_->places;
    if (!sourceChosen_ || source_.index >= places.size()) {
      uint32_t pick = 0;
      const std::string samples = ctx_.library().samplesFolder();
      for (uint32_t p = 0; p < places.size(); ++p)
        if (!samples.empty() && placeKey(places[p].root) == placeKey(samples)) pick = p;
      source_.index = pick;
    }
  }
  side_->rebuild();
  // The tags (sorted as the browser's); a tag no longer in the library leaves the filter.
  std::vector<std::string> all = ctx_.library().tags().allTags();
  std::sort(all.begin(), all.end(), [](const std::string& a, const std::string& b) { return library::compareFolded(a, b) < 0; });
  if (all != allTags_) {
    allTags_ = std::move(all);
    std::erase_if(filters_.tags, [&](const std::string& t) { return std::find(allTags_.begin(), allTags_.end(), t) == allTags_.end(); });
    chips_->invalidateChips();
  }
}

void SamplePicker::setFilters(BrowserFilters f) {
  if (f == filters_) return;
  filters_ = std::move(f);
  chips_->invalidateChips();
  submit();
}

void SamplePicker::setSource(BrowserSource s) {
  if (s.kind == BrowserSource::Kind::Category) return;  // (samples only: no categories here)
  sourceChosen_ = true;
  if (s == source_) return;
  source_ = s;
  searchDirs_.clear();
  side_->markDirty();
  if (const bool all = s.kind == BrowserSource::Kind::All; s.kind != BrowserSource::Kind::Collection && all != ctx_.viewPrefs().samplePickerAll) {
    ViewPrefs p = ctx_.viewPrefs();
    p.samplePickerAll = all;
    ctx_.setViewPrefs(p);
  }
  submit();
}

ui::Widget& SamplePicker::filterChips() const noexcept { return *chips_; }
ui::Widget& SamplePicker::sidebar() const noexcept { return *side_; }

bool SamplePicker::treeShown() const noexcept { return result_ ? result_->query.folders : source_.kind == BrowserSource::Kind::Place; }

std::string_view SamplePicker::shownQuery() const noexcept { return result_ ? std::string_view(result_->query.text) : std::string_view(); }

std::string SamplePicker::rowPath(int32_t row) const {
  if (row < 0 || row >= static_cast<int32_t>(rows_.size()) || !index_) return {};
  const Row& r = rows_[static_cast<size_t>(row)];
  return r.dir ? index_->dirPath(r.entry) : index_->path(r.entry);
}

bool SamplePicker::folderOpen(int32_t row) const noexcept {
  return row >= 0 && row < static_cast<int32_t>(rows_.size()) && rows_[static_cast<size_t>(row)].open;
}

void SamplePicker::setFolderOpen(int32_t row, bool open) {
  if (row < 0 || row >= static_cast<int32_t>(rows_.size()) || !rows_[static_cast<size_t>(row)].dir || !index_) return;
  if (rows_[static_cast<size_t>(row)].open == open) return;
  const std::string path = index_->dirPath(rows_[static_cast<size_t>(row)].entry);
  if (!blank(shownQuery())) {
    searchDirs_[path] = open;
  } else {
    const auto it = std::lower_bound(openDirs_.begin(), openDirs_.end(), path);
    if (open) openDirs_.insert(it, path);
    else openDirs_.erase(it);
  }
  hi_ = row;  // the folder stays highlighted where it is
  rebuildRows(&path);
}

void SamplePicker::toggleFolder(int32_t row) { setFolderOpen(row, !folderOpen(row)); }

void SamplePicker::waitForSearch() {
  if (ticket_ == 0) return;
  if (auto r = searcher_->waitFor(ticket_, std::chrono::seconds(10)); r && r->ticket == ticket_) apply(std::move(r));
}

void SamplePicker::apply(std::shared_ptr<const library::SearchResult> r) {
  if (!r || r->index != searchIndex_ || closing_ || r == result_) return;
  // The same text over a new index (the indexer published): keep the highlighted sample and the scroll.
  const bool keep = result_ != nullptr && index_ != nullptr && index_ != searchIndex_ && result_->query.text == r->query.text;
  std::string kept;
  if (keep && hi_ >= 0 && hi_ < static_cast<int32_t>(rows_.size())) kept = rowPath(hi_);
  index_ = searchIndex_;
  result_ = std::move(r);
  rebuildRows(keep ? &kept : nullptr);
}

void SamplePicker::rebuildRows(const std::string* keepPath) {
  const int32_t keptRow = hi_, keptScroll = scroll_;
  rows_.clear();
  if (result_ && index_) {
    const library::Index& ix = *index_;
    Library& lib = ctx_.library();
    if (result_->query.folders) {
      // BR17.D: the place's folder tree, pruned to the folders that hold a match (with no text: every sample of the
      // place that passes the chips).
      const std::vector<uint32_t>& pass = result_->matches;  // (index order: sorted)
      const library::UsageStore& usage = lib.usage();
      const auto usesOf = [&](uint32_t e) { return usage.empty() ? 0u : usage.countOf(ix, e); };
      const bool searched = !blank(result_->query.text);
      std::vector<uint8_t> shown;  // SP.4: open unless the user closed them
      std::unordered_map<uint32_t, uint32_t> rank;  // SP.4: the search's order (its best kMaxRows)
      if (searched) {
        shown.assign(ix.dirCount(), 0);
        const std::vector<uint8_t> holds = foldersHolding(ix, pass);
        std::vector<uint8_t> inside(ix.dirCount(), 0);  // a folder found by its name, or below one (parents first)
        for (uint32_t d = 0; d < ix.dirCount(); ++d) {
          const uint32_t up = ix.dirs.parent[d];
          inside[d] = result_->named[d] || (up != library::Index::kNone && inside[up]);
          // Found by its name, and in no other such folder: what is above it opens.
          if (result_->named[d] && holds[d] && !inside[up])
            for (uint32_t p = up; p != library::Index::kNone && !shown[p]; p = ix.dirs.parent[p]) shown[p] = 1;
        }
        if (pass.size() == 1)  // one match: right there
          for (uint32_t p = ix.entries.dir[pass[0]]; p != library::Index::kNone; p = ix.dirs.parent[p]) shown[p] = 1;
        for (const library::SearchHit& h : result_->hits) rank.emplace(h.entry, static_cast<uint32_t>(rank.size()));
      }
      const auto open = [&](uint32_t d) {
        const std::string path = ix.dirPath(d);
        if (!searched) return std::binary_search(openDirs_.begin(), openDirs_.end(), path);
        const auto it = searchDirs_.find(path);
        return it != searchDirs_.end() ? it->second : shown[d] != 0;
      };
      const auto order = [&](std::vector<BrowserRow>& v) {
        if (!searched) return;
        const auto rankOf = [&](uint32_t e) {
          const auto it = rank.find(e);
          return it != rank.end() ? it->second : kMaxRows;
        };
        std::vector<std::pair<uint64_t, uint32_t>> keys;  // (once per file: a use count is a hash of its path)
        keys.reserve(v.size());
        const bool most = sort() == SampleSort::MostUsed;
        for (const BrowserRow& r : v)
          keys.emplace_back((uint64_t{most ? ~usesOf(r.id) : 0u} << 32) | rankOf(r.id), r.id);
        std::sort(keys.begin(), keys.end());
        for (size_t i = 0; i < v.size(); ++i) v[i].id = keys[i].second;
      };
      std::vector<BrowserRow> tree;
      buildPlaceTree(ix, source_.index, open, &pass, order, tree);
      rows_.reserve(std::min<size_t>(tree.size(), kMaxRows));
      for (const BrowserRow& br : tree) {
        if (rows_.size() >= kMaxRows) break;
        rows_.push_back({br.id, br.dir ? 0u : usesOf(br.id), br.dir, br.depth, br.dir && open(br.id)});
      }
    } else if (blank(result_->query.text)) {
      // No text: the most-used samples, then the rest in the index's order (the browser's).
      std::vector<uint32_t> listed;
      std::vector<uint32_t> passing;  // SP.3: in a collection or with a chip on, the most used only where they pass
      const bool some = filtering() || result_->query.filter.collections != 0;
      if (some) {
        passing.assign(result_->matches.begin(), result_->matches.end());
        std::sort(passing.begin(), passing.end());
      }
      for (const library::UsageStore::Used& u : lib.usedSamples(index_)) {
        if (rows_.size() >= kMaxRows) break;
        if (ix.kind(u.entry) != library::ItemKind::Sample) continue;
        if (some && !std::binary_search(passing.begin(), passing.end(), u.entry)) continue;
        rows_.push_back({u.entry, u.count});
        listed.push_back(u.entry);
      }
      std::sort(listed.begin(), listed.end());
      for (const uint32_t e : result_->matches) {
        if (rows_.size() >= kMaxRows) break;
        if (!std::binary_search(listed.begin(), listed.end(), e)) rows_.push_back({e, 0});
      }
    } else {
      const library::UsageStore& usage = lib.usage();
      rows_.reserve(result_->hits.size());
      for (const library::SearchHit& h : result_->hits) rows_.push_back({h.entry, usage.empty() ? 0 : usage.countOf(ix, h.entry)});
      if (sort() == SampleSort::MostUsed)
        std::stable_sort(rows_.begin(), rows_.end(), [](const Row& a, const Row& b) { return a.uses > b.uses; });
    }
  }
  scroll_ = 0;
  hi_ = rows_.empty() ? -1 : 0;
  // SP.4: a search highlights what it found, not the open folders above it (Enter opens or places it).
  if (result_ && !blank(result_->query.text))
    while (hi_ >= 0 && hi_ + 1 < static_cast<int32_t>(rows_.size()) && rows_[static_cast<size_t>(hi_)].open) ++hi_;
  if (keepPath != nullptr && keptRow >= 0 && !rows_.empty()) {
    int32_t row = std::min(keptRow, static_cast<int32_t>(rows_.size()) - 1);
    if (!keepPath->empty())
      for (size_t i = 0; i < rows_.size(); ++i)
        if (rowPath(static_cast<int32_t>(i)) == *keepPath) {
          row = static_cast<int32_t>(i);
          break;
        }
    hi_ = row;
    // The highlighted row where it was on screen (the rows above it may have changed).
    scroll_ = std::clamp(keptScroll + (row - keptRow) * metrics().rowH, 0, std::max(0, contentHeight() - listRect().h));
    ensureVisible(row);
  } else if (hi_ > 0) {
    ensureVisible(hi_);
  }
  markDirty();
}

std::string SamplePicker::rowName(int32_t row) const {
  if (row < 0 || row >= static_cast<int32_t>(rows_.size()) || !index_) return {};
  const Row& r = rows_[static_cast<size_t>(row)];
  return std::string(r.dir ? index_->dirName(r.entry) : index_->name(r.entry));
}

std::string SamplePicker::rowDetail(int32_t row) const {
  if (row < 0 || row >= static_cast<int32_t>(rows_.size()) || !index_) return {};
  const library::Index& ix = *index_;
  const Row& r = rows_[static_cast<size_t>(row)];
  if (r.dir) return {};  // BR17.D: a folder of the tree
  const uint32_t d = ix.entries.dir[r.entry];
  // Its folder: the place, then the path below it (BR17.D: not in the tree, which shows it).
  std::string s;
  if (!treeShown()) {
    s = ix.places[ix.dirs.place[d]].name;
    if (std::string rel = ix.dirRelPath(d); !rel.empty()) {
      std::replace(rel.begin(), rel.end(), '\\', '/');
      s += (s.empty() ? "" : " / ") + rel;
    }
  }
  auto add = [&](const std::string& part) {
    if (!part.empty()) s += (s.empty() ? "" : "  \xC2\xB7  ") + part;
  };
  if (!(ix.entries.flags[r.entry] & library::kFlagUnprobed)) {  // listed but not probed yet: no length to show
    add(lengthText(ix.seconds(r.entry)));
    add(bpmText(ix.entries.bpm[r.entry]));
    add(keyText(ix.entries.rootKey[r.entry]));
  }
  if (r.uses > 0) add("used " + std::to_string(r.uses) + "\xC3\x97");
  return s;
}

// ---- geometry -----------------------------------------------------------------------------------------------------

ui::ISize SamplePicker::contentExtent(ui::ISize viewport) const {
  const ui::UiScale s = tree() ? tree()->uiScale() : ui::UiScale{};
  const int32_t margin = 2 * s.px(12);
  return {std::min(s.px(w_), std::max(s.px(kMinWidth), viewport.w - margin)),
          std::min(s.px(h_), std::max(s.px(kMinHeight), viewport.h - margin))};
}

IRect SamplePicker::stripRect() const noexcept {
  const ui::UiScale s = tree() ? tree()->uiScale() : ui::UiScale{};
  const IRect r = rect();
  const int32_t e = s.px(kEdge), h = s.px(kStripHeight);
  return {r.x + 1, r.bottom() - e - h, std::max(0, r.w - 1 - e), h};
}

void SamplePicker::arrange(ui::LayoutPass& pass) {
  pass.place(*strip_, stripRect());
  // SP.3: the filter row under the header: the chips (those that fit). BR17.D: the sidebar down the left, beside the list.
  const Metrics m = metrics();
  const IRect r = rect();
  const int32_t y = r.y + m.header + pass.px(3), h = pass.px(20), x0 = r.x + m.pad + pass.px(8);
  pass.place(*chips_, {x0, y, std::max(0, r.right() - m.pad - pass.px(kEdge) - x0), h});
  const IRect st = stripRect();
  const int32_t top = r.y + m.header + pass.px(kFilterRow);
  pass.place(*side_, {r.x + 1, top, std::min(pass.px(kSideWidth), std::max(0, r.w / 3)), std::max(0, st.y - top)});
}

ui::Widget& SamplePicker::strip() const noexcept { return *strip_; }

uint8_t SamplePicker::edgeAt(Vec2 p) const noexcept {
  const IRect r = rect();
  if (!r.contains(p)) return 0;
  const float e = static_cast<float>(tree() ? tree()->uiScale().px(kEdge) : static_cast<int32_t>(kEdge));
  uint8_t m = 0;
  if (p.x >= static_cast<float>(r.right()) - e) m |= 1;
  if (p.y >= static_cast<float>(r.bottom()) - e) m |= 2;
  return m;
}

ui::Cursor SamplePicker::cursorAt(Vec2 pos) const {
  switch (resize_ ? resize_ : edgeAt(pos)) {
    case 1: return ui::Cursor::ResizeEW;
    case 2: return ui::Cursor::ResizeNS;
    case 3: return ui::Cursor::ResizeNWSE;
    default: return ui::Cursor::Arrow;
  }
}

SamplePicker::Metrics SamplePicker::metrics() const noexcept {
  const ui::UiScale s = tree() ? tree()->uiScale() : ui::UiScale{};
  Metrics m;
  m.pad = s.px(8);
  m.header = s.px(46);  // the node menu's
  m.titleW = s.px(84);
  m.rowH = s.px(24);    // the node menu's
  m.sortW = s.px(82);
  m.sortH = s.px(22);
  return m;
}

IRect SamplePicker::listRect() const noexcept {
  const Metrics m = metrics();
  const IRect r = rect();
  const IRect st = stripRect();  // SP.2: the list ends above the preview strip
  const int32_t top = r.y + m.header + (tree() ? tree()->uiScale().px(kFilterRow) : static_cast<int32_t>(kFilterRow));  // SP.3
  // BR17.D: right of the sidebar.
  const int32_t side = std::min(tree() ? tree()->uiScale().px(kSideWidth) : static_cast<int32_t>(kSideWidth), std::max(0, r.w / 3));
  return {r.x + 1 + side, top, std::max(0, r.w - 2 - side), std::max(0, st.y - top)};
}

IRect SamplePicker::sortRect(SampleSort s) const noexcept {
  const Metrics m = metrics();
  const IRect r = rect();
  const int32_t x1 = r.right() - m.pad - (s == SampleSort::Relevance ? m.sortW : 0);
  return {x1 - m.sortW, r.y + (m.header - m.sortH) / 2, m.sortW, m.sortH};
}

int32_t SamplePicker::contentHeight() const noexcept {
  const Metrics m = metrics();
  return m.pad + static_cast<int32_t>(rows_.size()) * m.rowH;
}

IRect SamplePicker::rowRect(int32_t row) const noexcept {
  if (row < 0 || row >= static_cast<int32_t>(rows_.size())) return {};
  const Metrics m = metrics();
  const IRect l = listRect();
  return {l.x, l.y + m.pad / 2 + row * m.rowH - scroll_, l.w, m.rowH};
}

int32_t SamplePicker::rowAt(Vec2 p) const noexcept {
  const IRect l = listRect();
  const Metrics m = metrics();
  if (!l.contains(p) || m.rowH <= 0) return -1;
  const int32_t y = static_cast<int32_t>(std::floor(p.y)) - l.y - m.pad / 2 + scroll_;
  const int32_t row = y < 0 ? -1 : y / m.rowH;
  return row >= 0 && row < static_cast<int32_t>(rows_.size()) ? row : -1;
}

void SamplePicker::ensureVisible(int32_t row) {
  if (row < 0) return;
  const Metrics m = metrics();
  const IRect l = listRect();
  const int32_t top = m.pad / 2 + row * m.rowH, bottom = top + m.rowH;
  if (top < scroll_) scroll_ = top - m.pad / 2;
  else if (bottom > scroll_ + l.h) scroll_ = bottom - l.h + m.pad / 2;
  scroll_ = std::clamp(scroll_, 0, std::max(0, contentHeight() - l.h));
}

// ---- highlight, audition, placing -----------------------------------------------------------------------------------

void SamplePicker::setHighlighted(int32_t row, bool play) {
  if (row < -1 || row >= static_cast<int32_t>(rows_.size()) || row == hi_) return;
  hi_ = row;
  ensureVisible(row);
  markDirty();
  if (play) audition(row);
}

// As the browser's selection does: the head loads now; with the preview on (or `play`: a click) it plays. SP.2: the
// strip shows its waveform.
void SamplePicker::audition(int32_t row, bool play) {
  if (row < 0 || row >= static_cast<int32_t>(rows_.size()) || !index_ || rows_[static_cast<size_t>(row)].dir) return;
  Library& lib = ctx_.library();
  const uint32_t e = rows_[static_cast<size_t>(row)].entry;
  const std::string path = index_->path(e);
  auditionIndex_ = index_;
  auditionEntry_ = e;
  auditionSeconds_ = index_->seconds(e);
  overviews_.request(ctx_, path, [alive = std::weak_ptr<char>(life_), this] {
    if (alive.lock()) strip_->waveform().markDirty();
  });
  strip_->waveform().markDirty();
  PreviewPort* port = lib.preview();
  if (!port) return;
  port->select(path);
  if (play || lib.previewSettings().on) {
    (void)lib.playPreview(*index_, e, 0.0);
    if (!pollTimer_) pollTimer_ = requestTimer(kPollSeconds);
  }
}

void SamplePicker::stopAudition() {
  if (PreviewPort* port = ctx_.library().preview(); port && port->playing()) port->stop();
  strip_->waveform().markDirty();
}

int32_t SamplePicker::auditioned() const noexcept {
  if (!auditionIndex_ || auditionIndex_ != index_) return -1;
  for (size_t i = 0; i < rows_.size(); ++i)
    if (!rows_[i].dir && rows_[i].entry == auditionEntry_) return static_cast<int32_t>(i);
  return -1;
}

void SamplePicker::clickAudition(int32_t row) {
  if (row < 0 || row >= static_cast<int32_t>(rows_.size())) return;
  if (rows_[static_cast<size_t>(row)].dir) {  // BR17.D: a folder opens / closes
    setHighlighted(row, false);
    toggleFolder(row);
    return;
  }
  PreviewPort* port = ctx_.library().preview();
  if (row == auditioned() && port && port->playing()) {  // the playing row again: stop
    setHighlighted(row, false);
    stopAudition();
    return;
  }
  setHighlighted(row, false);
  audition(row, true);
}

double SamplePicker::previewPosition() {
  PreviewPort* port = ctx_.library().preview();
  return port && port->playing() ? port->position() : -1.0;
}

void SamplePicker::scrubTo(double seconds) {
  PreviewPort* port = ctx_.library().preview();
  if (!port || !auditionIndex_) return;
  if (!port->scrub(seconds)) (void)ctx_.library().playPreview(*auditionIndex_, auditionEntry_, seconds);
  if (!pollTimer_) pollTimer_ = requestTimer(kPollSeconds);
  strip_->waveform().markDirty();
}

bool SamplePicker::previewOn() const noexcept { return ctx_.library().previewSettings().on; }

void SamplePicker::setPreviewOn(bool on) {
  if (on == previewOn()) return;
  ctx_.library().setPreviewOn(on);
  if (!on) stopAudition();
  strip_->sync();
}

bool SamplePicker::sync() const noexcept { return ctx_.library().previewSettings().sync; }

void SamplePicker::setSync(bool on) {
  if (on == sync()) return;
  ctx_.library().setPreviewSync(on);
  strip_->sync();
  PreviewPort* port = ctx_.library().preview();
  if (port && port->playing() && auditionIndex_)
    (void)ctx_.library().playPreview(*auditionIndex_, auditionEntry_, std::max(0.0, port->position()));
}

void SamplePicker::onTimer(uint32_t id) {
  if (id != pollTimer_) return;
  pollTimer_ = 0;
  strip_->waveform().markDirty();  // the playhead
  if (PreviewPort* port = ctx_.library().preview(); port && port->playing()) pollTimer_ = requestTimer(kPollSeconds);
}

bool SamplePicker::nameCut(int32_t row) const noexcept {
  return row >= 0 && static_cast<size_t>(row) < cut_.size() && cut_[static_cast<size_t>(row)] != 0;
}

void SamplePicker::savedSize() {
  ViewPrefs p = ctx_.viewPrefs();
  if (p.samplePickerWidth == w_ && p.samplePickerHeight == h_) return;
  p.samplePickerWidth = w_;
  p.samplePickerHeight = h_;
  ctx_.setViewPrefs(p);
}

bool SamplePicker::choose() {
  if (hi_ < 0 || hi_ >= static_cast<int32_t>(rows_.size()) || closing_ || !index_) return false;
  if (rows_[static_cast<size_t>(hi_)].dir) {  // BR17.D: Enter on a folder opens / closes it
    toggleFolder(hi_);
    return false;
  }
  const std::string path = index_->path(rows_[static_cast<size_t>(hi_)].entry);
  // Copies: closing may destroy this picker before the callbacks return.
  ViewContext& ctx = ctx_;
  const std::optional<SamplePlace> where = opt_.where;
  const auto onPlaced = opt_.onPlaced;
  const auto onChoose = opt_.onChoose;
  close();
  if (onChoose) {  // CV.2: the opener uses the file (no clip placed)
    onChoose(path);
    return true;
  }
  auto made = placeSample(ctx, path, where ? &*where : nullptr);
  if (made && onPlaced) onPlaced(*made);
  return true;
}

void SamplePicker::close() {
  if (closing_) return;
  closing_ = true;
  if (ui::OverlayLayer* l = ui::OverlayLayer::of(*this)) l->close(*this);
}

// ---- input --------------------------------------------------------------------------------------------------------

bool SamplePicker::onPointer(const ui::PointerEvent& e) {
  switch (e.type) {
    case ui::PointerType::Move: {
      if (resize_) {  // SP.2: an edge drag: the size follows (the overlay re-places the picker at its next layout)
        const float k = tree() ? tree()->uiScale().factor : 1.0f;
        if (resize_ & 1) w_ = std::clamp(resizeW0_ + (e.pos.x - resizeAt_.x) / k, kMinWidth, kMaxSize);
        if (resize_ & 2) h_ = std::clamp(resizeH0_ + (e.pos.y - resizeAt_.y) / k, kMinHeight, kMaxSize);
        invalidateArrange();
        if (ui::Widget* up = parent()) up->invalidateArrange();
        markDirty();
        return true;
      }
      if (pressRow_ >= 0 && !dragStarted_ && tree() && index_ && pressRow_ < static_cast<int32_t>(rows_.size()) &&
          !rows_[static_cast<size_t>(pressRow_)].dir) {
        // SP.2: a row dragged out travels as the browser's drag (a lane takes it as a placement).
        const float d = std::fabs(e.pos.x - pressAt_.x) + std::fabs(e.pos.y - pressAt_.y);
        if (d > 5.0f * tree()->scale()) {
          dragStarted_ = true;
          ui::DragPayload pl;
          pl.kind = ui::DragKind::BrowserItems;
          const uint32_t entry = rows_[static_cast<size_t>(pressRow_)].entry;
          pl.paths.push_back(index_->path(entry));
          pl.ids.push_back(entry);
          pl.label = std::string(index_->name(entry));
          (void)tree()->beginDrag(std::move(pl));
          return true;
        }
      }
      // BR.X: hover highlights, it does not audition (sweeping across the list would play every row); after the keys
      // moved the highlight, only a real move of the pointer takes it (a nudge leaves the keyboard's choice).
      pointer_ = e.pos;
      {  // SP.2: the hovered row's whole name in the tooltip when it was shortened
        const int32_t r = rowAt(e.pos);
        if (r != hoverRow_) {
          hoverRow_ = r;
          tip_ = nameCut(r) ? rowName(r) : std::string();
          infoChanged();
        }
      }
      if (!hoverArmed_) {
        const float slop = static_cast<float>(tree() ? tree()->uiScale().px(kHoverSlop) : static_cast<int32_t>(kHoverSlop));
        if (std::fabs(e.pos.x - armAt_.x) < slop && std::fabs(e.pos.y - armAt_.y) < slop) return true;
        hoverArmed_ = true;
      }
      if (const int32_t r = rowAt(e.pos); r >= 0) setHighlighted(r, false);
      return true;
    }
    case ui::PointerType::Down: {
      if (e.button != ui::PointerButton::Left) return true;
      if (const uint8_t edge = edgeAt(e.pos)) {  // SP.2: resize from the right / bottom edge
        resize_ = edge;
        resizeAt_ = e.pos;
        resizeW0_ = w_;
        resizeH0_ = h_;
        return true;
      }
      for (const SampleSort s : {SampleSort::Relevance, SampleSort::MostUsed})
        if (sortRect(s).contains(e.pos)) {
          if (!sortInert()) setSort(s);
          return true;
        }
      if (const int32_t r = rowAt(e.pos); r >= 0) {
        if (e.clickCount >= 2 && rows_[static_cast<size_t>(r)].dir) return true;  // (the first click toggled it)
        if (e.clickCount >= 2) {  // SP.2 (D2): a double-click places
          setHighlighted(r);
          (void)choose();
          return true;
        }
        clickAudition(r);  // a click auditions (the playing row: stops)
        pressRow_ = r;
        pressAt_ = e.pos;
        dragStarted_ = false;
      }
      return true;
    }
    case ui::PointerType::Up: {
      if (resize_) {
        resize_ = 0;
        savedSize();
      }
      pressRow_ = -1;
      dragStarted_ = false;
      return true;
    }
    case ui::PointerType::Wheel: {
      const IRect l = listRect();
      const int32_t before = scroll_;
      scroll_ = std::clamp(scroll_ - static_cast<int32_t>(std::lround(e.wheel.y * 3.0f * static_cast<float>(metrics().rowH))), 0,
                           std::max(0, contentHeight() - l.h));
      if (scroll_ != before) markDirty();
      return true;
    }
    default: return true;  // presses inside never reach the layer (no outside-dismiss)
  }
}

void SamplePicker::onCaptureLost() {
  if (resize_) {
    resize_ = 0;
    savedSize();
  }
  pressRow_ = -1;
  dragStarted_ = false;
}

bool SamplePicker::onKey(const ui::KeyEvent& e) {
  if (!e.down) return true;  // releases stay here (the arrangement behind must not see a lone Tab release as its own)
  const ui::Mods m = e.mods & ui::mod::kChordMask;
  const int32_t n = static_cast<int32_t>(rows_.size());
  const int32_t page = std::max(1, listRect().h / std::max(1, metrics().rowH) - 1);
  auto move = [&](int32_t to) {
    if (n <= 0) return;
    hoverArmed_ = false;  // (a small move of the mouse now does not take the highlight back)
    armAt_ = pointer_;
    listKeys_ = true;
    setHighlighted(std::clamp(to, 0, n - 1), true);
  };
  // BR.X: what a focused text field lets through (F12's bug report, Ctrl+S, the panic) is not kept from the bindings.
  if (e.key != ui::key::kEscape && e.key != ui::key::kReturn && ui::passesTextField(e)) return false;
  switch (e.key) {
    case ui::key::kEscape: close(); return true;
    case ui::key::kReturn: (void)choose(); return true;
    case ui::key::kUp: move(hi_ - 1); return true;
    case ui::key::kDown: move(hi_ + 1); return true;
    case ui::key::kPageUp: move(hi_ - page); return true;
    case ui::key::kPageDown: move(hi_ + page); return true;
    case ui::key::kTab:  // BR17.D: Tab closes it again (not on auto-repeat: the Tab that opened it, held, must not)
      if (!e.repeat && (m & (ui::mod::kCtrl | ui::mod::kAlt | ui::mod::kSuper)) == 0) close();
      return true;
    case ui::key::kRight:
    case ui::key::kLeft:
      // BR17.D: in the tree Right opens the highlighted folder, Left closes it or goes to the folder a row is in. SP.4:
      // with a text they are the caret's until Up / Down went to the list, except Right at the text's end.
      if (!treeShown() || hi_ < 0 || hi_ >= n || (m & (ui::mod::kShift | ui::mod::kCtrl)) != 0) break;
      if (!blank(buf_.text()) && !listKeys_ &&
          (e.key == ui::key::kLeft || buf_.hasSelection() || buf_.caret() != buf_.text().size()))
        break;
      listKeys_ = true;
      if (e.key == ui::key::kRight) {
        if (rows_[static_cast<size_t>(hi_)].dir) setFolderOpen(hi_, true);
      } else if (rows_[static_cast<size_t>(hi_)].dir && folderOpen(hi_)) {
        setFolderOpen(hi_, false);
      } else {
        const uint16_t depth = rows_[static_cast<size_t>(hi_)].depth;
        for (int32_t i = hi_ - 1; i >= 0 && depth > 0; --i)
          if (rows_[static_cast<size_t>(i)].dir && rows_[static_cast<size_t>(i)].depth + 1 == depth) {
            move(i);
            break;
          }
      }
      return true;
    default: break;
  }
  if ((e.key == ui::key::kHome || e.key == ui::key::kEnd) && (m & ui::mod::kCtrl)) {
    move(e.key == ui::key::kHome ? 0 : n - 1);
    return true;
  }
  bool changed = false;
  if (tree() && buf_.handleKey(e, tree()->clipboard(), changed)) {
    listKeys_ = false;
    if (changed) submit();
    else markDirty();
    return true;
  }
  return true;  // printable keys come as text; nothing reaches the arrangement behind
}

bool SamplePicker::onText(const ui::TextEvent& e) {
  const std::string before = buf_.text();
  buf_.insert(e.text());
  listKeys_ = false;
  if (buf_.text() != before) {
    markDirty();  // the field now; the rows when the search delivers
    submit();
  }
  return true;
}

ui::InfoText SamplePicker::info() const {
  // BR.X: what Enter does, by mode.
  std::string enter = opt_.onChoose ? "Enter chooses it" + (opt_.chooseText.empty() ? std::string() : " (" + opt_.chooseText + ")")
                      : opt_.where  ? std::string("Enter places it on the lane under the pointer")
                                    : std::string("Enter places it on the selected track at the insert marker");
  infoBody_ = (tip_.empty() ? std::string() : tip_ + "\n\n") +
              "The left column chooses All (one list, best match first), a place (its folders) or a collection. Type to search "
              "it: in a place the folders with a match stay, and one found by its name keeps everything in it. A click plays a sample "
              "(again: stops it) or opens a folder, Up / Down choose and play, Right / Left open and close folders, " +
              enter + " (a double-click too, or drag it onto a lane). Tab or Esc closes. Drag the right or bottom edge "
              "to make the picker wider or taller.";
  return {"Sample picker", infoBody_};
}

bool SamplePicker::sortInert() const noexcept { return blank(buf_.text()); }

SampleSort SamplePicker::shownSort() const noexcept { return sortInert() ? SampleSort::MostUsed : sort(); }

// ---- painting -------------------------------------------------------------------------------------------------------

void SamplePicker::onFrame(double now) { menu_parts::openFrame(*this, openAt_, now); }

void SamplePicker::finishOpening() noexcept { openAt_ = menu_parts::kOpenDone; }

float SamplePicker::openProgress() const noexcept { return menu_parts::openProgress(openAt_, tree()); }

void SamplePicker::paint(ui::PaintContext& ctx) {
  const uint32_t first = menu_parts::openPaintBegin(*this, ctx, openAt_);
  if (ctx.res.theme == nullptr) return;
  paintMenu(ctx);
  menu_parts::openPaintEnd(*this, ctx, openAt_, first);
}

void SamplePicker::paintMenu(ui::PaintContext& ctx) {
  const ui::Theme* th = ctx.res.theme;
  const ui::ThemeFonts* f = ctx.res.uiFonts;
  const auto& F = th->face;
  const IRect r = rect();
  const Metrics m = metrics();
  const ui::Rect rr0 = r.toRect();
  const menu_parts::PanelMetrics pm = menu_parts::panel(ctx, r);
  // The header's hairline: the face's track colour (quiet), as the node menu's.
  const float hy = static_cast<float>(r.y + m.header);
  ctx.dl.addHLine(rr0.x0 + pm.rad, rr0.x1 - pm.rad, hy, F.track, pm.hair);
  if (f == nullptr || ctx.res.text == nullptr) return;
  ui::TextSystem& ts = *ctx.res.text;

  // Header: the title (small caps, quiet), the search field, the sort choice.
  paint::text(ctx, f->small, IRect{r.x, r.y, m.titleW, m.header}, "SAMPLES", F.ink, ui::TextAlign::Left, m.pad + ctx.scale.px(8), m.pad / 2);
  const IRect sortA = sortRect(SampleSort::Relevance), sortB = sortRect(SampleSort::MostUsed);
  {
    const int32_t fx = r.x + m.titleW + ctx.scale.px(6);
    const IRect field{fx, r.y + ctx.scale.px(6), sortA.x - m.pad - ctx.scale.px(6) - fx, m.header - ctx.scale.px(12)};
    menu_parts::searchField(ctx, field, buf_, "Search samples: kick, snare 808, vox \xE2\x80\xA6");
  }
  {
    // One pill, the chosen half lit (the highlighted row's glow and accent).
    const IRect both{sortA.x, sortA.y, sortB.right() - sortA.x, sortA.h};
    const float rad = static_cast<float>(both.h) * 0.5f;
    // BR.X: what the list shows (with no text, Most used, quiet: nothing to switch).
    const float quiet = sortInert() ? 0.45f : 1.0f;
    ctx.dl.addRoundedRectStroke(both.toRect(), rad, ui::mulAlpha(F.frame, 0.8f * quiet), pm.hair);
    const SampleSort cur = shownSort();
    for (const SampleSort s : {SampleSort::Relevance, SampleSort::MostUsed}) {
      const IRect sr = sortRect(s);
      const bool on = s == cur;
      if (on) {
        const IRect in{sr.x + ctx.scale.px(2), sr.y + ctx.scale.px(2), sr.w - ctx.scale.px(4), sr.h - ctx.scale.px(4)};
        ctx.dl.addRoundedRectFilled(in.toRect(), static_cast<float>(in.h) * 0.5f, ui::setAlpha(F.glow, 0.16f * quiet));
        ctx.dl.addRoundedRectStroke(in.toRect(), static_cast<float>(in.h) * 0.5f, ui::setAlpha(F.signal, 0.28f * quiet), pm.hair);
      }
      const Rgba ink = on ? ui::lerp(F.text, F.signal, 0.25f) : F.ink;
      paint::text(ctx, f->small, sr, kSortNames[static_cast<size_t>(s)], sortInert() ? ui::mulAlpha(ink, 0.55f) : ink,
                  ui::TextAlign::Center);
    }
  }

  // The list: only the rows in view are shaped.
  const IRect l = listRect();
  ctx.dl.pushClip(l.toRect());
  const int32_t firstRow = m.rowH > 0 ? std::max(0, (scroll_ - m.pad / 2) / m.rowH) : 0;
  cut_.assign(rows_.size(), 0);
  const int32_t playing = auditioned();
  for (int32_t i = firstRow; i < static_cast<int32_t>(rows_.size()); ++i) {
    const IRect rr = rowRect(i);
    if (rr.y > l.bottom()) break;
    const bool hi = i == hi_;
    if (hi) menu_parts::rowHighlight(ctx, menu_parts::rowCell(ctx, rr));
    const Rgba ink = hi ? ui::lerp(F.text, F.signal, 0.25f) : F.text;
    // SP.2: the name first. The secondary text (folder, length, tempo, key, uses: quiet, right-aligned) takes what the
    // name leaves (cut, or gone below 48 px); a name wider than the row is shortened in the middle (tooltip: whole).
    const Row& row = rows_[static_cast<size_t>(i)];
    // BR17.D: the tree's indent; a folder's triangle (open: down) before its name.
    const int32_t indent = static_cast<int32_t>(row.depth) * ctx.scale.px(kIndent) + (treeShown() ? ctx.scale.px(12) : 0);
    const int32_t padL = m.pad + ctx.scale.px(10) + indent, padR = m.pad + ctx.scale.px(10), gapW = ctx.scale.px(12);
    const int32_t avail = rr.w - padL - padR;
    if (row.dir) {
      const float cx = static_cast<float>(rr.x + padL - ctx.scale.px(8)), cy = static_cast<float>(rr.y) + static_cast<float>(rr.h) * 0.5f;
      const float a = static_cast<float>(ctx.scale.px(3));
      if (folderOpen(i)) ctx.dl.addTriangleFilled({cx - a, cy - a * 0.6f}, {cx + a, cy - a * 0.6f}, {cx, cy + a * 0.8f}, F.ink);
      else ctx.dl.addTriangleFilled({cx - a * 0.6f, cy - a}, {cx + a * 0.8f, cy}, {cx - a * 0.6f, cy + a}, F.ink);
      (void)paint::text(ctx, f->body, IRect{rr.x + padL, rr.y, std::max(0, avail), rr.h}, index_->dirName(row.entry), ink,
                        ui::TextAlign::Left, 0, 0);
      continue;
    }
    const std::string_view name = index_->stem(row.entry);
    const int32_t nameW = ts.measure(f->body, name);
    const std::string detail = rowDetail(i);
    int32_t detailW = detail.empty() ? 0 : std::min(ts.measure(f->small, detail), std::max(0, avail - nameW - gapW));
    if (detailW < ctx.scale.px(48)) detailW = 0;
    if (detailW > 0)
      paint::text(ctx, f->small, IRect{rr.right() - padR - detailW, rr.y, detailW, rr.h}, detail,
                  hi ? ui::lerp(F.ink, F.signal, 0.35f) : F.ink, ui::TextAlign::Right, 0, 0);
    const int32_t nameAvail = avail - (detailW > 0 ? detailW + gapW : 0);
    if (nameW > nameAvail) {
      cut_[static_cast<size_t>(i)] = 1;
      (void)paint::text(ctx, f->body, IRect{rr.x + padL, rr.y, nameAvail, rr.h}, middleEllipsis(ts, f->body, name, nameAvail), ink,
                        ui::TextAlign::Left, 0, 0);
    } else {
      (void)paint::text(ctx, f->body, IRect{rr.x + padL, rr.y, nameAvail, rr.h}, name, ink, ui::TextAlign::Left, 0, 0);
    }
    if (i == playing) {  // the auditioned row: a small mark at its left edge
      const float cy = static_cast<float>(rr.y) + static_cast<float>(rr.h) * 0.5f, x = static_cast<float>(rr.x + m.pad);
      const float a = static_cast<float>(ctx.scale.px(3));
      ctx.dl.addTriangleFilled({x, cy - a}, {x + a * 1.5f, cy}, {x, cy + a}, F.signal);
    }
  }
  if (rows_.empty()) {
    const char* msg = !index_ || index_->entryCount() == 0 ? "No sample folders yet: add one in the browser (Places)"
                      : !result_                           ? ""  // the first result is on its way
                      : blank(buf_.text())                 ? "No samples in the library's folders"
                                                           : "No match";
    paint::text(ctx, f->body, IRect{l.x, l.y + m.pad, l.w, m.rowH}, msg, F.ink, ui::TextAlign::Left, m.pad + ctx.scale.px(10), m.pad);
  }
  ctx.dl.popClip();
  menu_parts::scrollThumb(ctx, l, scroll_, contentHeight());
  {  // SP.2: the resize corner's grip (a triangle of dots)
    const float d = static_cast<float>(std::max(1, ctx.scale.px(2))), st = static_cast<float>(ctx.scale.px(4));
    const float x1 = static_cast<float>(r.right() - ctx.scale.px(3)) - d, y1 = static_cast<float>(r.bottom() - ctx.scale.px(3)) - d;
    for (int i = 0; i < 3; ++i)
      for (int j = 0; i + j < 3; ++j) {
        const float x = x1 - st * static_cast<float>(i), y = y1 - st * static_cast<float>(j);
        ctx.dl.addRectFilled({x, y, x + d, y + d}, ui::mulAlpha(F.ink, 0.7f));
      }
  }
}

SamplePicker* openSamplePicker(ui::Widget& from, Vec2 at, ViewContext& ctx, SamplePickerOptions options) {
  ui::OverlayLayer* layer = ui::OverlayLayer::of(from);
  if (layer == nullptr) return nullptr;
  ui::OverlayOptions o;
  const int32_t g = from.tree() != nullptr ? from.tree()->uiScale().px(SamplePicker::kPointerGap) : static_cast<int32_t>(SamplePicker::kPointerGap);
  o.anchor = ui::OverlayLayer::anchorRect(from, {static_cast<int32_t>(std::lround(at.x)) - g, static_cast<int32_t>(std::lround(at.y)) + g, 2 * g, 0});
  o.placement = ui::Placement::Right;
  o.takeFocus = true;
  // Closed for any reason (Esc, a placement, a press outside): the audition stops.
  o.onClosed = [&ctx, onClosed = std::move(options.onClosed)] {
    if (PreviewPort* p = ctx.library().preview(); p && p->playing()) p->stop();
    if (onClosed) onClosed();
  };
  options.onClosed = nullptr;
  auto menu = std::make_unique<SamplePicker>(ctx, std::move(options));
  return &static_cast<SamplePicker&>(layer->open(std::move(menu), std::move(o)));
}

}  // namespace pq::views
