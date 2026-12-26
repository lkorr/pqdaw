#include "print_picture.h"

#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

#include "pq/ui/renderer.h"
#include "pq/views/visualizer_port.h"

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
void bounds(float dim, float* out, int16_t& lo, int16_t& hi) noexcept {
  const __m256 k = _mm256_set1_ps(dim);
  __m256 most = _mm256_setzero_ps(), few = _mm256_set1_ps(1e30f);
  for (uint32_t r = 0; r < kRows; r += 8) {
    const __m256 v = _mm256_mul_ps(_mm256_load_ps(out + r), k);
    _mm256_store_ps(out + r, v);
    most = _mm256_max_ps(most, v), few = _mm256_min_ps(few, v);
  }
  alignas(32) float a[8], b[8];
  _mm256_store_ps(a, few), _mm256_store_ps(b, most);
  const auto steps = [](float power) { return 20.0f * std::log10(std::max(power, 1e-13f)); };  // (10 a decade, 2 a dB)
  lo = static_cast<int16_t>(std::clamp(std::floor(steps(*std::min_element(a, a + 8))), -255.0f, 255.0f));
  hi = static_cast<int16_t>(std::clamp(std::ceil(steps(*std::max_element(b, b + 8))), -255.0f, 255.0f));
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
  if (summed())
    for (size_t i = 0; i < s.colour.size(); i += 4) {
      const std::array<float, 4> m = mixable(s.colour[i] / 255.0f, s.colour[i + 1] / 255.0f, s.colour[i + 2] / 255.0f);
      std::copy(m.begin(), m.end(), s.blend.data() + i);
    }
  const bool quieter = s.source.dimmed && !summed();
  s.gain = gainTable(quieter);
  s.lo = s.hi = quieter ? static_cast<int16_t>(2.0f * kDimGainDb) : int16_t{0};
  if (s.source.over.flat() == 1.0f || summed()) {  // (a sum's parts: SumMixer::Part::over)
    s.table = {};
    return;
  }
  s.table = AlignedBuffer<float>(kRows);
  std::fill_n(s.table.data(), kRows, s.gain[0]);
  bounds(s.source.over.flat(), s.table.data(), s.lo, s.hi);
  s.gain = s.table.data();
}

namespace {
// Where what is printed may be outdated in one state and not in the other.
TickSpan validityDiffers(uint32_t revisionA, const StillRights* a, uint32_t revisionB, const StillRights* b) noexcept {
  const StillRights none, &x = a != nullptr ? *a : none, &y = b != nullptr ? *b : none;
  if (revisionA != revisionB || x.size() != y.size()) return TickSpan::all();
  TickSpan out;
  for (size_t i = 0; i < x.size(); ++i) {
    if (x[i].since != y[i].since || x[i].until != y[i].until) return TickSpan::all();
    if (x[i] == y[i]) continue;
    out = out | TickSpan{x[i].from, x[i].to} | TickSpan{y[i].from, y[i].to};
  }
  return out;
}
}  // namespace

bool PrintPicture::outdatedIn(const PrintStore::View& view, uint32_t number, uint32_t printed, uint32_t revision, const StillRights* still, int64_t node) const noexcept {
  if (printed >= revision) return false;
  const double ticks = nodeTicks();
  if (still == nullptr || still->empty()) return true;
  if (level_ <= 0) return outdatedPrint(printed, revision, still, static_cast<double>(node) * ticks, static_cast<double>(node + 1) * ticks);
  // (what was printed since may be the part that is not right)
  constexpr auto kColumn = static_cast<double>(PrintStore::kColumnTicks);
  const int64_t wide = PrintStore::span(static_cast<uint32_t>(level_));
  for (int64_t c = node * wide; c < (node + 1) * wide; ++c)
    if (const uint32_t r = view.revision(number, c); r != 0 && outdatedPrint(r, revision, still, static_cast<double>(c) * kColumn, static_cast<double>(c + 1) * kColumn)) return true;
  return false;
}

