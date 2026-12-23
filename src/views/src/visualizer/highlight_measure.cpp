#include "highlight_measure.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace pq::views::visualizer {

using dsp::PrintStore;

namespace {
constexpr double kColumn = static_cast<double>(PrintStore::kColumnTicks);
}

bool HighlightMeasure::setSources(std::vector<Source> sources, bool others) {
  if (sources == sources_ && !others) return false;
  sources_ = std::move(sources);
  if (!others) return true;
  kept_.clear();
  covered_.clear();
  gains_.clear();
  forget();
  return true;
}

bool HighlightMeasure::setGains(std::span<const PrintPicture::Source> sources, RowGainPtr all, const PrintPicture::Chain& chain) {
  std::vector<Gain> next;
  if (sources.size() == sources_.size())
    for (const PrintPicture::Source& s : sources) next.push_back({s.now, s.then});
  if (std::none_of(next.begin(), next.end(), [](const Gain& g) { return g.any(); })) next.clear();
  if (next == gains_ && all == all_ && chain == chain_) return false;
  chain_ = chain;
  gains_ = std::move(next);
  all_ = std::move(all);
  return true;
}

void HighlightMeasure::chained(const PrintStore::View& view, StereoPane::Columns time, float* out) {
  if (by_.size() == 0) by_ = AlignedBuffer<float>(2 * size_t{kRows});
  float *const sum = by_.data(), *const edit = sum + kRows;
  std::fill_n(sum, kRows, 0.0f);
  const PrintStore& store = port_.prints();
  double wide = 0.0;
  uint32_t revision = 0;
  uint32_t level = 0;
  while (level + 1 < PrintStore::kLevels && time.c1 - time.c0 >= 8 * PrintStore::span(level + 1)) ++level;
  view.blocks(chain_.gain, time.c0, time.c1, level, [&](const PrintStore::Block& b) {
    if (!b.cells) return;
    const int64_t span = PrintStore::span(b.level);
    for (int64_t k = std::max<int64_t>(0, (time.c0 - b.column) / span); k < b.columns && b.column + k * span < time.c1; ++k) {
      const uint32_t r = b.revisions[k].load(std::memory_order_acquire);
      if (r == 0) continue;
      const uint8_t* cells = b.levels + static_cast<size_t>(k) * kRows;
      for (uint32_t x = 0; x < kRows; ++x) sum[x] += store.levelPower(cells[x]);
      wide += 1.0, revision = r;
    }
  });
  if (wide == 0.0) return;  // (never printed after it: as before it)
  const float per = std::pow(10.0f, -0.1f * VisualizerChain::kGainDb) / static_cast<float>(wide);
  const RowGain* then = nullptr;
  const bool edited = gainThen(chain_.then.get(), revision, then) && chain_.now.get() != then;
  if (edited) (void)ratio_.over(chain_.now.get(), then, static_cast<double>(time.c0) * kColumn, static_cast<double>(time.c1) * kColumn, edit);
  for (uint32_t x = 0; x < kRows; ++x) out[x] *= per * sum[x] * (edited ? edit[x] : 1.0f);
}

const float* HighlightMeasure::rowWeights(const PrintStore::View& view, size_t i, uint32_t revision, StereoPane::Columns time) {
  const RowGain *now = nullptr, *then = nullptr;
  if (i < gains_.size() && gainThen(gains_[i].then.get(), revision, then)) now = gains_[i].now.get();
  if (now == then && all_ == nullptr && !chains(i)) return nullptr;
  if (weights_.size() == 0) weights_ = AlignedBuffer<float>(2 * size_t{kRows});
  const double t0 = static_cast<double>(time.c0) * kColumn, t1 = static_cast<double>(time.c1) * kColumn;
  float *out = weights_.data(), *moved = out + kRows;
  (void)ratio_.over(now, then, t0, t1, out);
  if (all_ != nullptr) {
    const float* by = all_->still();
    if (by == nullptr) (void)all_->over(t0, t1, moved), by = moved;
    for (uint32_t r = 0; r < kRows; ++r) out[r] *= by[r];
  }
  if (chains(i)) chained(view, time, out);
  return out;
}

