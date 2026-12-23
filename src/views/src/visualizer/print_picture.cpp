#include "print_picture.h"

#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <cmath>

#include "pq/ui/renderer.h"

namespace pq::views::visualizer {

using dsp::PrintStore;

namespace {

constexpr float kDimGainDb = -14.0f;  // a source while another one's name is hovered: quieter, so the other shows through

const float* gainTable(bool dimmed) {
  static const AlignedBuffer<float> tables = [] {
    AlignedBuffer<float> t(2 * size_t{kRows});
    std::fill_n(t.data(), kRows, 1.0f);
    std::fill_n(t.data() + kRows, kRows, std::pow(10.0f, 0.1f * kDimGainDb));
    return t;
  }();
  return tables.data() + (dimmed ? kRows : 0);
}

// out[r] *= dim, and what it lies between then, in steps of 0.5 dB.
void bounds(float dim, float* out, int8_t& lo, int8_t& hi) noexcept {
  const __m256 k = _mm256_set1_ps(dim);
  __m256 most = _mm256_setzero_ps(), few = _mm256_set1_ps(1e30f);
  for (uint32_t r = 0; r < kRows; r += 8) {
    const __m256 v = _mm256_mul_ps(_mm256_load_ps(out + r), k);
    _mm256_store_ps(out + r, v);
    most = _mm256_max_ps(most, v), few = _mm256_min_ps(few, v);
  }
  alignas(32) float a[8], b[8];
  _mm256_store_ps(a, few), _mm256_store_ps(b, most);
  const auto steps = [](float power) { return 20.0f * std::log10(std::max(power, 1e-12f)); };  // (10 a decade, 2 a dB)
  lo = static_cast<int8_t>(std::clamp(std::floor(steps(*std::min_element(a, a + 8))), -127.0f, 127.0f));
  hi = static_cast<int8_t>(std::clamp(std::ceil(steps(*std::max_element(b, b + 8))), -127.0f, 127.0f));
}

}  // namespace

bool gainThen(const PrintedGains* log, uint32_t revision, const RowGain*& out) noexcept {
  out = nullptr;
  if (log == nullptr || log->empty()) return true;
  const auto at = std::upper_bound(log->begin(), log->end(), revision, [](uint32_t r, const PrintedGain& g) { return r < g.revision; });
  if (at == log->begin()) return false;
  out = std::prev(at)->gain.get();
  return true;
}

void PrintPicture::makeColours(Shown& s) const {
  for (uint32_t set = 0; set < 2; ++set)
    for (uint32_t g = 0; g < kRowGroups; ++g) {
      const Rgbf v = rgbOf(shade(rampAt(s.source.colour, (static_cast<float>(g) + 0.5f) / static_cast<float>(kRowGroups)), set == 1, s.source.dimmed));
      float* out = s.colour.data() + 4 * (static_cast<size_t>(set) * kRowGroups + g);
      out[0] = 255.0f * v.r, out[1] = 255.0f * v.g, out[2] = 255.0f * v.b, out[3] = 0.0f;
    }
  s.ratios.clear();
  s.patch = 0;
  s.gain = gainTable(s.source.dimmed);
  s.steps = s.source.dimmed ? static_cast<int8_t>(2.0f * kDimGainDb) : int8_t{0};
}

void PrintPicture::setSources(std::span<const Source> sources) {
  sources = sources.first(std::min<size_t>(sources.size(), 64));
  bool same = sources.size() == shown_.size();
  uint64_t outdated = 0;
  for (size_t i = 0; i < sources.size() && same; ++i) {
    const Source &was = shown_[i].source, &is = sources[i];
    if (was.revision != is.revision) outdated |= uint64_t{1} << i;
    same = was.number == is.number && was.colour == is.colour && was.dimmed == is.dimmed;
  }
  if (same) {
    // An edit: only the columns that showed the source as it was until now look different (while a knob is dragged there
    // are none left after the first step), and those its paint EQ now does something else to.
    for (size_t i = 0; i < sources.size(); ++i) {
      Shown& s = shown_[i];
      s.source.revision = sources[i].revision;
      if (s.source.then != sources[i].then) {  // (what the columns there are were printed with stays what it was)
        s.source.then = sources[i].then;
        s.ratios.clear();
      }
      if (s.source.now == sources[i].now) continue;
      const TickSpan span = differs(s.source.now.get(), sources[i].now.get());
      s.source.now = sources[i].now;
      s.ratios.clear();
      renew(i, span);
    }
    if (outdated != 0)
      for (Column& c : ring_)
        if ((c.current & outdated) != 0) c.looks = 0;
    return;
  }
  if (sources.size() != shown_.size()) shown_.resize(sources.size());
  for (size_t i = 0; i < sources.size(); ++i) {
    const bool colours = shown_[i].gain == nullptr || shown_[i].source.colour != sources[i].colour || shown_[i].source.dimmed != sources[i].dimmed;
    shown_[i].source = sources[i];
    shown_[i].ratios.clear();
    if (colours) makeColours(shown_[i]);
  }
  ++looks_;
}

void PrintPicture::setAll(RowGainPtr now) {
  if (now == all_) return;
  const TickSpan span = differs(all_.get(), now.get());
  all_ = std::move(now);
  if (all_ == nullptr) {
    mixLevels_ = {}, mixColours_ = {};
    for (Column& c : ring_) c.mixed = false;
  }
  if (span.empty() || level_ < 0) return;
  const double node = nodeTicks();
  for (Column& c : ring_) {
    if (c.sound == 0 || c.node < 0 || !span.overlaps(static_cast<double>(c.node) * node, static_cast<double>(c.node + 1) * node)) continue;
    if (c.mixed) c.lit = false;
    else c.looks = 0;
  }
}

void PrintPicture::keepHeights(bool on) {
  if (std::exchange(high_, on) == on || !on) return;  // (off: what is there stays for the next time)
  if (heights_.size() != ring_.size() * kRows) {
    heights_.assign(ring_.size() * kRows, 0);
    for (Column& c : ring_) c.high = false;
  }
  for (Column& c : ring_) {
    if (c.high) continue;
    if (c.mixed) c.lit = false;
    else c.looks = 0;
  }
}

// Source `i` looks different in `span`: the columns that show something of it there are composed again.
void PrintPicture::renew(size_t i, const TickSpan& span) noexcept {
  if (span.empty() || level_ < 0) return;
  const double node = nodeTicks();
  for (Column& c : ring_)
    if ((c.sound >> i & 1u) != 0 && c.node >= 0 && span.overlaps(static_cast<double>(c.node) * node, static_cast<double>(c.node + 1) * node)) c.looks = 0;
}

uint32_t PrintPicture::partsAt(const PrintStore& store, const PrintStore::View& view, size_t i, int64_t column, PrintLayer& y, uint64_t& lost) {
  const Shown& s = shown_[i];
  if (level_ <= 0 || s.source.then == nullptr || s.source.then->size() < 2) return 0;
  const PrintedGains& log = *s.source.then;
  const int64_t width = PrintStore::span(static_cast<uint32_t>(level_)), c0 = column * width;
  // The EQs in it, by a revision each.
  constexpr size_t kMost = 8;
  struct Part {
    const RowGain* then;
    bool known;
    uint32_t revision;
  };
  std::array<Part, kMost> parts{};
  size_t n = 0;
  const auto partOf = [&](uint32_t revision) {
    const RowGain* then = nullptr;
    const bool known = gainThen(&log, revision, then);
    size_t k = 0;
    while (k < n && !(parts[k].then == then && parts[k].known == known)) ++k;
    if (k == n && n < kMost) parts[n++] = {then, known, revision};
    return std::min(k, kMost - 1);
  };
  uint32_t last = 0;
  for (int64_t c = c0; c < c0 + width; ++c)
    if (const uint32_t r = view.revision(s.source.number, c); r != 0 && r != last) (void)partOf(last = r);
  if (n < 2) return 0;
  if (parts_.size() < shown_.size() * kRows) parts_ = AlignedBuffer<uint8_t>(shown_.size() * kRows);
  if (partSums_.size() == 0) partSums_ = AlignedBuffer<float>(2 * size_t{kRows});
  float *sum = partSums_.data(), *part = sum + kRows;
  std::fill_n(sum, kRows, 0.0f);
  uint32_t cells = 0;
  view.blocks(s.source.number, c0, c0 + width, 0, [&](const PrintStore::Block& b) {  // (one: a coarse column lies in one chunk)
    if (!b.cells || static_cast<int>(b.level) >= level_) return;
    const int64_t each = PrintStore::span(b.level);
    const auto from = static_cast<uint32_t>((c0 - b.column) / each), to = static_cast<uint32_t>((c0 + width - b.column) / each);
    for (size_t k = 0; k < n; ++k) {
      std::fill_n(part, kRows, 0.0f);
      for (uint32_t c = from; c < to; ++c) {
        const uint32_t r = b.revisions[c].load(std::memory_order_acquire);
        if (r == 0 || partOf(r) != k) continue;
        const uint8_t* cell = b.levels + size_t{c} * kRows;
        for (uint32_t x = 0; x < kRows; ++x) part[x] += store.levelPower(cell[x]);
        cells += kRowGroups;
      }
      PrintLayer own = y;
      cells += gainAt(i, parts[k].revision, static_cast<double>(column) * nodeTicks(), static_cast<double>(column + 1) * nodeTicks(), own, lost);
      for (uint32_t x = 0; x < kRows; ++x) sum[x] += part[x] * own.gain[x];
    }
    uint8_t* out = parts_.data() + i * kRows;
    const float per = static_cast<float>(each) / static_cast<float>(width);
    for (uint32_t x = 0; x < kRows; ++x) {
      const float p = sum[x] * per;
      out[x] = p > 0.0f ? static_cast<uint8_t>(std::clamp(std::lround((10.0f * std::log10(p) - PrintStore::kDbFloor) / PrintStore::kDbStep) + 1L, 0L, 255L)) : uint8_t{0};
    }
    y.levels = out, y.gain = gainTable(false), y.gainLo = y.gainHi = 0;
  });
  return cells;
}

uint32_t PrintPicture::gainAt(size_t i, uint32_t revision, double t0, double t1, PrintLayer& y, uint64_t& lost) {
  Shown& s = shown_[i];
  const RowGain *now = s.source.now.get(), *then = nullptr;
  if (!gainThen(s.source.then.get(), revision, then) || now == then) return 0;
  const float dim = s.gain[0];
  auto r = std::find_if(s.ratios.begin(), s.ratios.end(), [&](const Shown::Ratio& x) { return x.then == then; });
  if (r == s.ratios.end()) {
    s.ratios.push_back({then, nullptr, 0, 0, 0});
    r = std::prev(s.ratios.end());
    if (ratio_.still(now, then)) {
      r->table = std::make_unique<AlignedBuffer<float>>(kRows);
      (void)ratio_.over(now, then, t0, t1, r->table->data(), &r->lost);
      bounds(dim, r->table->data(), r->lo, r->hi);
    }
  }
  if (r->table != nullptr) {
    y.gain = r->table->data(), y.gainLo = r->lo, y.gainHi = r->hi;
    lost |= r->lost;
    return 0;
  }
  float* const mine = moved_.data() + i * kRows;
  uint64_t gone = 0;
  const uint32_t cells = kRatioCells + ratio_.over(now, then, t0, t1, mine, &gone);
  lost |= gone;
  bounds(dim, mine, y.gainLo, y.gainHi);
  y.gain = mine;
  return cells;
}

float PrintPicture::changeDb(const Source& s, uint32_t revision, double t0, double t1, uint32_t row) {
  alignas(32) std::array<float, kRows> by;
  float factor = 1.0f;
  const RowGain* then = nullptr;
  if (gainThen(s.then.get(), revision, then) && s.now.get() != then) {
    (void)ratio_.over(s.now.get(), then, t0, t1, by.data());
    factor = by[row];
  }
  if (all_ != nullptr) {
    const float* all = all_->still();
    if (all == nullptr) (void)all_->over(t0, t1, by.data()), all = by.data();
    factor *= all[row];
  }
  return 10.0f * std::log10(std::max(factor, 1e-12f));
}

void PrintPicture::reset() {
  for (Column& c : ring_) c.node = -1;
}

void PrintPicture::drop() noexcept {
  if (texture_ != 0 && pool_ != nullptr) pool_->destroy(texture_);
  texture_ = 0;
}

PrintPicture::Change PrintPicture::sync(ui::TexturePool* pool, PrintStore& store, const Span& span, Look look, double nearFrom, double nearTo) {
  if (!(span.pxPerTick > 0.0) || !(span.x1 > span.x0)) return {};
  int level = 0;
  const double columnPx = static_cast<double>(PrintStore::kColumnTicks) * span.pxPerTick;
  while (level + 1 < static_cast<int>(PrintStore::kLevels) && columnPx * PrintStore::span(static_cast<uint32_t>(level)) < 0.5) ++level;
  if (level != level_) {
    level_ = level;
    reset();
  }
  const double node = nodeTicks();
  // One column more on each side: the filter reads half a column past the edges.
  const int64_t n0 = std::max<int64_t>(0, static_cast<int64_t>(std::floor(span.from / node)) - 1);
  const int64_t n1 = std::max(n0, static_cast<int64_t>(std::ceil(span.to() / node)) + 1);
  if (const size_t need = std::bit_ceil(static_cast<size_t>(std::max<int64_t>(n1 - n0 + kTile, 1024))); need > ring_.size()) {
    ring_.assign(need, Column{});
    if (high_) heights_.assign(need * kRows, 0);
  }
  if (pool != nullptr && pool->attached()) {
    if (pool_.get() != pool || texture_ == 0 || textureColumns_ != ring_.size()) {
      drop();
      pool_ = pool->share();
      textureColumns_ = static_cast<uint32_t>(ring_.size());
      if (auto t = pool->create(kRows, textureColumns_ + 2, ui::TextureFilter::Linear); t.ok()) texture_ = *t;
      reset();
    }
  } else if (pool_ != nullptr && !pool_->attached()) {
    texture_ = 0;
    pool_.reset();
  }
  if (all_ != nullptr && mixLevels_.size() != ring_.size() * kRows) {  // (a larger ring is empty)
    mixLevels_ = AlignedBuffer<uint16_t>(ring_.size() * kRows);
    mixColours_ = AlignedBuffer<uint32_t>(ring_.size() * kRows);
    for (Column& c : ring_) c.mixed = false;
  }
  if (texels_.size() == 0) texels_ = AlignedBuffer<uint32_t>(size_t{kTile} * kRows);

  const int64_t l0 = look == Look::Near ? static_cast<int64_t>(std::floor(nearFrom / node)) : look == Look::All ? n0 : 0;
  const int64_t l1 = look == Look::Near ? static_cast<int64_t>(std::ceil(nearTo / node)) + 1 : look == Look::All ? n1 : 0;
  if (look == Look::All) ++stats_.fullLooks;
  const uint32_t stamp = store.stamp();  // before anything is read
  const PrintStore::View view = store.view(look == Look::All);
  int64_t first = -1, last = -1;
  bool more = false;
  uint64_t recoloured = 0;
  // From the tile on that the last look had no time for: while something changes at every frame (a drag), all of the view
  // gets its turn.
  const int64_t begin = n0 & ~int64_t{kTile - 1}, tiles = (n1 - begin + kTile - 1) / kTile;
  const int64_t turned = look != Look::None && resume_ > begin && resume_ < n1 ? (resume_ - begin) / kTile : 0;
  if (look != Look::None) resume_ = -1;
  for (int64_t i = 0; i < tiles; ++i) {
    const int64_t t = begin + (i + turned) % tiles * kTile, a = std::max(t, n0), b = std::min(t + kTile, n1);
    uint64_t missing = 0, stale = 0, dull = 0;
    for (int64_t n = a; n < b; ++n) {
      const Column& c = at(n);
      if (c.node != n) missing |= uint64_t{1} << (n - t);
      else if (c.looks != looks_) stale |= uint64_t{1} << (n - t);
      else if (!c.lit) dull |= uint64_t{1} << (n - t);
    }
    if (const int64_t x = std::max(a, l0), y = std::min(b, l1); y > x) missing |= changedIn(view, x, y) << (x - t);
    uint64_t todo = missing;
    if ((stale | dull) == 0 || look == Look::None) {
      dull = 0;
    } else if (recoloured < kFrameCells) {
      todo |= stale;
    } else {
      dull = 0;
      if (!std::exchange(more, true)) resume_ = t;
    }
    dull &= ~todo;
    if ((todo | dull) == 0) continue;
    const uint32_t cells = todo != 0 ? compose(store, view, t, todo, stamp) : 0;
    if ((todo & stale) != 0) recoloured += cells;
    for (uint64_t m = dull; m != 0; m &= m - 1) {
      recoloured += light(t + std::countr_zero(m), static_cast<size_t>(std::countr_zero(m)));
      ++stats_.lit;
    }
    todo |= dull;
    if (texture_ != 0) upload(t, todo);
    const int64_t from = t + std::countr_zero(todo), to = t + 64 - std::countl_zero(todo);
    first = first < 0 ? from : std::min(first, from), last = std::max(last, to);
  }
  if (first < 0) return {0.0, 0.0, more};
  return {static_cast<double>(first) * node, static_cast<double>(last) * node, more};
}

// Which of the columns [first, last) (at most kTile, all of one tile) some source printed after they were composed: bit
// n − first. Columns that are not there yet do not matter.
uint64_t PrintPicture::changedIn(const PrintStore::View& view, int64_t first, int64_t last) const {
  uint32_t oldest = UINT32_MAX;
  for (int64_t n = first; n < last; ++n)
    if (at(n).node == n) oldest = std::min(oldest, at(n).stamp);
  if (oldest == UINT32_MAX) return 0;
  const auto shift = static_cast<uint32_t>(2 * level_);
  uint64_t out = 0;
  for (const Shown& s : shown_)
    view.blocks(s.source.number, first << shift, last << shift, static_cast<uint32_t>(level_), [&](const PrintStore::Block& b) {
      if (b.stamp <= oldest) return;
      const int64_t n0 = std::max(first, b.column >> shift), n1 = std::min(last, ((b.column + PrintStore::kChunkColumns - 1) >> shift) + 1);
      for (int64_t n = n0; n < n1; ++n)
        if (b.stamps[static_cast<size_t>(((n << shift) - b.column) >> (2 * b.level))].load(std::memory_order_acquire) > at(n).stamp)
          out |= uint64_t{1} << (n - first);
    });
  return out;
}

uint32_t PrintPicture::compose(const PrintStore& store, const PrintStore::View& view, int64_t first, uint64_t todo, uint32_t stamp) {
  const size_t count = shown_.size();
  levels_.assign(count * kTile, nullptr);
  outdated_.assign(count * kTile, 0);
  printedAt_.resize(count * kTile);
  layers_.resize(count);
  if (moved_.size() < (count + 1) * kRows) moved_ = AlignedBuffer<float>((count + 1) * kRows);
  const auto shift = static_cast<uint32_t>(2 * level_);
  const int64_t a = first + std::countr_zero(todo), b = first + 64 - std::countl_zero(todo);
  for (uint64_t m = todo; m != 0; m &= m - 1) {
    const int64_t n = first + std::countr_zero(m);
    at(n) = Column{n, stamp, looks_, 0, 0, false};
  }
  for (size_t i = 0; i < count; ++i) {
    const uint32_t revision = shown_[i].source.revision;
    view.blocks(shown_[i].source.number, a << shift, b << shift, static_cast<uint32_t>(level_), [&](const PrintStore::Block& k) {
      const int64_t n0 = std::max(a, k.column >> shift), n1 = std::min(b, ((k.column + PrintStore::kChunkColumns - 1) >> shift) + 1);
      for (int64_t n = n0; n < n1; ++n) {
        const auto place = static_cast<size_t>(n - first);
        if ((todo >> place & 1u) == 0) continue;
        const auto from = static_cast<size_t>(((n << shift) - k.column) >> (2 * k.level));  // (k.level: maybe coarser than asked)
        const uint32_t printedAt = k.revisions[from].load(std::memory_order_acquire);
        if (printedAt == 0) continue;
        Column& c = at(n);
        c.printed = true, c.outdated = c.outdated || printedAt < revision;
        if (printedAt >= revision) c.current |= uint64_t{1} << i;
        else outdated_[i * kTile + place] = 1;
        printedAt_[i * kTile + place] = printedAt;
        if (!k.cells) continue;
        levels_[i * kTile + place] = k.levels + from * kRows;
        c.sound |= uint64_t{1} << i;
      }
    });
  }
  uint32_t cells = 0;
  const double ticks = nodeTicks();
  for (uint64_t m = todo; m != 0; m &= m - 1) {
    const auto place = static_cast<size_t>(std::countr_zero(m));
    const int64_t node = first + static_cast<int64_t>(place);
    const double t0 = static_cast<double>(node) * ticks;
    uint32_t sounding = 0;
    for (size_t i = 0; i < count; ++i) {
      const uint8_t* p = levels_[i * kTile + place];
      if (p == nullptr) continue;
      Shown& s = shown_[i];
      PrintLayer& y = layers_[sounding++];
      const bool old = outdated_[i * kTile + place] != 0;
      y = {p, s.gain, s.colour.data() + (old ? 4 * size_t{kRowGroups} : 0), s.steps, s.steps};
      if (s.source.now == nullptr && s.source.then == nullptr) continue;
      uint64_t lost = 0;
      if (const uint32_t parts = partsAt(store, view, i, node, y, lost); parts != 0) cells += parts;
      else cells += gainAt(i, printedAt_[i * kTile + place], t0, t0 + ticks, y, lost);
      if (lost == 0 || old) continue;
      if (s.patch != lost) {
        s.patch = lost;
        for (uint32_t g = 0; g < kRowGroups; ++g)
          std::copy_n(s.colour.data() + 4 * (size_t{(lost >> g & 1u) != 0 ? kRowGroups : 0u} + g), 4, s.patched.data() + 4 * size_t{g});
      }
      y.colour = s.patched.data();
    }
    if (all_ == nullptr) {
      at(node).high = high_;
      cells += composeColumn(layers_.data(), sounding, texels_.data() + place * kRows, heightsAt(node)) + kColumnCells;
      continue;
    }
    const size_t line = slotOf(node) * kRows;
    cells += mixColumn(layers_.data(), sounding, mixLevels_.data() + line, mixColours_.data() + line) + kColumnCells;
    at(node).mixed = true;
    cells += light(node, place);
  }
  stats_.columns += static_cast<uint64_t>(std::popcount(todo));
  stats_.cells += cells;
  return cells;
}

uint32_t PrintPicture::light(int64_t node, size_t place) {
  Column& c = at(node);
  c.lit = true;
  c.high = high_;
  uint32_t cells = kLightCells;
  const float* gain = nullptr;
  if (c.sound != 0 && (gain = all_->still()) == nullptr) {
    float* const moved = moved_.data() + shown_.size() * kRows;  // (the last source's gain was used up)
    const double ticks = nodeTicks(), t0 = static_cast<double>(node) * ticks;
    cells += all_->over(t0, t0 + ticks, moved);
    gain = moved;
  }
  const size_t line = slotOf(node) * kRows;
  lightColumn(mixLevels_.data() + line, mixColours_.data() + line, gain, texels_.data() + place * kRows, heightsAt(node));
  return cells;
}

double PrintPicture::front(PrintStore& store, double tick, double hold, uint16_t* sum, uint16_t* each) {
  const size_t count = shown_.size();
  std::fill_n(sum, kRows, uint16_t{0});
  std::fill_n(each, count * kRows, uint16_t{0});
  constexpr auto kColumn = static_cast<double>(PrintStore::kColumnTicks);
  const auto c1 = static_cast<int64_t>(std::floor(tick / kColumn));
  const int64_t c0 = std::max<int64_t>(0, static_cast<int64_t>(std::floor((tick - hold) / kColumn)));
  if (c1 < 0 || count == 0) return -1.0;
  layers_.resize(count);
  scratch_.resize(2 * size_t{kRows});
  frontMix_.resize(kRows);
  if (moved_.size() < (count + 1) * kRows) moved_ = AlignedBuffer<float>((count + 1) * kRows);
  const float* all = nullptr;
  if (all_ != nullptr && (all = all_->still()) == nullptr) {
    float* const moved = moved_.data() + count * kRows;
    (void)all_->over(static_cast<double>(c1) * kColumn, static_cast<double>(c1 + 1) * kColumn, moved);
    all = moved;
  }
  const auto high = [&](const PrintLayer* layers, uint32_t n, uint16_t* heights) {
    if (all == nullptr) {
      (void)composeColumn(layers, n, scratch_.data(), heights);
      return;
    }
    (void)mixColumn(layers, n, frontMix_.data(), scratch_.data() + kRows);
    lightColumn(frontMix_.data(), scratch_.data() + kRows, all, scratch_.data(), heights);
  };
  const PrintStore::View view = store.view(false);
  uint32_t sounding = 0;
  int64_t newest = -1;  // the end of the newest printed one of all sources
  for (size_t i = 0; i < count; ++i) {
    const Shown& s = shown_[i];
    const uint8_t* levels = nullptr;
    uint32_t printedAt = 0;
    int64_t column = -1;  // the newest printed one up to c1 (the blocks come in order)
    view.blocks(s.source.number, c0, c1 + 1, 0, [&](const PrintStore::Block& k) {
      const int64_t wide = PrintStore::span(k.level);
      for (int64_t p = std::min<int64_t>(int64_t{k.columns} - 1, (c1 - k.column) / wide); p >= 0 && k.column + (p + 1) * wide > c0; --p) {
        const uint32_t r = k.revisions[static_cast<size_t>(p)].load(std::memory_order_acquire);
        if (r == 0) continue;
        newest = std::max(newest, k.column + (p + 1) * wide);
        column = k.column + p * wide, printedAt = r, levels = k.cells ? k.levels + static_cast<size_t>(p) * kRows : nullptr;
        return;
      }
    });
    if (levels == nullptr) continue;
    PrintLayer& y = layers_[sounding++];
    y = {levels, s.gain, s.colour.data(), s.steps, s.steps};
    uint64_t lost = 0;
    if (s.source.now != nullptr || s.source.then != nullptr)
      (void)gainAt(i, printedAt, static_cast<double>(column) * kColumn, static_cast<double>(column + 1) * kColumn, y, lost);
    high(&y, 1, each + i * kRows);
  }
  if (sounding != 0) high(layers_.data(), sounding, sum);
  return newest < 0 ? -1.0 : static_cast<double>(newest) * kColumn;
}

void PrintPicture::upload(int64_t first, uint64_t todo) {
  auto put = [&](uint32_t line, uint32_t place, uint32_t lines) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(texels_.data() + size_t{place} * kRows);
    (void)pool_->update(texture_, ui::TextureRect{0, line, kRows, lines}, {bytes, size_t{lines} * kRows * 4});
    ++stats_.uploads;
  };
  const auto size = static_cast<uint32_t>(ring_.size());
  const auto base = static_cast<uint32_t>(static_cast<uint64_t>(first) & (size - 1));  // (a tile never wraps)
  while (todo != 0) {
    const auto from = static_cast<uint32_t>(std::countr_zero(todo));
    const auto lines = static_cast<uint32_t>(std::countr_one(todo >> from));
    put(1 + base + from, from, lines);
    todo &= lines >= 64 ? 0 : ~(((uint64_t{1} << lines) - 1) << from);
    // The ring's two spare lines: the neighbour across the wrap.
    if (base + from == 0) put(size + 1, from, 1);
    if (base + from + lines == size) put(0, from + lines - 1, 1);
  }
}