void PrintPicture::setSources(std::span<const Source> sources) {
  sources = sources.first(std::min<size_t>(sources.size(), 64));
  bool same = sources.size() == shown_.size();
  uint64_t outdated = 0, righted = 0;  // (an undo can take a revision back: what was printed at it is right again)
  for (size_t i = 0; i < sources.size() && same; ++i) {
    const Source &was = shown_[i].source, &is = sources[i];
    if (was.revision != is.revision) (is.revision > was.revision ? outdated : righted) |= uint64_t{1} << i;
    same = was.number == is.number && was.colour == is.colour && was.dimmed == is.dimmed && was.over == is.over;
  }
  if (same) {
    // An edit: only the columns that showed the source as it was until now look different (while a knob is dragged there
    // are none left after the first step), and those its paint EQ now does something else to.
    for (size_t i = 0; i < sources.size(); ++i) {
      Shown& s = shown_[i];
      if (s.source.still != sources[i].still) {
        renew(i, validityDiffers(s.source.revision, s.source.still.get(), sources[i].revision, sources[i].still.get()), true);
        s.source.still = sources[i].still;
      }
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
    if ((outdated | righted) != 0)
      for (Column& c : ring_)
        if (((c.current & outdated) | (c.old & righted)) != 0) c.looks = 0;
    return;
  }
  if (sources.size() != shown_.size()) shown_.resize(sources.size());
  for (size_t i = 0; i < sources.size(); ++i) {
    const Source& was = shown_[i].source;
    const bool colours = shown_[i].gain == nullptr || was.colour != sources[i].colour || was.dimmed != sources[i].dimmed || !(was.over == sources[i].over);
    shown_[i].source = sources[i];
    shown_[i].ratios.clear();
    if (colours) makeColours(shown_[i]);
  }
  ++looks_;
}

void PrintPicture::setSlope(float slope) {
  if (slope == by_.slope()) return;
  by_ = RowHeights(slope);
  ++looks_;
}

// The mixes go. Columns that look the same without them are not composed again: they keep whose colour their heights have (colours()).
void PrintPicture::unmix() {
  for (size_t i = 0; i < ring_.size(); ++i)
    if (ring_[i].mixed && ring_[i].high) std::copy_n(mixColours_.data() + i * kRows, kRows, colours_.data() + i * kRows);
  mixLevels_ = {}, mixColours_ = {};
}

void PrintPicture::setAll(RowGainPtr now) {
  if (now == all_) return;
  const TickSpan span = differs(all_.get(), now.get());
  all_ = std::move(now);
  if (!mixes()) {
    unmix();
    for (Column& c : ring_) {
      c.mixed = false;
      if (!std::exchange(c.lit, true)) c.looks = 0;  // (a mark went just before: there is nothing left to light it from)
    }
  }
  if (!span.empty() && level_ >= 0) {
    const double node = nodeTicks();
    for (Column& c : ring_) {
      if (c.sound == 0 || c.node < 0 || !span.overlaps(static_cast<double>(c.node) * node, static_cast<double>(c.node + 1) * node)) continue;
      if (c.mixed) c.lit = false;
      else c.looks = 0;
    }
  }
}

// ---- VS.13: the marks -------------------------------------------------------------------------------------------------------

void PrintPicture::setMarks(const EqMarks::What& what) {
  if (what == markWhat_) return;
  markWhat_ = what;
  remark();
}

void PrintPicture::setMarked(std::vector<EqMarks::Layer> eqs) {
  if (eqs == markLayers_) return;
  markLayers_ = std::move(eqs);
  remark();
}

void PrintPicture::setMotion(const BandMotion* m) {
  motion_ = m;
  motionSeen_ = {};
  marking_.setMotion(m);
}

void PrintPicture::remark() {
  const TickSpan span = marking_.set(markLayers_, markWhat_);
  if (span.empty() || level_ < 0) return;
  const double node = nodeTicks();
  for (Column& c : ring_) {  // (also where nothing sounds: the mark is there all the same)
    if (c.node < 0 || !span.overlaps(static_cast<double>(c.node) * node, static_cast<double>(c.node + 1) * node)) continue;
    if (c.mixed) c.lit = false;
    else c.looks = 0;
  }
}

void PrintPicture::setChain(Chain chain) {
  if (chain == chain_) return;
  const bool sums = summed();
  const Chain was = std::exchange(chain_, std::move(chain));
  if (was.gain == chain_.gain && was.sum == chain_.sum && was.added == chain_.added && was.in == chain_.in && was.late == chain_.late && was.sides == chain_.sides) {  // an edit
    if (was.now != chain_.now) renewAll(drawnAt(differs(was.now.get(), chain_.now.get())));
    if (was.still != chain_.still || was.inStill != chain_.inStill) {
      const TickSpan out = validityDiffers(was.revision, was.still.get(), chain_.revision, chain_.still.get()),
                     span = out | drawnAt(out | validityDiffers(was.inRevision, was.inStill.get(), chain_.inRevision, chain_.inStill.get()));
      const double node = level_ < 0 ? 0.0 : nodeTicks();
      for (Column& c : ring_)
        if (c.printed && c.node >= 0 && span.overlaps(static_cast<double>(c.node) * node, static_cast<double>(c.node + 1) * node)) c.looks = 0;
    } else if (was.revision != chain_.revision)
      for (Column& c : ring_)
        if (c.printed && (chain_.revision < was.revision || !c.outdated)) c.looks = 0;
    return;
  }
  if (sums != summed())
    for (Shown& s : shown_) makeColours(s);
  if (!mixes()) unmix();
  if (chain_.in == Chain::kNone) marks_ = {};
  forgetLost();
  for (Column& c : ring_) c.mixed = false, c.lit = true;
  ++looks_;
}

// All look different in `span`.
void PrintPicture::renewAll(const TickSpan& span) noexcept {
  if (span.empty() || level_ < 0) return;
  const double node = nodeTicks();
  for (Column& c : ring_)
    if (c.sound != 0 && c.node >= 0 && span.overlaps(static_cast<double>(c.node) * node, static_cast<double>(c.node + 1) * node)) c.looks = 0;
}

void PrintPicture::keepHeights(bool on) {
  if (std::exchange(high_, on) == on || !on) return;  // (off: what is there stays for the next time, if that is soon: inFrame)
  if (heights_.size() != ring_.size() * kRows) {
    heights_.assign(ring_.size() * kRows, 0);
    colours_ = AlignedBuffer<uint32_t>(ring_.size() * kRows);
    for (Column& c : ring_) c.high = false;
  }
  for (Column& c : ring_) {
    if (c.high) continue;
    if (c.mixed) c.lit = false;
    else c.looks = 0;
  }
}

void PrintPicture::dropHeights() noexcept {
  std::vector<uint16_t>().swap(heights_);
  colours_ = {};
  for (Column& c : ring_) c.high = false;
}

TickSpan PrintPicture::drawnAt(const TickSpan& s) const noexcept {
  if (chain_.late.none() || s.empty() || level_ < 0) return s;
  const double a = chain_.late.heard(s.from), b = chain_.late.heard(s.to), node = nodeTicks();
  // (a tile has one distance: where the tempo changes in it, it is off by less than the delay is long)
  return {a - node - (std::isfinite(a) ? std::fabs(a - s.from) : 0.0), b + node + (std::isfinite(b) ? std::fabs(b - s.to) : 0.0)};
}

// Source `i` looks different in `its` stretch: the columns that show something of it there are composed again. `silence`: also those where
// it is printed and silent (whether that is outdated is shown, too).
void PrintPicture::renew(size_t i, const TickSpan& its, bool silence) noexcept {
  const TickSpan span = drawnAt(its);
  if (span.empty() || level_ < 0) return;
  const double node = nodeTicks();
  for (Column& c : ring_)
    if (((silence ? c.current | c.old : c.sound) >> i & 1u) != 0 && c.node >= 0 && span.overlaps(static_cast<double>(c.node) * node, static_cast<double>(c.node + 1) * node)) c.looks = 0;
}

uint32_t PrintPicture::partsAt(const PrintStore& store, const PrintStore::View& view, size_t i, int64_t column, const doc::SideGains& over, PrintLayer& y, uint64_t& lost) {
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
  if (partSums_.size() == 0) partSums_ = AlignedBuffer<float>(3 * size_t{kRows});
  float *sum = partSums_.data(), *part = sum + kRows, *side = part + kRows;  // (side: the power of the right less that of the left)
  std::fill_n(sum, kRows, 0.0f);
  uint32_t cells = 0;
  view.blocks(s.source.number, c0, c0 + width, 0, [&](const PrintStore::Block& b) {  // (one: a coarse column lies in one chunk)
    if (!b.cells || static_cast<int>(b.level) >= level_) return;
    const int64_t each = PrintStore::span(b.level);
    const auto from = static_cast<uint32_t>((c0 - b.column) / each), to = static_cast<uint32_t>((c0 + width - b.column) / each);
    for (size_t k = 0; k < n; ++k) {
      PrintLayer own = y;
      doc::SideGains sides;
      cells += editsAt(i, parts[k].revision, static_cast<double>(column) * nodeTicks(), static_cast<double>(column + 1) * nodeTicks(), own, sides, lost);
      const doc::SideGains all = sides * over;
      const float had = (sides * (summed() ? doc::SideGains{} : s.source.over)).flat(), by = had > 0.0f ? all.flat() / had : 0.0f, lean = all.lean();
      std::fill_n(part, kRows, 0.0f), std::fill_n(side, kRows, 0.0f);
      for (uint32_t c = from; c < to; ++c) {
        const uint32_t r = b.revisions[c].load(std::memory_order_acquire);
        if (r == 0 || partOf(r) != k) continue;
        const uint8_t* cell = b.levels + size_t{c} * kRows;
        for (uint32_t x = 0; x < kRows; ++x) part[x] += store.levelPower(cell[x]);
        cells += kRowGroups;
        if (lean == 0.0f) continue;
        const int8_t* pan = b.pans + size_t{c} * kRows;
        for (uint32_t x = 0; x < kRows; ++x) side[x] += store.levelPower(cell[x]) * PrintStore::panOf(pan[x]);
        cells += kRowGroups;
      }
      for (uint32_t x = 0; x < kRows; ++x) sum[x] += by * (part[x] + lean * side[x]) * own.gain[x];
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

uint32_t PrintPicture::editsAt(size_t i, uint32_t revision, double t0, double t1, PrintLayer& y, doc::SideGains& sides, uint64_t& lost) {
  Shown& s = shown_[i];
  const RowGain *now = s.source.now.get(), *then = nullptr;
  sides = {};
  if (!gainThen(s.source.then.get(), revision, then) || now == then) return 0;
  const doc::SideGains in = summed() ? doc::SideGains{} : s.source.over;
  const float dim = gainTable(s.source.dimmed && !summed())[0];
  auto r = std::find_if(s.ratios.begin(), s.ratios.end(), [&](const Shown::Ratio& x) { return x.then == then; });
  if (r == s.ratios.end()) {
    s.ratios.push_back({then, nullptr, {}, 0, 0, 0});
    r = std::prev(s.ratios.end());
    if (ratio_.still(now, then)) {
      r->table = std::make_unique<AlignedBuffer<float>>(kRows);
      (void)ratio_.over(now, then, t0, t1, r->table->data(), r->sides, &r->lost);
      bounds(dim * (r->sides * in).flat(), r->table->data(), r->lo, r->hi);
    }
  }
  if (r->table != nullptr) {
    y.gain = r->table->data(), y.gainLo = r->lo, y.gainHi = r->hi;
    lost |= r->lost, sides = r->sides;
    return 0;
  }
  float* const mine = moved_.data() + i * kRows;
  uint64_t gone = 0;
  const uint32_t cells = kRatioCells + ratio_.over(now, then, t0, t1, mine, sides, &gone);
  lost |= gone;
  bounds(dim * (sides * in).flat(), mine, y.gainLo, y.gainHi);
  y.gain = mine;
  return cells;
}

uint32_t PrintPicture::gainAt(size_t i, uint32_t revision, double t0, double t1, const int8_t* pans, const doc::SideGains& over, PrintLayer& y, uint64_t& lost) {
  doc::SideGains sides;
  const uint32_t cells = editsAt(i, revision, t0, t1, y, sides, lost);
  const doc::SideGains in = summed() ? doc::SideGains{} : shown_[i].source.over, all = sides * over;
  const float lean = all.lean();
  if (lean == 0.0f && over == in) return cells;  // (as good as always)
  const float had = (sides * in).flat();
  float* const mine = moved_.data() + i * kRows;
  leaned(y.gain, had > 0.0f ? all.flat() / had : 0.0f, lean, pans, mine);
  bounds(1.0f, mine, y.gainLo, y.gainHi);
  y.gain = mine;
  return cells + kRatioCells;
}

doc::SideGains PrintPicture::besideOf(size_t i, const int8_t* pans, const doc::SideGains& over, SumMixer::Part& part) {
  if (over.lean() == 0.0f) {
    part.over = over.flat();
    return {};
  }
  if (beside_.size() < shown_.size() * kRows) beside_ = AlignedBuffer<float>(shown_.size() * kRows);
  float* const out = beside_.data() + i * kRows;
  leaned(gainTable(false), over.flat(), over.lean(), pans, out);
  part.beside = out;
  return over;
}

float PrintPicture::changeDb(const Source& s, uint32_t revision, double t0, double t1, uint32_t row, float pan, const doc::SideGains& over) {
  alignas(32) std::array<float, kRows> by;
  float factor = 1.0f;
  doc::SideGains sides;
  const RowGain* then = nullptr;
  if (gainThen(s.then.get(), revision, then) && s.now.get() != then) {
    (void)ratio_.over(s.now.get(), then, t0, t1, by.data(), sides);
    factor = by[row];
  }
  factor *= (sides * over).at(pan);
  if (all_ != nullptr) {
    const float* all = all_->still();
    if (all == nullptr) (void)all_->over(t0, t1, by.data()), all = by.data();
    factor *= all[row];
  }
  return 10.0f * std::log10(std::max(factor, 1e-12f));
}

// ---- VS.12: a chain ----

bool PrintPicture::chainRatio(uint32_t revision, double t0, double t1, float* out, doc::SideGains& sides) {
  const RowGain* then = nullptr;
  sides = {};
  if (!gainThen(chain_.then.get(), revision, then) || chain_.now.get() == then) return false;
  (void)ratio_.over(chain_.now.get(), then, t0, t1, out, sides);
  return true;
}

bool PrintPicture::chainGain(const PrintStore& store, const uint8_t* levels, uint32_t revision, double t0, double t1, doc::SideGains& sides) {
  sides = {};
  if (levels == nullptr) return false;
  if (chained_.size() == 0) chained_ = AlignedBuffer<float>(3 * size_t{kRows});
  static const float unit = std::pow(10.0f, -0.1f * VisualizerChain::kGainDb);
  float *const out = chained_.data(), *const by = out + kRows;
  for (uint32_t r = 0; r < kRows; ++r) out[r] = unit * store.levelPower(levels[r]);
  if (chainRatio(revision, t0, t1, by, sides)) {
    const float both = sides.lean() == 0.0f ? std::exchange(sides, doc::SideGains{}).flat() : 1.0f;
    for (uint32_t r = 0; r < kRows; ++r) out[r] *= both * by[r];
  }
  return true;
}

uint32_t PrintPicture::mixSum(const PrintStore& store, std::span<const SumMixer::Part> parts, const uint8_t* whole, const int8_t* pans, uint32_t revision,
                              bool chained, double t0, double t1, uint16_t* levels, uint32_t* colours, float* shares) {
  if (chained_.size() == 0) chained_ = AlignedBuffer<float>(3 * size_t{kRows});
  float* const by = chained_.data() + 2 * size_t{kRows};
  doc::SideGains sides;
  bool edited = chainRatio(revision, t0, t1, by, sides);
  sides = sides * chain_.sides;
  if (pans != nullptr && !sides.one()) {
    if (!std::exchange(edited, true)) std::fill_n(by, kRows, 1.0f);
    leaned(by, sides.flat(), sides.lean(), pans, by);
  }
  return mixer_.column(parts, store.levelPowers(), whole != nullptr ? whole : kNoLevels, edited ? by : nullptr, chained ? chained_.data() : nullptr, levels, colours, shares);
}

// What of the sum of what goes in is missing in the coarse column `at` (of lostLevel()).
uint32_t PrintPicture::lostOf(const PrintStore& store, const PrintStore::View& view, int64_t at, uint8_t* out, float* down) {
  const uint32_t level = lostLevel();
  bool sumOld = false, partOld = false;
  const auto read = [&](uint32_t number, uint32_t revision, const StillRights* still, bool& old, const int8_t** pans = nullptr) {
    const uint8_t* cells = kNoLevels;
    view.blocks(number, at << (2 * level), (at + 1) << (2 * level), level, [&](const PrintStore::Block& b) {
      const auto k = static_cast<size_t>(((at << (2 * level)) - b.column) >> (2 * b.level));
      if (b.cells && pans != nullptr) *pans = b.pans + k * kRows;
      if (b.cells) cells = b.levels + k * kRows;
      constexpr auto kColumn = static_cast<double>(PrintStore::kColumnTicks);
      if (const uint32_t r = b.revisions[k].load(std::memory_order_acquire); r != 0)
        old = old || outdatedPrint(r, revision, still, static_cast<double>(at << (2 * level)) * kColumn, static_cast<double>((at + 1) << (2 * level)) * kColumn);
    });
    return cells;
  };
  sumParts_.clear();
  for (size_t i = 0; i < shown_.size(); ++i) {
    const Source& of = shown_[i].source;
    const int8_t* pans = nullptr;
    SumMixer::Part part{read(of.number, of.revision, of.still.get(), partOld, &pans), nullptr, nullptr, of.number == chain_.added};
    if (pans != nullptr) (void)besideOf(i, pans, of.over, part);
    sumParts_.push_back(part);
  }
  const uint32_t cells = mixer_.lost(sumParts_, store.levelPowers(), read(chain_.in, chain_.inRevision, chain_.inStill.get(), sumOld), out, down);
  // The sum is from before an edit, and no part is any more (it was played soloed): they are not of the same sound.
  if (sumOld && !partOld) std::fill_n(out, kRows, uint8_t{0});
  return cells;
}

const uint8_t* PrintPicture::lostAt(const PrintStore& store, const PrintStore::View& view, int64_t at, uint32_t& cells) {
  if (lost_.empty()) lost_.resize(kLostKept);
  Lost& l = lost_[static_cast<size_t>(at) % kLostKept];
  if (l.at != at) {
    if (at < 0) l.rows.fill(0);
    else cells += lostOf(store, view, at, l.rows.data(), nullptr);
    l.at = at;
  }
  return l.rows.data();
}

// What cancels out in column `node`, into its place in marks_: what is lost is looked at once for a stretch of SumMixer::kLostLevel.
uint32_t PrintPicture::marksOf(const PrintStore& store, const PrintStore::View& view, int64_t node, int64_t from) {
  const uint32_t level = lostLevel();
  const int64_t column = from << (2 * level_), at = column >> (2 * level);
  uint32_t cells = 2;
  alignas(32) std::array<uint8_t, kRows> now, before;
  const auto most = [&](int64_t upTo, std::array<uint8_t, kRows>& out) {
    std::copy_n(lostAt(store, view, upTo, cells), kRows, out.data());
    for (int i = 1; i <= patchBefore_; ++i) {
      const uint8_t* more = lostAt(store, view, upTo - i, cells);
      for (uint32_t r = 0; r < kRows; r += 32) _mm256_store_si256(reinterpret_cast<__m256i*>(out.data() + r), _mm256_max_epu8(_mm256_load_si256(reinterpret_cast<const __m256i*>(out.data() + r)), _mm256_loadu_si256(reinterpret_cast<const __m256i*>(more + r))));
    }
  };
  most(at, now);
  const bool begins = (column & ((int64_t{1} << (2 * level)) - 1)) == 0;
  if (begins) most(at - 1, before);
  SumMixer::patches(now.data(), begins ? before.data() : nullptr, marks_.data() + slotOf(node) * kRows);
  return cells;
}

std::optional<float> PrintPicture::cancelled(PrintStore& store, int64_t column, uint32_t row) {
  if (chain_.in == Chain::kNone || level_ < 0 || column < 0) return std::nullopt;
  const PrintStore::View view = store.view(false);
  const int64_t at = column >> (2 * lostLevel());
  std::array<uint8_t, kRows> rows;
  std::array<float, kRows> down;
  std::optional<float> out;
  const uint32_t r0 = row - std::min(row, SumMixer::kReach), r1 = std::min(row + SumMixer::kReach, kRows - 1);
  for (int64_t i = std::max<int64_t>(0, at - patchBefore_); i <= at; ++i) {
    (void)lostOf(store, view, i, rows.data(), down.data());
    for (uint32_t r = r0; r <= r1; ++r)
      if (rows[r] >= SumMixer::kPatchFrom) out = std::max(out.value_or(0.0f), down[r]);
  }
  return out;
}

float PrintPicture::chainDb(const PrintStore& store, const PrintStore::View& view, int64_t c0, int64_t c1, uint32_t row, doc::SideGains& sides) {
  float db = 0.0f;
  sides = {};
  view.blocks(chain_.gain, c0, c1, static_cast<uint32_t>(std::max(0, level_)), [&](const PrintStore::Block& b) {
    if (!b.cells) return;
    const auto k = static_cast<size_t>(std::clamp<int64_t>(((c0 + c1) / 2 - b.column) / PrintStore::span(b.level), 0, int64_t{b.columns} - 1));
    constexpr auto kColumn = static_cast<double>(PrintStore::kColumnTicks);
    const uint32_t revision = b.revisions[k].load(std::memory_order_acquire);
    if (chainGain(store, b.levels + k * kRows, revision, static_cast<double>(c0) * kColumn, static_cast<double>(c1) * kColumn, sides))
      db = 10.0f * std::log10(std::max(chained_.data()[row], 1e-12f));
  });
  return db;
}

float PrintPicture::sumChangeDb(uint32_t revision, double t0, double t1, uint32_t row, float pan) {
  if (chained_.size() == 0) chained_ = AlignedBuffer<float>(3 * size_t{kRows});
  doc::SideGains sides;
  float* const by = chained_.data() + kRows;
  const float own = chainRatio(revision, t0, t1, by, sides) ? by[row] : 1.0f;
  float db = 10.0f * std::log10(std::max(own * (sides * chain_.sides).at(pan), 1e-12f));
  if (all_ != nullptr) {
    const float* all = all_->still();
    if (all == nullptr) (void)all_->over(t0, t1, by), all = by;
    db += 10.0f * std::log10(std::max(all[row], 1e-12f));
  }
  return db;
}

void PrintPicture::reset() {
  for (Column& c : ring_) c.node = -1;
  forgetLost();
}

void PrintPicture::drop() noexcept {
  for (ui::TextureId* t : {&texture_, &strokes_}) {
    if (*t != 0 && pool_ != nullptr) pool_->destroy(*t);
    *t = 0;
  }
  laid_.clear(), laidCount_ = 0;
}

PrintPicture::Change PrintPicture::sync(ui::TexturePool* pool, PrintStore& store, const Span& span, Look look, double nearFrom, double nearTo) {
  if (!(span.pxPerTick > 0.0) || !(span.x1 > span.x0)) return {};
  const Piece all{span.from, span.to(), 0};
  const TickSpan near{nearFrom, nearTo};
  return sync(pool, store, {&all, 1}, span.pxPerTick, look, {&near, 1});
}

int64_t PrintPicture::shiftFor(double columns, double shown) noexcept {
  const auto n = static_cast<int64_t>(std::ceil(columns));
  if (static_cast<size_t>(n + 2 * kTile) <= ringFor(static_cast<int64_t>(std::ceil(shown)) + 3)) return 0;
  return ((n + 2) / kTile + 2) * kTile;  // (a column more on either side, and whole tiles)
}

PrintPicture::Change PrintPicture::sync(ui::TexturePool* pool, PrintStore& store, std::span<const Piece> pieces, double pxPerTick, Look look, std::span<const TickSpan> near) {
  changes_.assign(pieces.size(), {});
  if (!(pxPerTick > 0.0) || pieces.empty()) return {};
  int level = 0;
  const double columnPx = static_cast<double>(PrintStore::kColumnTicks) * pxPerTick;
  while (level + 1 < static_cast<int>(PrintStore::kLevels) && columnPx * PrintStore::span(static_cast<uint32_t>(level)) < 0.5) ++level;
  if (level != level_) {
    level_ = level;
    reset();
  }
  if (chain_.in != Chain::kNone) {
    const double stretch = columnPx * PrintStore::span(lostLevel());
    const int before = std::clamp(static_cast<int>(std::ceil(static_cast<double>(leastPatchPx_) / stretch)) - 1, 0, static_cast<int>(kMostBefore));
    if (std::exchange(patchBefore_, before) != before) ++looks_;
  }
  const double node = nodeTicks();
  // One column more on each side: the filter reads half a column past the edges.
  tiles_.clear();
  int64_t low = std::numeric_limits<int64_t>::max(), high = std::numeric_limits<int64_t>::min();
  for (size_t i = 0; i < pieces.size(); ++i) {
    const Piece& p = pieces[i];
    const int64_t n0 = std::max<int64_t>(0, static_cast<int64_t>(std::floor(p.from / node)) - 1);
    const int64_t n1 = std::max(n0, static_cast<int64_t>(std::ceil(p.to / node)) + 1);
    low = std::min(low, n0 + p.shift), high = std::max(high, n1 + p.shift);
    for (int64_t t = n0 & ~int64_t{kTile - 1}; t < n1; t += kTile) tiles_.push_back({t, std::max(t, n0), std::min(t + kTile, n1), i});
  }
  if (const size_t need = ringFor(high - low); need > ring_.size()) {
    ring_.assign(need, Column{});
    if (high_) heights_.assign(need * kRows, 0), colours_ = AlignedBuffer<uint32_t>(need * kRows);
  }
  if (pool != nullptr && pool->attached()) {
    // (Refused, as the table of textures is full: what is composed stays. It was composed anew at every look, for nothing.)
    const bool same = pool_.get() == pool && textureColumns_ == ring_.size();
    if (same && texture_ == 0 && refused_ > 0) {
      --refused_;
    } else if (!same || texture_ == 0) {
      drop();
      pool_ = pool->share();
      textureColumns_ = static_cast<uint32_t>(ring_.size());
      if (auto t = pool->create(kRows, textureColumns_ + 2, ui::TextureFilter::Linear); t.ok()) texture_ = *t;
      else refused_ = kAskAgain;
      if (!same || texture_ != 0) reset();
    }
  } else if (pool_ != nullptr && !pool_->attached()) {
    texture_ = strokes_ = 0;
    laid_.clear(), laidCount_ = 0;
    pool_.reset();
  }
  if (chain_.in != Chain::kNone && marks_.size() != ring_.size() * kRows) {
    marks_ = AlignedBuffer<SumMixer::Patch>(ring_.size() * kRows);
    ++looks_;
  }
  if (mixes() && mixLevels_.size() != ring_.size() * kRows) {  // (a larger ring is empty)
    mixLevels_ = AlignedBuffer<uint16_t>(ring_.size() * kRows);
    mixColours_ = AlignedBuffer<uint32_t>(ring_.size() * kRows);
    for (Column& c : ring_) {
      c.mixed = false;
      if (!std::exchange(c.lit, true)) c.looks = 0;
    }
  }
  if (texels_.size() == 0) texels_ = AlignedBuffer<uint32_t>(size_t{kTile} * kRows);

  if (look == Look::All) ++stats_.fullLooks;
  looked_.clear();  // (the columns that are looked at for new prints)
  if (look == Look::All) looked_.push_back({0, std::numeric_limits<int64_t>::max()});
  else if (look == Look::Near)
    for (const TickSpan& s : near) looked_.push_back({static_cast<int64_t>(std::floor(s.from / node)), static_cast<int64_t>(std::ceil(s.to / node)) + 1});
  const uint32_t stamp = store.stamp();  // before anything is read
  const PrintStore::View view = store.view(look == Look::All);
  // What dynamic bands did there may have come in after the print: their marks are filled again.
  if (look != Look::None && marking_.answers())
    if (const uint64_t now = motion_->stamp(); now != motionSeen_[look == Look::All ? 1 : 0]) {
      motionSeen_[look == Look::All ? 1 : 0] = now;
      for (const Tile& t : tiles_) {
        shift_ = pieces[t.piece].shift;
        for (const auto& [l0, l1] : looked_)
          for (int64_t n = std::max(t.from, l0); n < std::min(t.to, l1); ++n)
            if (Column& c = at(n); c.node == n && c.did != marking_.did(static_cast<double>(n) * node, static_cast<double>(n + 1) * node)) {
              if (c.mixed) c.lit = false;
              else c.looks = 0;
            }
      }
    }
  bool more = false;
  uint64_t recoloured = 0;
  // From the tile on that the last look had no time for: while something changes at every frame (a drag), all of the view
  // gets its turn. Before them, every time, those around the hand.
  const auto placeOf = [&](const Tile& t) { return t.first + pieces[t.piece].shift; };
  size_t lead = 0, before = 0, turned = 0;
  // (What comes in: from there back, then from there on, so that it has no gap.)
  const bool waits = around_.has_value() && pieces.size() == 1;
  if (waits) {
    const int64_t at = std::clamp(static_cast<int64_t>(std::floor(*around_ / node)), low, high - 1);
    std::reverse(tiles_.begin(), std::ranges::upper_bound(tiles_, at, {}, &Tile::first));
  }
  bool left = false;                     // some of it is not there yet
  if (!std::exchange(again_, false)) came_ = 0;
  int64_t thereFrom = 0, thereTo = 0;    // what is
  if (look != Look::None && hand_ && !waits) {
    const int64_t at = static_cast<int64_t>(std::floor(hand_->tick / node)) + hand_->shift;
    const auto near_ = [&](const Tile& t) { return std::abs(placeOf(t) + kTile / 2 - at) < kAroundHand; };
    const auto a = std::find_if(tiles_.begin(), tiles_.end(), near_), b = std::find_if_not(a, tiles_.end(), near_);
    lead = static_cast<size_t>(b - a), before = static_cast<size_t>(a - tiles_.begin());
    std::rotate(tiles_.begin(), a, b);
  }
  if (look != Look::None && resume_ >= 0 && !waits) {
    // (The pieces may lie in the row in another order than here. It is among those of the hand now: then what came after them.)
    const auto rest = tiles_.begin() + static_cast<std::ptrdiff_t>(lead);
    const auto from = [&](auto first, auto last) { return std::find_if(first, last, [&](const Tile& t) { return placeOf(t) == resume_; }); };
    if (const auto on = from(rest, tiles_.end()); on != tiles_.end()) turned = static_cast<size_t>(on - rest);
    else if (from(tiles_.begin(), rest) != rest) turned = before;
    else if (const auto next = std::find_if(rest, tiles_.end(), [&](const Tile& t) { return placeOf(t) > resume_; }); next != tiles_.end()) turned = static_cast<size_t>(next - rest);
  }
  const uint32_t most = hand_ ? kHurriedCells : kFrameCells;
  if (look != Look::None) resume_ = -1;
  for (size_t i = 0; i < tiles_.size(); ++i) {
    const Tile& tile = tiles_[i < lead ? i : lead + (i - lead + turned) % (tiles_.size() - lead)];
    const int64_t t = tile.first, a = tile.from, b = tile.to;
    shift_ = pieces[tile.piece].shift;
    uint64_t missing = 0, stale = 0, dull = 0;
    for (int64_t n = a; n < b; ++n) {
      const Column& c = at(n);
      if (c.node != n) missing |= uint64_t{1} << (n - t);
      else if (c.looks != looks_) stale |= uint64_t{1} << (n - t);
      else if (!c.lit) dull |= uint64_t{1} << (n - t);
    }
    const bool comes = waits && missing != 0;
    if (comes && (i > 0 || came_ > 0) && (left || came_ >= kComingCells || (look == Look::None && !there_.empty()))) {  // (None: a paint, after the frame's own look)
      left = true;
      continue;
    }
    if (waits) {
      if (thereTo == thereFrom) thereFrom = a, thereTo = b;
      else if (b == thereFrom) thereFrom = a;
      else if (a == thereTo) thereTo = b;
    }
    for (const auto& [l0, l1] : looked_)
      if (const int64_t x = std::max(a, l0), y = std::min(b, l1); y > x) missing |= changedIn(view, x, y) << (x - t);
    uint64_t todo = missing;
    if ((stale | dull) == 0 || look == Look::None) {
      dull = 0;
    } else if (i < lead || recoloured < most) {
      todo |= stale;
    } else {
      dull = 0;
      if (!std::exchange(more, true)) resume_ = t + shift_;
    }
    dull &= ~todo;
    if ((todo | dull) == 0) continue;
    const uint32_t cells = todo != 0 ? compose(store, view, t, todo, stamp) : 0;
    if (comes) came_ += cells;
    if ((todo & stale) != 0 && i >= lead) recoloured += cells;
    for (uint64_t m = dull; m != 0; m &= m - 1) {
      const uint32_t took = light(t + std::countr_zero(m), static_cast<size_t>(std::countr_zero(m)));
      if (i >= lead) recoloured += took;
      ++stats_.lit;
    }
    todo |= dull;
    uint64_t strokes = 0;
    if (marking_.any()) {
      if (layer_.empty()) layer_ = AlignedBuffer<uint32_t>(size_t{kTile} * kRows);
      for (uint64_t m = todo; m != 0; m &= m - 1) {
        const int64_t n = t + std::countr_zero(m);
        const double t0 = static_cast<double>(n) * node, t1 = static_cast<double>(n + 1) * node;
        const size_t place = static_cast<size_t>(std::countr_zero(m)) * kRows;
        bool laid = false;
        const uint32_t took = marking_.over(t0, t1, texels_.data() + place, layer_.data() + place, laid);
        if (laid) strokes |= m & ~(m - 1);
        at(n).did = marking_.did(t0, t1);
        if (((stale | dull) >> std::countr_zero(m) & 1u) != 0 && i >= lead) recoloured += took;
      }
    }
    if (texture_ != 0) {
      upload(texture_, texels_.data(), t, todo);
      lay(t, todo, strokes);
    }
    const TickSpan is{static_cast<double>(t + std::countr_zero(todo)) * node, static_cast<double>(t + 64 - std::countl_zero(todo)) * node};
    if (pieces.size() == 1) {  // (one for all between a loop's two ends, or between now and a page that comes in, and the land there was made again too)
      const double near_ = kTile * node;
      const auto beside = std::ranges::find_if(changes_, [&](const TickSpan& c) { return c.empty() || (is.from <= c.to + near_ && c.from <= is.to + near_); });
      if (beside == changes_.end()) changes_.push_back(is);
      else *beside = *beside | is;
    } else {
      changes_[tile.piece] = changes_[tile.piece] | is;
    }
  }
  shift_ = 0;
  if (waits && left) {  // (the filter reads half a column past the edges)
    constexpr TickSpan kAll = TickSpan::all();
    there_ = {thereFrom <= low ? kAll.from : static_cast<double>(thereFrom + 1) * node, thereTo >= high ? kAll.to : static_cast<double>(thereTo - 1) * node};
  } else {
    around_.reset(), there_ = TickSpan::all();
  }
  Change out;
  out.more = more || (waits && left);
  for (const TickSpan& c : changes_)
    if (!c.empty()) out.from = out.any() ? std::min(out.from, c.from) : c.from, out.to = std::max(out.to, c.to);
  return out;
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
  for (size_t i = 0; i < shown_.size() + kBeside; ++i)
    if (const uint32_t number = numberOf(i); number != Chain::kNone) {
      const int64_t early = earlierOf(i, first);
      view.blocks(number, (first - early) << shift, (last - early) << shift, static_cast<uint32_t>(level_), [&](const PrintStore::Block& b) {
        if (b.stamp <= oldest) return;
        const int64_t n0 = std::max(first, (b.column >> shift) + early), n1 = std::min(last, ((b.column + PrintStore::kChunkColumns - 1) >> shift) + 1 + early);
        for (int64_t n = n0; n < n1; ++n)
          if (b.stamps[static_cast<size_t>((((n - early) << shift) - b.column) >> (2 * b.level))].load(std::memory_order_acquire) > at(n).stamp)
            out |= uint64_t{1} << (n - first);
      });
    }
  return out;
}

uint32_t PrintPicture::compose(const PrintStore& store, const PrintStore::View& view, int64_t first, uint64_t todo, uint32_t stamp) {
  const size_t count = shown_.size(), prints = count + kBeside;
  const bool after = chain_.gain != Chain::kNone, sums = summed();
  levels_.assign(prints * kTile, nullptr);
  pans_.assign(prints * kTile, nullptr);
  outdated_.assign(prints * kTile, 0);
  printedAt_.assign(prints * kTile, 0);
  forgetLost();
  layers_.resize(count);
  if (moved_.size() < (count + 1) * kRows) moved_ = AlignedBuffer<float>((count + 1) * kRows);
  const auto shift = static_cast<uint32_t>(2 * level_);
  const int64_t a = first + std::countr_zero(todo), b = first + 64 - std::countl_zero(todo);
  for (uint64_t m = todo; m != 0; m &= m - 1) {
    const int64_t n = first + std::countr_zero(m);
    at(n) = Column{n, stamp, looks_};
  }
  for (size_t i = 0; i < prints; ++i) {
    const uint32_t revision = i < count ? shown_[i].source.revision : chain_.revision;
    const StillRights* const still = i < count ? shown_[i].source.still.get() : chain_.still.get();
    // Whether anything is printed there, and is still as it would sound: the sum says that where it is what is drawn.
    const bool counts = sums ? i == count + kSum : i < count;
    if (numberOf(i) == Chain::kNone || i == count + kIn) continue;  // (marksOf reads that one itself)
    const int64_t early = earlierOf(i, first);
    view.blocks(numberOf(i), (a - early) << shift, (b - early) << shift, static_cast<uint32_t>(level_), [&](const PrintStore::Block& k) {
      const int64_t n0 = std::max(a, (k.column >> shift) + early), n1 = std::min(b, ((k.column + PrintStore::kChunkColumns - 1) >> shift) + 1 + early);
      for (int64_t n = n0; n < n1; ++n) {
        const auto place = static_cast<size_t>(n - first);
        if ((todo >> place & 1u) == 0) continue;
        const auto from = static_cast<size_t>((((n - early) << shift) - k.column) >> (2 * k.level));  // (k.level: maybe coarser than asked)
        const uint32_t printedAt = k.revisions[from].load(std::memory_order_acquire);
        if (printedAt == 0) continue;
        Column& c = at(n);
        const bool before = outdatedIn(view, numberOf(i), printedAt, revision, still, n - early);
        if (counts) c.printed = true, c.outdated = c.outdated || before;
        if (before) outdated_[i * kTile + place] = 1;
        if (i < count) (before ? c.old : c.current) |= uint64_t{1} << i;
        printedAt_[i * kTile + place] = printedAt;
        if (!k.cells) continue;
        levels_[i * kTile + place] = k.levels + from * kRows;
        pans_[i * kTile + place] = k.pans + from * kRows;
        if (i < count) c.sound |= uint64_t{1} << i;
      }
    });
  }
  uint32_t cells = 0;
  const double ticks = nodeTicks();
  const int64_t early = earlierOf(0, first);
  for (uint64_t m = todo; m != 0; m &= m - 1) {
    const auto place = static_cast<size_t>(std::countr_zero(m));
    const int64_t node = first + static_cast<int64_t>(place), from = node - early;  // (where the parts and the gains are read)
    const double t0 = static_cast<double>(from) * ticks;
    uint32_t sounding = 0;
    const size_t gainHere = (count + kGain) * kTile + place, sumAt = (count + kSum) * kTile + place;
    doc::SideGains through;
    const bool chained = after && chainGain(store, levels_[gainHere], printedAt_[gainHere], t0, t0 + ticks, through);
    // Not known what the chain does there, or as it was before an edit: it says so, as an older print does.
    const bool unknown = after && (printedAt_[gainHere] == 0 || outdated_[gainHere] != 0);
    if (unknown && at(node).printed) at(node).outdated = true;
    if (chain_.in != Chain::kNone) cells += marksOf(store, view, node, from);  // (it uses sumParts_ too)
    sumParts_.clear();
    for (size_t i = 0; i < count; ++i) {
      const uint8_t* p = levels_[i * kTile + place];
      if (p == nullptr) continue;
      Shown& s = shown_[i];
      PrintLayer& y = layers_[sounding++];
      const bool own = s.source.number == chain_.added, before = sums ? outdated_[sumAt] != 0 : outdated_[i * kTile + place] != 0 || (unknown && !own);
      y = {p, s.gain, s.colour.data() + (before ? 4 * size_t{kRowGroups} : 0), s.lo, s.hi};
      const int8_t* const pans = pans_[i * kTile + place];
      const doc::SideGains over = overOf(s.source, through);
      uint64_t lost = 0;
      if (sums) {
        SumMixer::Part part{p, nullptr, s.blend.data() + (before ? 4 * size_t{kRowGroups} : 0), own};
        const doc::SideGains panned = besideOf(i, pans, over, part);
        if (s.source.now != nullptr || s.source.then != nullptr) {
          if (const uint32_t parts = partsAt(store, view, i, from, panned, y, lost); parts != 0) {
            // (what the edits make of it all in all, on what was printed)
            float* const by = moved_.data() + i * kRows;
            for (uint32_t r = 0; r < kRows; ++r) by[r] = p[r] != 0 ? store.levelPower(y.levels[r]) / store.levelPower(p[r]) : 1.0f;
            y.gain = by;
            cells += parts;
          } else cells += gainAt(i, printedAt_[i * kTile + place], t0, t0 + ticks, pans, panned, y, lost);
        }
        part.gain = y.gain != s.gain ? y.gain : part.beside;
        sumParts_.push_back(part);
        continue;
      }
      if (const uint32_t parts = partsAt(store, view, i, from, over, y, lost); parts != 0) cells += parts;
      else cells += gainAt(i, printedAt_[i * kTile + place], t0, t0 + ticks, pans, over, y, lost);
      if (chained && !own) cells += chainOn(i, y);
      if (lost == 0 || before) continue;
      if (s.patch != lost) {
        s.patch = lost;
        for (uint32_t g = 0; g < kRowGroups; ++g)
          std::copy_n(s.colour.data() + 4 * (size_t{(lost >> g & 1u) != 0 ? kRowGroups : 0u} + g), 4, s.patched.data() + 4 * size_t{g});
      }
      y.colour = s.patched.data();
    }
    if (!mixes()) {
      at(node).high = high_;
      cells += composeColumn(layers_.data(), sounding, texels_.data() + place * kRows, heightsAt(node), &by_, high_ ? colours_.data() + slotOf(node) * kRows : nullptr) + kColumnCells;
      if (chain_.in != Chain::kNone) SumMixer::hatch(marks_.data() + slotOf(node) * kRows, node, texels_.data() + place * kRows);
      continue;
    }
    const size_t line = slotOf(node) * kRows;
    if (sums)
      cells += kColumnCells + mixSum(store, sumParts_, levels_[sumAt], pans_[sumAt], printedAt_[sumAt], chained, t0, t0 + ticks, mixLevels_.data() + line,
                                     mixColours_.data() + line, nullptr);
    else cells += mixColumn(layers_.data(), sounding, mixLevels_.data() + line, mixColours_.data() + line) + kColumnCells;
    at(node).mixed = true;
    cells += light(node, place);
  }
  stats_.columns += static_cast<uint64_t>(std::popcount(todo));
  stats_.cells += cells;
  return cells;
}

// The chain's gain (chained_) on top of what is done to source `i`.
uint32_t PrintPicture::chainOn(size_t i, PrintLayer& y) {
  float* const out = moved_.data() + i * kRows;
  for (uint32_t r = 0; r < kRows; r += 8) _mm256_store_ps(out + r, _mm256_mul_ps(_mm256_loadu_ps(y.gain + r), _mm256_load_ps(chained_.data() + r)));
  bounds(1.0f, out, y.gainLo, y.gainHi);
  y.gain = out;
  return kRatioCells;
}

uint32_t PrintPicture::light(int64_t node, size_t place) {
  Column& c = at(node);
  c.lit = true;
  c.high = high_;
  uint32_t cells = kLightCells;
  const float* gain = nullptr;
  if (all_ != nullptr && c.sound != 0 && (gain = all_->still()) == nullptr) {
    float* const moved = moved_.data() + shown_.size() * kRows;  // (the last source's gain was used up)
    const double ticks = nodeTicks(), t0 = static_cast<double>(node) * ticks;
    cells += all_->over(t0, t0 + ticks, moved);
    gain = moved;
  }
  const size_t line = slotOf(node) * kRows;
  lightColumn(mixLevels_.data() + line, mixColours_.data() + line, gain, texels_.data() + place * kRows, heightsAt(node), &by_);
  if (chain_.in != Chain::kNone) SumMixer::hatch(marks_.data() + line, node, texels_.data() + place * kRows);
  return cells;
}

namespace {
constexpr int64_t kAllOfIt = std::numeric_limits<int64_t>::max();
// The first column a pass has not printed; `head`: where the writer is (−1: nobody follows it).
int64_t untilOf(const PrintPicture::Pass& p, int64_t head) noexcept {
  if (head < 0) return kAllOfIt;
  constexpr auto kColumn = static_cast<double>(PrintStore::kColumnTicks);
  const double at = static_cast<double>(head) * kColumn;
  const bool in = at + kColumn > p.from && at <= p.now + p.beside;
  if (!in) return p.over ? head : 0;
  // (It may have gone back a little before the playhead that is shown.)
  return p.end - p.now < p.beside && at - p.from < p.beside && p.now - at > p.beside ? kAllOfIt : head;
}
}  // namespace

double PrintPicture::heard(PrintStore& store, const Pass& pass, double hold) const {
  const PrintStore::View view = store.view(false);
  const auto at = [&](uint32_t number, int64_t later) {
    const int64_t head = view.head(number), until = untilOf(pass, head >= 0 ? std::max<int64_t>(0, head - later) : -1);
    return head < 0 ? -1.0 : until == kAllOfIt ? pass.now : std::clamp(static_cast<double>(until) * static_cast<double>(PrintStore::kColumnTicks), pass.from, pass.now);
  };
  const auto each = [&](auto&& f) {
    for (const Shown& s : shown_) f(at(s.source.number, 0));
    if (summed()) f(at(chain_.sum, earlier(pass.now, static_cast<double>(PrintStore::kColumnTicks))));
  };
  double most = -1.0;
  each([&](double x) { most = std::max(most, x); });
  double out = most;
  each([&](double x) { out = x >= most - hold ? std::min(out, x) : out; });
  return out;
}

double PrintPicture::front(PrintStore& store, double tick, double hold, uint16_t* sum, uint16_t* each, const Pass* pass) {
  const size_t count = shown_.size();
  std::fill_n(sum, kRows, uint16_t{0});
  std::fill_n(each, count * kRows, uint16_t{0});
  constexpr auto kColumn = static_cast<double>(PrintStore::kColumnTicks);
  const int64_t early = earlier(tick, kColumn);
  const auto c1 = static_cast<int64_t>(std::floor(tick / kColumn)) - early;
  const int64_t c0 = std::max<int64_t>(0, static_cast<int64_t>(std::floor((tick - hold) / kColumn)) - early);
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
      (void)composeColumn(layers, n, scratch_.data(), heights, &by_);
      return;
    }
    (void)mixColumn(layers, n, frontMix_.data(), scratch_.data() + kRows);
    lightColumn(frontMix_.data(), scratch_.data() + kRows, all, scratch_.data(), heights, &by_);
  };
  const PrintStore::View view = store.view(false);
  uint32_t sounding = 0;
  int64_t newest = -1;  // the end of the newest printed one of all sources
  // The newest printed column of `number` up to c1 (the blocks come in order).
  struct Printed {
    const uint8_t* levels = nullptr;
    const int8_t* pans = nullptr;
    uint32_t revision = 0;
    int64_t column = -1, end = -1;
  };
  const auto newestOf = [&](uint32_t number, int64_t later = 0) {  // (later: so much behind the others, and told as if it were not)
    Printed out;
    int64_t a = c0 + later, b = c1 + later;
    if (const int64_t head = pass != nullptr ? view.head(number) : -1; head >= 0) {
      const int64_t until = untilOf(*pass, std::max<int64_t>(0, head - later));
      if (until != kAllOfIt) b = std::min(b, until + later - 1);
      a = std::max(a, static_cast<int64_t>(std::floor(std::max(pass->from, 0.0) / kColumn)) + later);
    }
    if (b < a) return out;
    view.blocks(number, a, b + 1, 0, [&](const PrintStore::Block& k) {
      const int64_t wide = PrintStore::span(k.level);
      for (int64_t p = std::min<int64_t>(int64_t{k.columns} - 1, (b - k.column) / wide); p >= 0 && k.column + (p + 1) * wide > a; --p) {
        const uint32_t r = k.revisions[static_cast<size_t>(p)].load(std::memory_order_acquire);
        if (r == 0) continue;
        const size_t cell = static_cast<size_t>(p) * kRows;
        out = {k.cells ? k.levels + cell : nullptr, k.cells ? k.pans + cell : nullptr, r, k.column + p * wide - later, k.column + (p + 1) * wide - later};
        return;
      }
    });
    return out;
  };
  const auto tickOf = [&](int64_t column) { return static_cast<double>(column) * kColumn; };
  bool chained = false;
  doc::SideGains through;
  if (chain_.gain != Chain::kNone)
    if (const Printed g = newestOf(chain_.gain); g.levels != nullptr) chained = chainGain(store, g.levels, g.revision, tickOf(g.column), tickOf(g.column + 1), through);
  sumParts_.clear();
  std::vector<size_t>& places = sumPlaces_;
  places.clear();
  for (size_t i = 0; i < count; ++i) {
    const Shown& s = shown_[i];
    const Printed p = newestOf(s.source.number);
    newest = std::max(newest, p.end);
    if (p.levels == nullptr) continue;
    PrintLayer& y = layers_[sounding++];
    y = {p.levels, s.gain, s.colour.data(), s.lo, s.hi};
    uint64_t lost = 0;
    const bool own = s.source.number == chain_.added;
    doc::SideGains over = overOf(s.source, through);
    SumMixer::Part part{p.levels, nullptr, s.blend.data(), own};
    if (summed()) over = besideOf(i, p.pans, over, part);
    (void)gainAt(i, p.revision, tickOf(p.column), tickOf(p.column + 1), p.pans, over, y, lost);
    if (summed()) {
      part.gain = y.gain != s.gain ? y.gain : part.beside;
      sumParts_.push_back(part);
      places.push_back(i);
      continue;
    }
    if (chained && !own) (void)chainOn(i, y);
    high(&y, 1, each + i * kRows);
  }
  if (summed()) {
    const Printed whole = newestOf(chain_.sum, early);
    if (whole.levels == nullptr) return whole.revision == 0 ? -1.0 : tickOf(whole.end + early);
    if (shares_.size() < count * kRows) shares_ = AlignedBuffer<float>(count * kRows);
    (void)mixSum(store, sumParts_, whole.levels, whole.pans, whole.revision, chained, tickOf(whole.column), tickOf(whole.column + 1), frontMix_.data(),
                 scratch_.data() + kRows, shares_.data());
    lightColumn(frontMix_.data(), scratch_.data() + kRows, all, scratch_.data(), sum, &by_);
    for (size_t k = 0; k < places.size(); ++k)
      for (uint32_t r = 0; r < kRows; ++r) each[places[k] * kRows + r] = static_cast<uint16_t>(65535.0f * shares_.data()[k * kRows + r] + 0.5f);
    return tickOf(whole.end + early);
  }
  if (sounding != 0) high(layers_.data(), sounding, sum);
  return newest < 0 ? -1.0 : static_cast<double>(newest) * kColumn;
}

// The columns `todo` of the tile at `first` were made: `strokes` of them have something in layer_, the others have nothing any more.
void PrintPicture::lay(int64_t first, uint64_t todo, uint64_t strokes) {
  if (strokes_ == 0) {
    if (strokes == 0) return;
    if (auto t = pool_->create(kRows, textureColumns_ + 2, ui::TextureFilter::Linear); t.ok()) strokes_ = *t;  // (it is empty)
    if (strokes_ == 0) return;
    laid_.assign(ring_.size(), 0), laidCount_ = 0;
  }
  uint64_t send = strokes;
  for (uint64_t m = todo; m != 0; m &= m - 1) {
    const auto k = static_cast<size_t>(std::countr_zero(m));
    const bool is = (strokes >> k & 1u) != 0;
    uint8_t& was = laid_[slotOf(first + static_cast<int64_t>(k))];
    if (!is && was != 0) {
      if (layer_.empty()) layer_ = AlignedBuffer<uint32_t>(size_t{kTile} * kRows);
      std::fill_n(layer_.data() + k * kRows, kRows, 0u), send |= uint64_t{1} << k;
    }
    laidCount_ += (is ? 1u : 0u), laidCount_ -= was;
    was = is ? 1 : 0;
  }
  if (send != 0) upload(strokes_, layer_.data(), first, send);
}

void PrintPicture::upload(ui::TextureId to, const uint32_t* texels, int64_t first, uint64_t todo) {
  auto put = [&](uint32_t line, uint32_t place, uint32_t lines) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(texels + size_t{place} * kRows);
    (void)pool_->update(to, ui::TextureRect{0, line, kRows, lines}, {bytes, size_t{lines} * kRows * 4});
    ++stats_.uploads;
  };
  const auto size = static_cast<uint32_t>(ring_.size());
  const auto base = static_cast<uint32_t>(slotOf(first));  // (a tile never wraps)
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
  if (!(row1 > row0)) return;
  const auto at = [&](double tick, double row) { return ui::Vec2{span.x(tick), y1 + (y0 - y1) * static_cast<float>((row - row0) / (row1 - row0))}; };
  dl.pushClip({span.x0, y0, span.x1, y1});
  quads(dl, texture_, span, row0, row1, 1, 1.0f, at);
  if (laidCount_ != 0) quads(dl, strokes_, span, row0, row1, 1, 1.0f, at);
  dl.popClip();
}

void PrintPicture::drawStrokes(ui::DrawList& dl, const Span& span, double row0, double row1, float alpha, const std::function<ui::Vec2(double, double)>& at) const {
  if (laidCount_ != 0 && alpha > 0.0f && row1 > row0) quads(dl, strokes_, span, row0, row1, 8, alpha, at);
}

void PrintPicture::quads(ui::DrawList& dl, ui::TextureId texture, const Span& span, double row0, double row1, int parts, float alpha, const std::function<ui::Vec2(double, double)>& at) const {
  if (texture == 0 || level_ < 0) return;
  const double node = nodeTicks();
  const auto size = static_cast<int64_t>(ring_.size());
  const int64_t n0 = std::max<int64_t>(0, static_cast<int64_t>(std::floor(span.from / node)));
  const int64_t n1 = static_cast<int64_t>(std::ceil(span.to() / node));
  const ui::BlendMode blend = dl.blend();
  const ui::TextureId before = dl.texture();
  dl.setBlend(ui::BlendMode::Premultiplied);
  dl.setTexture(texture);
  const auto a8 = static_cast<uint8_t>(std::lround(255.0f * std::clamp(alpha, 0.0f, 1.0f)));
  const ui::Rgba ink = ui::rgba(a8, a8, a8, a8);
  const auto side = static_cast<uint32_t>(parts);
  for (int64_t a = n0; a < n1;) {
    const int64_t place = a & (size - 1), b = std::min(n1, a + size - place);
    dl.primReserve(6 * side * side, (side + 1) * (side + 1));
    const uint32_t i = dl.vtxCurrentIdx();
    for (int y = 0; y <= parts; ++y)
      for (int x = 0; x <= parts; ++x) {
        const double column = static_cast<double>(b - a) * x / parts, row = row1 + (row0 - row1) * y / parts;
        dl.primWriteVtx(at((static_cast<double>(a) + column) * node, row), {static_cast<float>(row / kRows), static_cast<float>((static_cast<double>(place + 1) + column) / static_cast<double>(size + 2))}, ink);
      }
    for (uint32_t y = 0; y < side; ++y)
      for (uint32_t x = 0; x < side; ++x) {
        const uint32_t k = i + y * (side + 1) + x;
        for (const uint32_t v : {k, k + 1, k + side + 2, k, k + side + 2, k + side + 1}) dl.primWriteIdx(v);
      }
    a = b;
  }
  dl.setTexture(before);
  dl.setBlend(blend);
}

}  // namespace pq::views::visualizer
