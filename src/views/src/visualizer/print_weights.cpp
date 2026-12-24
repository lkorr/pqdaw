#include "print_weights.h"

#include <cmath>
#include <utility>

namespace pq::views::visualizer {

using dsp::PrintStore;

namespace {
constexpr double kColumn = static_cast<double>(PrintStore::kColumnTicks);
float* rows(AlignedBuffer<float>& b) {
  if (b.size() == 0) b = AlignedBuffer<float>(kRows);
  return b.data();
}
}  // namespace

bool PrintWeights::setSources(std::span<const PrintPicture::Source> sources) {
  std::vector<Gain> next;
  next.reserve(sources.size());
  for (const PrintPicture::Source& s : sources) next.push_back({s.now, s.then, s.over});
  if (std::none_of(next.begin(), next.end(), [](const Gain& g) { return g.any(); })) next.clear();
  if (next == gains_) return false;
  gains_ = std::move(next);
  return true;
}

bool PrintWeights::setAll(RowGainPtr all, const PrintPicture::Chain& chain) {
  if (all == all_ && chain == chain_) return false;
  all_ = std::move(all);
  chain_ = chain;
  begin();
  return true;
}

bool PrintWeights::moves(size_t i, uint32_t source) const noexcept {
  if (goesThrough(source) || (all_ != nullptr && all_->still() == nullptr)) return true;
  if (i >= gains_.size()) return false;
  const Gain& g = gains_[i];
  return (g.now != nullptr && g.now->still() == nullptr) ||
         (g.then != nullptr && std::any_of(g.then->begin(), g.then->end(), [](const PrintedGain& x) { return x.gain != nullptr && x.gain->still() == nullptr; }));
}

GridColumns PrintWeights::under(GridColumns time) const noexcept {
  if (chain_.late.none()) return time;
  const double middle = 0.5 * static_cast<double>(time.c0 + time.c1) * kColumn;
  const int64_t early = std::llround((middle - chain_.late.lane(middle)) / kColumn);
  return {std::max<int64_t>(0, time.c0 - early), std::max<int64_t>(0, time.c1 - early)};
}

SourceShare PrintWeights::chainAge(const PrintStore::View& view, GridColumns time) const {
  SourceShare s;
  if (after()) coverage(view, chain_.gain, chain_.revision, time.c0, time.c1, s, chain_.still.get());
  return s;
}

void PrintWeights::addChain(const PrintStore::View& view, GridColumns time, float* out, doc::SideGains& sides) {
  float *const sum = rows(sum_), *const edit = rows(edit_);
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
  if (edited) (void)ratio_.over(chain_.now.get(), then, static_cast<double>(time.c0) * kColumn, static_cast<double>(time.c1) * kColumn, edit, sides);
  for (uint32_t x = 0; x < kRows; ++x) out[x] *= per * sum[x] * (edited ? edit[x] : 1.0f);
}

const float* PrintWeights::shared(const PrintStore::View& view, bool withChain, GridColumns time, doc::SideGains& sides) {
  const float* const still = all_ != nullptr ? all_->still() : nullptr;
  if (!withChain && still != nullptr) return still;
  // (Asked for source after source, each time stretch after stretch.)
  for (size_t k = 1; k <= kept_; ++k)
    if (const size_t n = (at_ + k) % kept_; shared_[n].time == time && shared_[n].chain == withChain) return sides = shared_[n].sides, shared_[at_ = n].by.data();
  if (kept_ < kKept) {
    at_ = kept_++;
    if (at_ == shared_.size()) shared_.emplace_back();
  } else {
    at_ = (at_ + 1) % kKept;
  }
  Shared& s = shared_[at_];
  s.time = time, s.chain = withChain, s.sides = {};
  float* const out = rows(s.by);
  if (still != nullptr) std::copy_n(still, kRows, out);
  else if (all_ != nullptr) (void)all_->over(static_cast<double>(time.c0) * kColumn, static_cast<double>(time.c1) * kColumn, out);
  else std::fill_n(out, kRows, 1.0f);
  if (withChain) addChain(view, time, out, s.sides);
  sides = s.sides;
  return out;
}

const float* PrintWeights::of(const PrintStore::View& view, size_t i, uint32_t source, uint32_t revision, GridColumns time) {
  lost_ = 0;
  const RowGain *now = nullptr, *then = nullptr;
  if (i < gains_.size() && gainThen(gains_[i].then.get(), revision, then)) now = gains_[i].now.get();
  doc::SideGains chain, own;
  const float* const by = all_ != nullptr || goesThrough(source) ? shared(view, goesThrough(source), time, chain) : nullptr;
  const doc::SideGains over = chain * chain_.sides * (i < gains_.size() ? gains_[i].over : doc::SideGains{});
  lean_ = 0.0f;
  if (now == then && over.one()) return by;
  float* const out = rows(own_);
  (void)ratio_.over(now, then, static_cast<double>(time.c0) * kColumn, static_cast<double>(time.c1) * kColumn, out, own, &lost_);
  own = own * over;
  lean_ = own.lean();
  if (const float flat = own.flat(); flat != 1.0f)
    for (uint32_t r = 0; r < kRows; ++r) out[r] *= flat;
  if (by != nullptr)
    for (uint32_t r = 0; r < kRows; ++r) out[r] *= by[r];
  return out;
}

}  // namespace pq::views::visualizer
