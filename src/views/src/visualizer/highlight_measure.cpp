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
  forget();
  return true;
}

const float* HighlightMeasure::rowWeights(const Source&, StereoPane::Columns) const noexcept { return nullptr; }

// ---- the song ------------------------------------------------------------------------------------------------------------

void HighlightMeasure::begin(const HighlightShape& shape) {
  const HighlightShape::Bounds& b = shape.bounds();
  regions(shape, regions_, strips_);
  span_ = {static_cast<int64_t>(std::floor(std::max(0.0, b.x0) / kColumn)), static_cast<int64_t>(std::ceil(std::max(0.0, b.x1) / kColumn))};
  ticks_ = std::max(1.0, b.x1 - b.x0);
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
    s.power = view.energy(sources_[next_].source, regions_, rowWeights(sources_[next_], span_)) / ticks_;
    coverage(view, sources_[next_].source, sources_[next_].revision, span_.c0, span_.c1, s);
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
    parts_.push_back({pane.shownTime(), 0});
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
      uint32_t newest = 0, count = 0;
      view.blocks(sources_[i].source, p.time.c0, p.time.c1, 0, [&](const PrintStore::Block& b) {
        const int64_t span = PrintStore::span(b.level);
        for (int64_t k = std::max<int64_t>(0, (p.time.c0 - b.column) / span); k < b.columns && b.column + k * span < p.time.c1; ++k)
          if (const uint32_t s = b.stamps[k].load(std::memory_order_acquire); s > p.since) newest = std::max(newest, s), ++count;
      });
      const auto it = std::find_if(kept_[i].begin(), kept_[i].end(), [&](const std::unique_ptr<Kept>& k) { return k != nullptr && k->part.time == p.time; });
      std::unique_ptr<Kept> k;
      if (it != kept_[i].end()) k = std::move(*it);
      const float* weight = rowWeights(sources_[i], p.time);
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
  if (!pane.playing())
    for (const Source& s : sources_) {
      covered_.emplace_back();
      coverage(view, s.source, s.revision, parts_[0].time.c0, parts_[0].time.c1, covered_.back());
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