double HighlightMeasure::energy(const PrintStore::View& view, size_t i) {
  const uint32_t source = sources_[i].source;
  if (!weighed(i)) return view.energy(source, regions_);
  static const Gain kNone;
  const Gain& g = i < gains_.size() ? gains_[i] : kNone;
  const bool moves = chains(i) || (all_ != nullptr && all_->still() == nullptr) || (g.now != nullptr && g.now->still() == nullptr) ||
                     (g.then != nullptr && std::any_of(g.then->begin(), g.then->end(), [](const PrintedGain& x) { return x.gain != nullptr && x.gain->still() == nullptr; }));
  const int64_t most = moves ? std::max<int64_t>(1, (span_.c1 - span_.c0 + kPieces - 1) / kPieces) : span_.c1 - span_.c0;
  const auto same = [&](uint32_t a, uint32_t b) {  // heard through the same EQ
    if (a == b || g.then == nullptr) return true;
    const RowGain *x = nullptr, *y = nullptr;
    const bool ka = gainThen(g.then.get(), a, x), kb = gainThen(g.then.get(), b, y);
    return x == y && ka == kb;
  };
  double sum = 0.0;
  for (int64_t c = span_.c0; c < span_.c1;) {
    uint32_t revision = 0;  // (columns that were never printed hold nothing: they belong to any stretch)
    int64_t end = c;
    for (const int64_t stop = std::min(span_.c1, c + most); end < stop; ++end) {
      const uint32_t r = view.revision(source, end);
      if (r == 0) continue;
      if (revision == 0) revision = r;
      else if (!same(revision, r)) break;
    }
    if (revision != 0) {
      const auto a = static_cast<Ticks>(c) * PrintStore::kColumnTicks, b = static_cast<Ticks>(end) * PrintStore::kColumnTicks;
      piece_.clear();
      for (PrintStore::Region x : regions_) {
        x.from = std::max(x.from, a), x.to = std::min(x.to, b);
        if (x.to > x.from) piece_.push_back(x);
      }
      if (!piece_.empty()) sum += view.energy(source, piece_, rowWeights(view, i, revision, {c, end}));
    }
    c = end;
  }
  return sum;
}

// ---- the song ------------------------------------------------------------------------------------------------------------

void HighlightMeasure::begin(const HighlightShape& shape) {
  const HighlightShape::Bounds& b = shape.bounds();
  regions(shape, regions_, strips_);
  span_ = {static_cast<int64_t>(std::floor(std::max(0.0, b.x0) / kColumn)), static_cast<int64_t>(std::ceil(std::max(0.0, b.x1) / kColumn))};
  ticks_ = std::max(1.0, b.x1 - b.x0);
  // VS.15: what goes into a sum that is heard later lies that much earlier.
  if (const double middle = 0.5 * (b.x0 + b.x1); !chain_.late.none()) {
    const int64_t early = std::llround((middle - chain_.late.lane(middle)) / kColumn);
    span_ = {std::max<int64_t>(0, span_.c0 - early), std::max<int64_t>(0, span_.c1 - early)};
    for (PrintStore::Region& r : regions_) r.from -= early * PrintStore::kColumnTicks, r.to -= early * PrintStore::kColumnTicks;
  }
  stamp_ = port_.prints().stamp();
  building_.rows.clear();
  next_ = 0;
}

bool HighlightMeasure::step() {
  if (!busy()) return false;
  const PrintStore::View view = port_.prints().view(false);
  int64_t left = kColumnsAFrame;
  for (; next_ < sources_.size() && left > 0; ++next_, left -= span_.c1 - span_.c0 + kColumnsASource) {
    SourceShare s;
    s.source = static_cast<uint32_t>(next_);
    s.power = energy(view, next_) / ticks_;
    coverage(view, sources_[next_].source, sources_[next_].revision, span_.c0, span_.c1, s, sources_[next_].still.get());
    building_.rows.push_back(s);
  }
  if (next_ < sources_.size()) return false;
  next_ = kIdle;
  building_.finish();
  std::swap(shares_, building_);
  return true;
}

bool HighlightMeasure::changed() const {
  if (port_.prints().stamp() == stamp_) return false;
  bool newer = false;
  const PrintStore::View view = port_.prints().view(false);
  for (const Source& s : sources_)
    view.blocks(s.source, span_.c0, span_.c1, PrintStore::kLevels - 1, [&](const PrintStore::Block& b) { newer = newer || b.stamp > stamp_; });
  return newer;
}

// ---- the stereo image ----------------------------------------------------------------------------------------------------

