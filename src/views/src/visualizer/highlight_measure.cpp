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
  weights_.clearSources();
  forget();
  return true;
}

bool HighlightMeasure::setGains(std::span<const PrintPicture::Source> sources, RowGainPtr all, const PrintPicture::Chain& chain) {
  const bool each = weights_.setSources(sources.size() == sources_.size() ? sources : std::span<const PrintPicture::Source>{});
  return weights_.setAll(std::move(all), chain) || each;
}

double HighlightMeasure::energy(const PrintStore::View& view, size_t i) {
  const uint32_t source = sources_[i].source;
  if (!weights_.any(i, source)) return view.energy(source, regions_);
  double sum = 0.0;
  const int64_t most = std::max<int64_t>(1, (columns_ + kPieces - 1) / kPieces);
  for (const GridColumns& span : spans_)
    weights_.pieces(view, i, source, span, most, [&](GridColumns t, const float* weight) {
      const auto a = static_cast<Ticks>(t.c0) * PrintStore::kColumnTicks, b = static_cast<Ticks>(t.c1) * PrintStore::kColumnTicks;
      piece_.clear();
      for (PrintStore::Region x : regions_) {
        x.from = std::max(x.from, a), x.to = std::min(x.to, b);
        if (x.to > x.from) piece_.push_back(x);
      }
      if (!piece_.empty()) sum += view.energy(source, piece_, weight, weights_.lean());
    });
  return sum;
}

// ---- the song ------------------------------------------------------------------------------------------------------------

void HighlightMeasure::begin(const HighlightShape& shape) {
  regions(shape, regions_, strips_);
  spans_.clear();
  ticks_ = 0.0;
  for (const HighlightShape::Time& t : shape.times()) {
    spans_.push_back({static_cast<int64_t>(std::floor(std::max(0.0, t.x0) / kColumn)), static_cast<int64_t>(std::ceil(std::max(0.0, t.x1) / kColumn))});
    ticks_ += t.x1 - t.x0;
  }
  ticks_ = std::max(1.0, ticks_);
  // VS.15: what goes into a sum that is heard later lies that much earlier.
  if (const double middle = 0.5 * (shape.time().x0 + shape.time().x1); !weights_.late().none()) {
    const int64_t early = std::llround((middle - weights_.late().lane(middle)) / kColumn);
    for (GridColumns& span : spans_) span = {std::max<int64_t>(0, span.c0 - early), std::max<int64_t>(0, span.c1 - early)};
    for (PrintStore::Region& r : regions_) r.from -= early * PrintStore::kColumnTicks, r.to -= early * PrintStore::kColumnTicks;
  }
  columns_ = 0;
  for (const GridColumns& span : spans_) columns_ += span.c1 - span.c0;
  stamp_ = port_.prints().stamp();
  weights_.begin();
  building_.rows.clear();
  next_ = 0;
}

bool HighlightMeasure::step() {
  if (!busy()) return false;
  const PrintStore::View view = port_.prints().view(false);
  int64_t left = kColumnsAFrame;
  for (; next_ < sources_.size() && left > 0; ++next_, left -= columns_ + kColumnsASource) {
    SourceShare s;
    s.source = static_cast<uint32_t>(next_);
    s.power = energy(view, next_) / ticks_;
    float missing = 0.0f, gaveUp = 0.0f, outdated = 0.0f;
    for (const GridColumns& span : spans_) {
      coverage(view, sources_[next_].source, sources_[next_].revision, span.c0, span.c1, s, sources_[next_].still.get());
      const float part = columns_ > 0 ? static_cast<float>(static_cast<double>(span.c1 - span.c0) / static_cast<double>(columns_)) : 0.0f;
      missing += part * s.missing, gaveUp += part * s.gaveUp, outdated += part * s.outdated;
    }
    s.missing = missing, s.gaveUp = gaveUp, s.outdated = outdated;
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
    for (const GridColumns& span : spans_)
      view.blocks(s.source, span.c0, span.c1, PrintStore::kLevels - 1, [&](const PrintStore::Block& b) { newer = newer || b.stamp > stamp_; });
  return newer;
}

// ---- the stereo image ----------------------------------------------------------------------------------------------------

void HighlightMeasure::readSound(StereoPane& pane, double now) {
  parts_.clear();
  covered_.clear();
  if (!pane.playing()) {
    parts_.push_back({weights_.under(pane.shownTime()), 0});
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
  const bool playing = pane.playing();
  weights_.begin();
  kept_.resize(sources_.size());
  std::vector<std::unique_ptr<Kept>> next;
  for (size_t i = 0; i < sources_.size(); ++i) {
    next.clear();
    for (const Part& p : parts_) {
      const uint32_t since = sources_[i].silenced ? 0 : p.since;
      uint32_t newest = 0, count = 0, revision = 0;
      view.blocks(sources_[i].source, p.time.c0, p.time.c1, 0, [&](const PrintStore::Block& b) {
        const int64_t span = PrintStore::span(b.level);
        for (int64_t k = std::max<int64_t>(0, (p.time.c0 - b.column) / span); k < b.columns && b.column + k * span < p.time.c1; ++k)
          if (const uint32_t s = b.stamps[k].load(std::memory_order_acquire); s > since) {
            newest = std::max(newest, s), ++count;
            revision = std::max(revision, b.revisions[k].load(std::memory_order_relaxed));
          }
      });
      const auto it = std::find_if(kept_[i].begin(), kept_[i].end(), [&](const std::unique_ptr<Kept>& k) { return k != nullptr && k->part.time == p.time; });
      std::unique_ptr<Kept> k;
      if (it != kept_[i].end()) k = std::move(*it);
      const float* weight = playing ? weights_.of(view, i, sources_[i].source, revision, p.time) : nullptr;
      const float lean = playing ? weights_.lean() : 0.0f;
      const bool weighted = playing ? weight != nullptr : weights_.any(i, sources_[i].source);
      const bool same = k != nullptr && k->newest == newest && k->count == count && !k->weighted && !weighted;
      if (k == nullptr && !spare_.empty()) k = std::move(spare_.back()), spare_.pop_back();
      if (k == nullptr) k = std::make_unique<Kept>();
      if (!same) {
        if (!playing) pane.slice(view, sources_[i].source, p.time, weights_, i, k->sound);
        else pane.slice(view, sources_[i].source, p.time, since, weight, lean, k->sound);
        ++read_;
      }
      k->part = p, k->newest = newest, k->count = count, k->weighted = weighted;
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
  if (!pane.playing() || std::none_of(sources_.begin(), sources_.end(), [](const Source& s) { return s.silenced; })) return;
  // Of who is not heard now it is to be said as if it stood still.
  covered_.resize(sources_.size());
  double columns = 0.0;
  for (const Part& p : parts_) columns += static_cast<double>(p.time.c1 - p.time.c0);
  for (size_t i = 0; i < sources_.size(); ++i) {
    if (!sources_[i].silenced) continue;
    for (const Part& p : parts_) {
      SourceShare s;
      coverage(view, sources_[i].source, sources_[i].revision, p.time.c0, p.time.c1, s, sources_[i].still.get());
      const auto part = static_cast<float>(static_cast<double>(p.time.c1 - p.time.c0) / columns);
      covered_[i].missing += part * s.missing, covered_[i].outdated += part * s.outdated;
    }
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