void PrintPicture::draw(ui::DrawList& dl, const Span& span, float y0, float y1, double row0, double row1) const {
  if (texture_ == 0 || level_ < 0 || !(row1 > row0)) return;
  const double node = nodeTicks();
  const auto size = static_cast<int64_t>(ring_.size());
  const int64_t n0 = std::max<int64_t>(0, static_cast<int64_t>(std::floor(span.from / node)));
  const int64_t n1 = static_cast<int64_t>(std::ceil(span.to() / node));
  const auto u0 = static_cast<float>(row0 / kRows), u1 = static_cast<float>(row1 / kRows);
  const ui::BlendMode blend = dl.blend();
  const ui::TextureId texture = dl.texture();
  dl.setBlend(ui::BlendMode::Premultiplied);
  dl.setTexture(texture_);
  dl.pushClip({span.x0, y0, span.x1, y1});
  constexpr ui::Rgba kWhite = ui::rgba(255, 255, 255);
  for (int64_t a = n0; a < n1;) {
    const int64_t place = a & (size - 1), b = std::min(n1, a + size - place);
    const float xa = span.x(static_cast<double>(a) * node), xb = span.x(static_cast<double>(b) * node);
    const auto va = static_cast<float>(static_cast<double>(place + 1) / static_cast<double>(size + 2));
    const auto vb = static_cast<float>(static_cast<double>(place + 1 + b - a) / static_cast<double>(size + 2));
    dl.primReserve(6, 4);
    const uint32_t i = dl.vtxCurrentIdx();
    dl.primWriteVtx({xa, y0}, {u1, va}, kWhite);
    dl.primWriteVtx({xb, y0}, {u1, vb}, kWhite);
    dl.primWriteVtx({xb, y1}, {u0, vb}, kWhite);
    dl.primWriteVtx({xa, y1}, {u0, va}, kWhite);
    for (const uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) dl.primWriteIdx(i + k);
    a = b;
  }
  dl.popClip();
  dl.setTexture(texture);
  dl.setBlend(blend);
}

}  // namespace pq::views::visualizer