void HighlightMeasure::readSound(StereoPane& pane, double now) {
  parts_.clear();
  covered_.clear();
  if (!pane.playing()) {
    const StereoPane::Columns all = pane.shownTime();
    // (In pieces where an EQ weighs them: what was heard through another one gets another weight.)
    const int64_t slice = gains_.empty() && chain_.gain == PrintPicture::Chain::kNone && (all_ == nullptr || all_->still() != nullptr) ? std::max<int64_t>(1, all.c1 - all.c0) : std::max(kSlice, (all.c1 - all.c0 + kMostSlices - 1) / kMostSlices);
    for (int64_t c = all.c0; c < all.c1; c += slice) parts_.push_back({{c, std::min(all.c1, c + slice)}, 0});
  } else {
    // What was played, joined where it ran on.
    struct Run {
      double a, b;
      uint32_t since;
    };
    std::vector<Run> runs;
    pane.played().spans(now - kBehind - kSeconds, now - kBehind, [&](double a, double b, uint32_t since) {
      if (!runs.empty() && std::fabs(runs.back().b - a) < 1.0) runs.back().b = b;
      else runs.push_back({a, b, since});
    });
    double columns = 0.0;
    for (const Run& r : runs) columns += (r.b - r.a) / kColumn;
    int64_t slice = kSlice;
    while (columns > static_cast<double>(slice * kMostSlices)) slice *= 2;
    for (const Run& r : runs)
      for (auto c = static_cast<int64_t>(r.a / kColumn), end = static_cast<int64_t>(r.b / kColumn); c < end;) {
        const int64_t to = std::min(end, (c / slice + 1) * slice);
        parts_.push_back({{c, to}, r.since});
        c = to;
      }
  }
  const PrintStore::View view = port_.prints().view(false);
  kept_.resize(sources_.size());
  std::vector<std::unique_ptr<Kept>> next;
  for (size_t i = 0; i < sources_.size(); ++i) {
    next.clear();
    for (const Part& p : parts_) {
      uint32_t newest = 0, count = 0, revision = 0;
      view.blocks(sources_[i].source, p.time.c0, p.time.c1, 0, [&](const PrintStore::Block& b) {
        const int64_t span = PrintStore::span(b.level);
        for (int64_t k = std::max<int64_t>(0, (p.time.c0 - b.column) / span); k < b.columns && b.column + k * span < p.time.c1; ++k)
          if (const uint32_t s = b.stamps[k].load(std::memory_order_acquire); s > p.since) {
            newest = std::max(newest, s), ++count;
            revision = std::max(revision, b.revisions[k].load(std::memory_order_relaxed));
          }
      });
      const auto it = std::find_if(kept_[i].begin(), kept_[i].end(), [&](const std::unique_ptr<Kept>& k) { return k != nullptr && k->part.time == p.time; });
      std::unique_ptr<Kept> k;
      if (it != kept_[i].end()) k = std::move(*it);
      const float* weight = rowWeights(view, i, revision, p.time);
      const bool same = k != nullptr && k->newest == newest && k->count == count && !k->weighted && weight == nullptr;
      if (k == nullptr && !spare_.empty()) k = std::move(spare_.back()), spare_.pop_back();
      if (k == nullptr) k = std::make_unique<Kept>();
      if (!same) {
        pane.slice(view, sources_[i].source, p.time, p.since, weight, k->sound);
        ++read_;
      }
      k->part = p, k->newest = newest, k->count = count, k->weighted = weight != nullptr;
      next.push_back(std::move(k));
    }
    for (std::unique_ptr<Kept>& k : kept_[i])
      if (k != nullptr) spare_.push_back(std::move(k));
    std::swap(kept_[i], next);
  }
  if (!pane.playing() && !parts_.empty())
    for (const Source& s : sources_) {
      covered_.emplace_back();
      coverage(view, s.source, s.revision, parts_.front().time.c0, parts_.back().time.c1, covered_.back(), s.still.get());
    }
}

void HighlightMeasure::weigh(const HighlightShape& shape) {
  mask_.set(shape);
  shares_.rows.clear();
  double columns = 0.0;
  for (const Part& p : parts_) columns += static_cast<double>(p.time.c1 - p.time.c0);
  for (size_t i = 0; i < kept_.size() && columns > 0.0; ++i) {
    SourceShare s;
    if (i < covered_.size()) s = covered_[i];
    s.source = static_cast<uint32_t>(i);
    for (const std::unique_ptr<Kept>& k : kept_[i]) s.power += static_cast<double>(k->part.time.c1 - k->part.time.c0) / columns * mask_.power(k->sound);
    shares_.rows.push_back(s);
  }
  shares_.finish();
}

}  // namespace pq::views::visualizer
