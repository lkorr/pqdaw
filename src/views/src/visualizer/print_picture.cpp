#include "print_picture.h"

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

}  // namespace

void PrintPicture::makeColours(Shown& s) const {
  for (uint32_t set = 0; set < 2; ++set)
    for (uint32_t g = 0; g < kRowGroups; ++g) {
      Oklch c = rampAt(s.source.colour, (static_cast<float>(g) + 0.5f) / static_cast<float>(kRowGroups));
      if (set == 1) c.L *= 0.70f, c.C *= 0.6f;          // outdated: still itself, faded
      if (s.source.dimmed) c.L *= 0.72f, c.C *= 0.35f;  // hovered past: nearly grey
      const Rgbf v = rgbOf(c);
      float* out = s.colour.data() + 4 * (static_cast<size_t>(set) * kRowGroups + g);
      out[0] = 255.0f * v.r, out[1] = 255.0f * v.g, out[2] = 255.0f * v.b, out[3] = 0.0f;
    }
  s.gain = gainTable(s.source.dimmed);
  s.steps = s.source.dimmed ? static_cast<int8_t>(2.0f * kDimGainDb) : int8_t{0};
}

void PrintPicture::setSources(std::span<const Source> sources) {
  sources = sources.first(std::min<size_t>(sources.size(), 64));
  bool same = sources.size() == shown_.size();
  uint64_t outdated = 0;
  for (size_t i = 0; i < sources.size() && same; ++i) {
    Source was = shown_[i].source;
    if (was.revision != sources[i].revision) outdated |= uint64_t{1} << i;
    was.revision = sources[i].revision;
    same = was == sources[i];
  }
  if (same) {
    // An edit: only the columns that showed the source as it was until now look different (while a knob is dragged there
    // are none left after the first step).
    for (size_t i = 0; i < sources.size(); ++i) shown_[i].source.revision = sources[i].revision;
    if (outdated != 0)
      for (Column& c : ring_)
        if ((c.current & outdated) != 0) c.looks = 0;
    return;
  }
  if (sources.size() != shown_.size()) shown_.resize(sources.size());
  for (size_t i = 0; i < sources.size(); ++i) {
    const bool colours = shown_[i].gain == nullptr || shown_[i].source.colour != sources[i].colour || shown_[i].source.dimmed != sources[i].dimmed;
    shown_[i].source = sources[i];
    if (colours) makeColours(shown_[i]);
  }
  ++looks_;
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
  if (const size_t need = std::bit_ceil(static_cast<size_t>(std::max<int64_t>(n1 - n0 + kTile, 1024))); need > ring_.size()) ring_.assign(need, Column{});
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
  if (texels_.size() == 0) texels_ = AlignedBuffer<uint32_t>(size_t{kTile} * kRows);

  const int64_t l0 = look == Look::Near ? static_cast<int64_t>(std::floor(nearFrom / node)) : look == Look::All ? n0 : 0;
  const int64_t l1 = look == Look::Near ? static_cast<int64_t>(std::ceil(nearTo / node)) + 1 : look == Look::All ? n1 : 0;
  if (look == Look::All) ++stats_.fullLooks;
  const uint32_t stamp = store.stamp();  // before anything is read
  const PrintStore::View view = store.view(look == Look::All);
  int64_t first = -1, last = -1;
  bool more = false;
  uint64_t recoloured = 0;
  for (int64_t t = n0 & ~int64_t{kTile - 1}; t < n1; t += kTile) {
    const int64_t a = std::max(t, n0), b = std::min(t + kTile, n1);
    uint64_t missing = 0, stale = 0;
    for (int64_t n = a; n < b; ++n) {
      const Column& c = at(n);
      if (c.node != n) missing |= uint64_t{1} << (n - t);
      else if (c.looks != looks_) stale |= uint64_t{1} << (n - t);
    }
    if (const int64_t x = std::max(a, l0), y = std::min(b, l1); y > x) missing |= changedIn(view, x, y) << (x - t);
    uint64_t todo = missing;
    if (stale != 0 && look != Look::None) {
      if (recoloured < kFrameCells) todo |= stale;
      else more = true;
    }
    if (todo == 0) continue;
    const uint32_t cells = compose(view, t, todo, stamp);
    if ((todo & stale) != 0) recoloured += cells;
    if (texture_ != 0) upload(t, todo);
    if (first < 0) first = t + std::countr_zero(todo);
    last = t + 64 - std::countl_zero(todo);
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

uint32_t PrintPicture::compose(const PrintStore::View& view, int64_t first, uint64_t todo, uint32_t stamp) {
  const size_t count = shown_.size();
  levels_.assign(count * kTile, nullptr);
  outdated_.assign(count * kTile, 0);
  layers_.resize(count);
  const auto shift = static_cast<uint32_t>(2 * level_);
  const int64_t a = first + std::countr_zero(todo), b = first + 64 - std::countl_zero(todo);
  for (uint64_t m = todo; m != 0; m &= m - 1) {
    const int64_t n = first + std::countr_zero(m);
    at(n) = Column{n, stamp, looks_, 0, false};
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
        c.printed = true;
        if (printedAt >= revision) c.current |= uint64_t{1} << i;
        else outdated_[i * kTile + place] = 1;
        if (k.cells) levels_[i * kTile + place] = k.levels + from * kRows;
      }
    });
  }
  uint32_t cells = 0;
  for (uint64_t m = todo; m != 0; m &= m - 1) {
    const auto place = static_cast<size_t>(std::countr_zero(m));
    uint32_t sounding = 0;
    for (size_t i = 0; i < count; ++i) {
      const uint8_t* p = levels_[i * kTile + place];
      if (p == nullptr) continue;
      const Shown& s = shown_[i];
      // VS.4: the gain of the one source shown becomes its EQ's response at this column.
      layers_[sounding++] = {p, s.gain, s.colour.data() + (outdated_[i * kTile + place] != 0 ? 4 * size_t{kRowGroups} : 0), s.steps, s.steps};
    }
    cells += composeColumn(layers_.data(), sounding, texels_.data() + place * kRows) + kColumnCells;
  }
  stats_.columns += static_cast<uint64_t>(std::popcount(todo));
  stats_.cells += cells;
  return cells;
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
