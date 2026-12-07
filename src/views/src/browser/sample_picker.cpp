// The sample picker (SP.1): pq/views/browser/sample_picker.h.

#include "pq/views/browser/sample_picker.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

#include "../common/menu_parts.h"
#include "../common/paint.h"
#include "pq/library/index.h"
#include "pq/library/usage.h"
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
    if ((bits & view_change::kLibrary) && ctx_.library().index() != searchIndex_) submit();  // the indexer published
  });
  submit();
}

SamplePicker::~SamplePicker() = default;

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
  library::SearchQuery q;
  q.text = buf_.text();
  q.filter.kinds = 1u << static_cast<uint32_t>(library::ItemKind::Sample);
  ticket_ = searcher_->submit(searchIndex_, searchTags_, std::move(q));
}

void SamplePicker::waitForSearch() {
  if (ticket_ == 0) return;
  if (auto r = searcher_->waitFor(ticket_, std::chrono::seconds(10)); r && r->ticket == ticket_) apply(std::move(r));
}

void SamplePicker::apply(std::shared_ptr<const library::SearchResult> r) {
  if (!r || r->index != searchIndex_ || closing_ || r == result_) return;
  // The same text over a new index (the indexer published): keep the highlighted sample and the scroll.
  const bool keep = result_ != nullptr && index_ != nullptr && index_ != searchIndex_ && result_->query.text == r->query.text;
  std::string kept;
  if (keep && hi_ >= 0 && hi_ < static_cast<int32_t>(rows_.size())) kept = index_->path(rows_[static_cast<size_t>(hi_)].entry);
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
    if (blank(result_->query.text)) {
      // No text: the most-used samples, then the rest in the index's order (the browser's).
      std::vector<uint32_t> listed;
      for (const library::UsageStore::Used& u : lib.usedSamples(index_)) {
        if (rows_.size() >= kMaxRows) break;
        if (ix.kind(u.entry) != library::ItemKind::Sample) continue;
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
  if (keepPath != nullptr && keptRow >= 0 && !rows_.empty()) {
    int32_t row = std::min(keptRow, static_cast<int32_t>(rows_.size()) - 1);
    if (!keepPath->empty())
      for (size_t i = 0; i < rows_.size(); ++i)
        if (index_->path(rows_[i].entry) == *keepPath) {
          row = static_cast<int32_t>(i);
          break;
        }
    hi_ = row;
    // The highlighted row where it was on screen (the rows above it may have changed).
    scroll_ = std::clamp(keptScroll + (row - keptRow) * metrics().rowH, 0, std::max(0, contentHeight() - listRect().h));
    ensureVisible(row);
  }
  markDirty();
}

std::string SamplePicker::rowName(int32_t row) const {
  if (row < 0 || row >= static_cast<int32_t>(rows_.size()) || !index_) return {};
  return std::string(index_->name(rows_[static_cast<size_t>(row)].entry));
}

std::string SamplePicker::rowDetail(int32_t row) const {
  if (row < 0 || row >= static_cast<int32_t>(rows_.size()) || !index_) return {};
  const library::Index& ix = *index_;
  const Row& r = rows_[static_cast<size_t>(row)];
  const uint32_t d = ix.entries.dir[r.entry];
  // Its folder: the place, then the path below it.
  std::string s = ix.places[ix.dirs.place[d]].name;
  if (std::string rel = ix.dirRelPath(d); !rel.empty()) {
    std::replace(rel.begin(), rel.end(), '\\', '/');
    s += (s.empty() ? "" : " / ") + rel;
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
  return {std::min(s.px(kWidth), std::max(s.px(380), viewport.w - margin)), std::min(s.px(kHeight), std::max(s.px(300), viewport.h - margin))};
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
  return {r.x + 1, r.y + m.header, std::max(0, r.w - 2), std::max(0, r.h - m.header - 1)};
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

// As the browser's selection does: the head loads now; with the preview on it plays.
void SamplePicker::audition(int32_t row) {
  if (row < 0 || row >= static_cast<int32_t>(rows_.size()) || !index_) return;
  Library& lib = ctx_.library();
  PreviewPort* port = lib.preview();
  if (!port) return;
  const uint32_t e = rows_[static_cast<size_t>(row)].entry;
  port->select(index_->path(e));
  if (lib.previewSettings().on) (void)lib.playPreview(*index_, e, 0.0);
}

bool SamplePicker::choose() {
  if (hi_ < 0 || hi_ >= static_cast<int32_t>(rows_.size()) || closing_ || !index_) return false;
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
      // BR.X: hover highlights, it does not audition (sweeping across the list would play every row); after the keys
      // moved the highlight, only a real move of the pointer takes it (a nudge leaves the keyboard's choice).
      pointer_ = e.pos;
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
      for (const SampleSort s : {SampleSort::Relevance, SampleSort::MostUsed})
        if (sortRect(s).contains(e.pos)) {
          if (!sortInert()) setSort(s);
          return true;
        }
      if (const int32_t r = rowAt(e.pos); r >= 0) {
        setHighlighted(r);
        (void)choose();
      }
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

bool SamplePicker::onKey(const ui::KeyEvent& e) {
  if (!e.down) return true;  // releases stay here (the arrangement behind must not see a lone Tab release as its own)
  const ui::Mods m = e.mods & ui::mod::kChordMask;
  const int32_t n = static_cast<int32_t>(rows_.size());
  const int32_t page = std::max(1, listRect().h / std::max(1, metrics().rowH) - 1);
  auto move = [&](int32_t to) {
    if (n <= 0) return;
    hoverArmed_ = false;  // (a small move of the mouse now does not take the highlight back)
    armAt_ = pointer_;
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
    case ui::key::kTab:  // the node menu's Tab cycles its tabs; here the two orders (not on auto-repeat: holding the Tab
                         // that opened the picker must not flip it; not with no text: BR.X)
      if (!e.repeat && !sortInert()) setSort(sort() == SampleSort::Relevance ? SampleSort::MostUsed : SampleSort::Relevance);
      return true;
    default: break;
  }
  if ((e.key == ui::key::kHome || e.key == ui::key::kEnd) && (m & ui::mod::kCtrl)) {
    move(e.key == ui::key::kHome ? 0 : n - 1);
    return true;
  }
  bool changed = false;
  if (tree() && buf_.handleKey(e, tree()->clipboard(), changed)) {
    if (changed) submit();
    else markDirty();
    return true;
  }
  return true;  // printable keys come as text; nothing reaches the arrangement behind
}

bool SamplePicker::onText(const ui::TextEvent& e) {
  const std::string before = buf_.text();
  buf_.insert(e.text());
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
  infoBody_ = "Type to search the library's samples. Up / Down choose and play the sample, " + enter +
              ", Tab switches Relevance / Most used (with search text), Esc closes.";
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
      const Rgba ink = on ? ui::lerp(th->text.primary, F.signal, 0.25f) : F.ink;
      paint::text(ctx, f->small, sr, kSortNames[static_cast<size_t>(s)], sortInert() ? ui::mulAlpha(ink, 0.55f) : ink,
                  ui::TextAlign::Center);
    }
  }

  // The list: only the rows in view are shaped.
  const IRect l = listRect();
  ctx.dl.pushClip(l.toRect());
  const int32_t firstRow = m.rowH > 0 ? std::max(0, (scroll_ - m.pad / 2) / m.rowH) : 0;
  for (int32_t i = firstRow; i < static_cast<int32_t>(rows_.size()); ++i) {
    const IRect rr = rowRect(i);
    if (rr.y > l.bottom()) break;
    const bool hi = i == hi_;
    if (hi) menu_parts::rowHighlight(ctx, menu_parts::rowCell(ctx, rr));
    const Rgba ink = hi ? ui::lerp(th->text.primary, F.signal, 0.25f) : th->text.primary;
    // The secondary text (folder, length, tempo, key, uses): quiet, right-aligned, at most 3/5 of the row.
    const std::string detail = rowDetail(i);
    int32_t detailW = 0;
    if (!detail.empty()) {
      detailW = std::min(ts.measure(f->small, detail), rr.w * 3 / 5);
      paint::text(ctx, f->small, IRect{rr.right() - m.pad - ctx.scale.px(10) - detailW, rr.y, detailW, rr.h}, detail,
                  hi ? ui::lerp(F.ink, F.signal, 0.35f) : F.ink, ui::TextAlign::Right, 0, 0);
      detailW += ctx.scale.px(12);
    }
    const std::string_view name = index_->stem(rows_[static_cast<size_t>(i)].entry);
    (void)paint::text(ctx, f->body, rr, name, ink, ui::TextAlign::Left, m.pad + ctx.scale.px(10), m.pad + ctx.scale.px(10) + detailW);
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
