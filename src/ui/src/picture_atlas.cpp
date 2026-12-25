#include "pq/ui/picture_atlas.h"

#include <algorithm>

namespace pq::ui {
namespace {
constexpr uint32_t up(uint32_t v, uint32_t to) noexcept { return (v + to - 1) / to * to; }
// Shelf heights: few of them, so pictures of nearly one height share shelves (at most a quarter taller than asked for, or 8 texels).
uint32_t heightClass(uint32_t h) noexcept {
  h = up(std::max(h, 1u), kPictureAlign);
  if (h <= 64) return h;
  uint32_t step = 16;
  while (step * 8 < h) step *= 2;
  return up(h, step);
}
}  // namespace

PictureAtlas::PictureAtlas(uint32_t maxPages, uint32_t pageSize, uint32_t scratchSize)
    : maxPages_(std::clamp(maxPages, 1u, kMaxPicturePages)), pageSize_(pageSize), scratchSize_(scratchSize) {
  masters_.reset(scratchSize_, scratchSize_);
}

size_t PictureAtlas::pageBytes() const noexcept {
  size_t n = 0;
  for (uint32_t k = 0; k < kPictureLevels; ++k) n += size_t(pageSize_ >> k) * (pageSize_ >> k) * 4;
  return n;
}

bool PictureAtlas::placeIn(uint32_t page, uint32_t w, uint32_t h, bool taller, Slot& at, uint32_t& shelf) {
  Page& p = pages_[page];
  const uint32_t needW = w + kPictureAlign, needH = std::min(heightClass(h), maxSide()) + kPictureAlign;
  auto take = [&](uint32_t s) {
    Shelf& sh = p.shelves[s];
    for (size_t i = 0; i < sh.free.size(); ++i) {
      Span& f = sh.free[i];
      if (f.w < needW) continue;
      at = {page, f.x, sh.y, w, h};
      shelf = s;
      f.x += needW, f.w -= needW;
      if (f.w == 0) sh.free.erase(sh.free.begin() + static_cast<ptrdiff_t>(i));
      ++p.live;
      return true;
    }
    return false;
  };
  for (uint32_t s = 0; s < p.shelves.size(); ++s)
    if (taller ? p.shelves[s].h > needH && p.shelves[s].h <= 2 * needH : p.shelves[s].h == needH)
      if (take(s)) return true;
  if (taller || p.nextY + needH > pageSize_) return false;
  p.shelves.push_back({p.nextY, needH, {{kPictureAlign, pageSize_ - kPictureAlign}}});
  p.nextY += needH;
  return take(static_cast<uint32_t>(p.shelves.size()) - 1);
}

bool PictureAtlas::place(uint32_t w, uint32_t h, Slot& at, uint32_t& shelf) {
  for (const bool taller : {false, true}) {
    for (uint32_t p = 0; p < pages_.size(); ++p)
      if (placeIn(p, w, h, taller, at, shelf)) return true;
    if (!taller && pages_.size() < maxPages_) {
      pages_.emplace_back();
      return placeIn(static_cast<uint32_t>(pages_.size()) - 1, w, h, false, at, shelf);
    }
  }
  return false;
}

bool PictureAtlas::evict() {
  order_.clear();
  for (uint32_t i = 0; i < slots_.size(); ++i)
    if (slots_[i].used && slots_[i].stamp < frame_) order_.push_back(i);
  if (order_.empty()) return false;
  const size_t n = (order_.size() + 3) / 4;
  std::nth_element(order_.begin(), order_.begin() + static_cast<ptrdiff_t>(n - 1), order_.end(),
                   [&](uint32_t a, uint32_t b) { return slots_[a].stamp != slots_[b].stamp ? slots_[a].stamp < slots_[b].stamp : a < b; });
  for (size_t i = 0; i < n; ++i) release({order_[i], slots_[order_[i]].generation});  // (not of this frame: given back at once)
  stats_.evictions += n;
  return true;
}

PictureAtlas::Picture PictureAtlas::allocate(uint32_t w, uint32_t h) {
  w = up(std::max(w, 1u), kPictureAlign), h = up(std::max(h, 1u), kPictureAlign);
  Slot at;
  uint32_t shelf = 0;
  bool ok = w <= maxSide() && h <= maxSide();
  while (ok && !place(w, h, at, shelf)) ok = evict();
  if (!ok) {
    ++stats_.failures;
    return {};
  }
  uint32_t i;
  if (freeSlots_.empty()) {
    i = static_cast<uint32_t>(slots_.size());
    slots_.emplace_back();
  } else {
    i = freeSlots_.back();
    freeSlots_.pop_back();
  }
  Entry& e = slots_[i];
  e.at = at, e.shelf = shelf, e.stamp = frame_, e.used = true;
  ++stats_.live;
  return {i, e.generation};
}

void PictureAtlas::release(Picture p) noexcept {
  if (!valid(p)) return;
  Entry& e = slots_[p.index];
  e.used = false;
  ++e.generation;
  --stats_.live;
  // Jobs of this frame that would still write it.
  std::erase_if(stores_, [&](const Store& s) { return s.slot == p.index; });
  std::erase_if(moves_, [&](const Move& m) { return m.slot == p.index; });
  // Used this frame, perhaps read by a move or already drawn from: nothing may be written there before the frame's jobs are done.
  if (e.stamp == frame_)
    released_.push_back(p.index);
  else
    giveBack(p.index);
}

void PictureAtlas::giveBack(uint32_t index) noexcept {
  const Entry& e = slots_[index];
  freeSlots_.push_back(index);
  Page& pg = pages_[e.at.page];
  if (--pg.live == 0) {  // nothing on it: free to be divided anew
    pg.shelves.clear();
    pg.nextY = kPictureAlign;
    return;
  }
  std::vector<Span>& f = pg.shelves[e.shelf].free;
  const Span s{e.at.x, e.at.w + kPictureAlign};
  auto it = std::lower_bound(f.begin(), f.end(), s.x, [](const Span& a, uint32_t x) { return a.x < x; });
  it = f.insert(it, s);
  if (it + 1 != f.end() && it->x + it->w == (it + 1)->x) {
    it->w += (it + 1)->w;
    it = f.erase(it + 1) - 1;
  }
  if (it != f.begin() && (it - 1)->x + (it - 1)->w == it->x) {
    (it - 1)->w += it->w;
    f.erase(it);
  }
}

// In whole texels of the smallest level copied. A picture nearly as wide as the scratch may round up beyond it: cut there (nothing is drawn
// beyond w and h, and its slot was cleared).
bool PictureAtlas::scratchPlace(uint32_t w, uint32_t h, uint32_t level, uint32_t& x, uint32_t& y) const noexcept {
  const uint32_t a = kPictureAlign << level;
  x = up(sx_, a), y = up(sy_, a);
  if (x + w > scratchSize_ && x > 0) x = 0, y = up(sb_, a);
  return a <= scratchSize_ && x + w <= scratchSize_ && y + h <= scratchSize_;
}

PictureAtlas::Picture PictureAtlas::draw(const DrawList& recording, uint32_t w, uint32_t h, uint32_t level) {
  if (closed_) return {};
  uint32_t x = 0, y = 0;
  if (!scratchPlace(w, h, level, x, y)) {
    scratchFull_ = true;
    return {};
  }
  const uint32_t cell = 1u << level, a = kPictureAlign << level;
  const Picture p = allocate(up(w, cell) >> level, up(h, cell) >> level);
  if (!valid(p)) return {};
  const Slot at = slots_[p.index].at;
  const uint32_t mw = std::min(up(w, a), scratchSize_ - x), mh = std::min(up(h, a), scratchSize_ - y);
  sx_ = x + mw, sy_ = y, sb_ = std::max(sb_, y + mh);
  masters_.pushClip({static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + w), static_cast<float>(y + h)});
  masters_.appendTransformed(recording, {static_cast<float>(x), static_cast<float>(y)}, 1.0f);
  masters_.popClip();
  stores_.push_back({x, y, mw, mh, level, p.index, at});
  ++stats_.draws;
  return p;
}

PictureAtlas::Picture PictureAtlas::shrink(Picture from, uint32_t by) {
  if (!valid(from) || by == 0 || by >= kPictureLevels) return {};
  touch(from);
  const Slot s = slots_[from.index].at;
  for (const Store& st : stores_)
    if (st.slot == from.index) return {};
  for (const Move& m : moves_)
    if (m.slot == from.index) return {};
  const uint32_t cell = 1u << by;
  const Picture p = allocate(up(s.w, cell) >> by, up(s.h, cell) >> by);
  if (!valid(p)) return {};
  moves_.push_back({s, by, p.index, slots_[p.index].at});
  ++stats_.shrinks;
  return p;
}

void PictureAtlas::close() noexcept {
  closed_ = true;
  for (Entry& e : slots_)
    if (e.used) e.used = false, ++e.generation;
  stats_.live = 0;
  released_.clear();
  clearJobs();
}

void PictureAtlas::clearJobs() noexcept {
  stores_.clear(), moves_.clear();
  for (const uint32_t i : released_) giveBack(i);
  released_.clear();
  masters_.reset(scratchSize_, scratchSize_);
  sx_ = sy_ = sb_ = 0;
  scratchFull_ = false;
}

}  // namespace pq::ui
