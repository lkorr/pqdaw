#include "row_gain.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <utility>

#include "pq/core/aligned_buffer.h"

namespace pq::views::visualizer {

namespace {

constexpr float kLeast = 1e-9f;  // (a cut's stop band divides by this at most)
constexpr float kMost = kMostFactor * kMostFactor;  // (a number, also times the loudest sound there is a level for)

void times(float* out, const float* by) noexcept {
  const __m256 most = _mm256_set1_ps(kMost);
  for (uint32_t r = 0; r < kRows; r += 8) _mm256_store_ps(out + r, _mm256_min_ps(most, _mm256_mul_ps(_mm256_load_ps(out + r), _mm256_load_ps(by + r))));
}
void divide(float* out, const float* by) noexcept {
  const __m256 least = _mm256_set1_ps(kLeast), most = _mm256_set1_ps(kMost);
  for (uint32_t r = 0; r < kRows; r += 8)
    _mm256_store_ps(out + r, _mm256_min_ps(most, _mm256_div_ps(_mm256_load_ps(out + r), _mm256_max_ps(_mm256_load_ps(by + r), least))));
}

class Product final : public RowGain {
public:
  explicit Product(std::vector<RowGainPtr> parts) : parts_(std::move(parts)) {
    if (!std::all_of(parts_.begin(), parts_.end(), [](const RowGainPtr& p) { return p->still() != nullptr; })) return;
    still_ = AlignedBuffer<float>(kRows);
    std::copy_n(parts_[0]->still(), kRows, still_.data());
    for (size_t i = 1; i < parts_.size(); ++i) times(still_.data(), parts_[i]->still());
  }
  TickSpan acts() const noexcept override {
    TickSpan out;
    for (const RowGainPtr& p : parts_) out = out | p->acts();
    return out;
  }
  std::span<const RowGainPtr> parts() const noexcept override { return parts_; }
  const float* still() const noexcept override { return still_.empty() ? nullptr : still_.data(); }
  uint32_t over(double tick0, double tick1, float* out) const noexcept override {
    alignas(32) std::array<float, kRows> one;
    uint32_t cells = parts_[0]->over(tick0, tick1, out);
    for (size_t i = 1; i < parts_.size(); ++i) {
      const float* by = parts_[i]->still();
      if (by == nullptr) cells += parts_[i]->over(tick0, tick1, one.data()), by = one.data();
      times(out, by);
    }
    return cells;
  }

private:
  std::vector<RowGainPtr> parts_;  // two at least, none of them null or a product
  AlignedBuffer<float> still_;     // none of them moves
};

class Flat final : public RowGain {
public:
  explicit Flat(const doc::SideGains& sides) : sides_(sides) {}
  bool pairs(const RowGain& o) const noexcept override { return o.flat() != nullptr; }
  const doc::SideGains* flat() const noexcept override { return &sides_; }
  // (GainRatio does without: made for who has only this to ask.)
  const float* still() const noexcept override {
    if (rows_.empty()) rows_ = AlignedBuffer<float>(kRows), std::fill_n(rows_.data(), kRows, sides_.flat());
    return rows_.data();
  }
  uint32_t over(double, double, float* out) const noexcept override {
    std::fill_n(out, kRows, sides_.flat());
    return 0;
  }

private:
  doc::SideGains sides_;
  mutable AlignedBuffer<float> rows_;  // (UI thread)
};

class Heard final : public RowGain {
public:
  Heard(RowGainPtr of, LaneTime time) : of_(std::move(of)), time_(std::move(time)) {}
  TickSpan acts() const noexcept override { return heard(of_->acts()); }
  TickSpan differs(const RowGain& o) const noexcept override {
    const auto* h = dynamic_cast<const Heard*>(&o);
    return h != nullptr && h->time_ == time_ ? heard(of_->differs(*h->of_)) : acts() | o.acts();
  }
  bool pairs(const RowGain& o) const noexcept override {
    const auto* h = dynamic_cast<const Heard*>(&o);
    return h != nullptr && h->time_ == time_ && of_->pairs(*h->of_);
  }
  const float* still() const noexcept override { return of_->still(); }
  uint32_t over(double tick0, double tick1, float* out) const noexcept override { return of_->over(time_.lane(tick0), time_.lane(tick1), out); }

private:
  TickSpan heard(const TickSpan& s) const noexcept { return s.empty() ? s : TickSpan{time_.heard(s.from), time_.heard(s.to)}; }
  RowGainPtr of_;  // not a product
  LaneTime time_;
};

// f(part) for each of its parts.
template <class F>
void each(const RowGain* g, F&& f) {
  if (g == nullptr) return;
  const std::span<const RowGainPtr> parts = g->parts();
  if (parts.empty()) f(*g);
  for (const RowGainPtr& p : parts) f(*p);
}
bool has(const RowGain* g, const RowGain& part) noexcept {
  bool in = false;
  each(g, [&](const RowGain& p) { in = in || &p == &part; });
  return in;
}

}  // namespace

RowGainPtr gainProduct(std::vector<RowGainPtr> gains) {
  std::vector<RowGainPtr> parts;
  for (RowGainPtr& g : gains) {
    if (g == nullptr) continue;
    if (const auto p = g->parts(); !p.empty()) parts.insert(parts.end(), p.begin(), p.end());
    else parts.push_back(std::move(g));
  }
  if (parts.size() < 2) return parts.empty() ? nullptr : std::move(parts[0]);
  return std::make_shared<const Product>(std::move(parts));
}

RowGainPtr gainFlat(const doc::SideGains& sides) { return sides.one() ? nullptr : std::make_shared<const Flat>(sides); }

RowGainPtr gainHeard(RowGainPtr g, const LaneTime& time) {
  if (g == nullptr || time.none() || g->flat() != nullptr) return g;
  if (g->parts().empty()) return std::make_shared<const Heard>(std::move(g), time);
  std::vector<RowGainPtr> parts;
  for (const RowGainPtr& p : g->parts()) parts.push_back(gainHeard(p, time));
  return gainProduct(std::move(parts));
}

TickSpan differs(const RowGain* a, const RowGain* b) noexcept {
  if (a == b) return {};
  TickSpan out;
  each(a, [&](const RowGain& p) {
    if (has(b, p)) return;
    const RowGain* other = nullptr;
    each(b, [&](const RowGain& q) {
      if (p.pairs(q)) other = &q;
    });
    out = out | (other != nullptr ? p.differs(*other) : p.acts());
  });
  each(b, [&](const RowGain& q) {
    bool met = has(a, q);
    each(a, [&](const RowGain& p) { met = met || p.pairs(q); });
    if (!met) out = out | q.acts();
  });
  return out;
}

void GainRatio::split(const RowGain* now, const RowGain* then) noexcept {
  ups_ = downs_ = 0, sides_ = {};
  doc::SideGains was;
  // (More parts than there is room for: undivided, which is as right.)
  const auto take = [&](const RowGain* g, const RowGain* other, const RowGain** to, size_t& n) {
    if (g == nullptr) return;
    if (g->parts().size() > kMost || (other != nullptr && other->parts().size() > kMost)) {
      to[n++] = g;
      return;
    }
    each(g, [&](const RowGain& p) {
      if (has(other, p)) return;
      if (const doc::SideGains* f = p.flat(); f == nullptr) to[n++] = &p;
      else (to == up_ ? sides_ : was) = (to == up_ ? sides_ : was) * *f;
    });
  };
  if (now == then) return;
  take(now, then, up_, ups_);
  take(then, now, down_, downs_);
  sides_ = sides_.without(was);
}

bool GainRatio::still(const RowGain* now, const RowGain* then) noexcept {
  split(now, then);
  const auto stands = [](const RowGain* g) { return g->still() != nullptr; };
  return std::all_of(up_, up_ + ups_, stands) && std::all_of(down_, down_ + downs_, stands);
}

uint32_t GainRatio::over(const RowGain* now, const RowGain* then, double t0, double t1, float* out, doc::SideGains& sides, uint64_t* lost) noexcept {
  static_assert(kRowGroups <= 64);
  if (lost != nullptr) *lost = 0;
  split(now, then);
  alignas(32) std::array<float, kRows> one, cut;
  uint32_t cells = 0;
  sides = sides_;
  std::fill_n(out, kRows, 1.0f);
  const auto of = [&](const RowGain* g) {
    const float* by = g->still();
    if (by == nullptr) cells += g->over(t0, t1, one.data()), by = one.data();
    return by;
  };
  for (size_t i = 0; i < ups_; ++i) times(out, of(up_[i]));
  if (downs_ == 0) return cells;
  std::fill_n(cut.data(), kRows, 1.0f);
  for (size_t i = 0; i < downs_; ++i) times(cut.data(), of(down_[i]));
  divide(out, cut.data());
  if (lost == nullptr || !(sides.flat() > 0.0f)) return cells;
  static const float kLost = std::pow(10.0f, -kLostDb / 10.0f), kBack = std::pow(10.0f, kBackDb / 10.0f);
  const __m256 least = _mm256_set1_ps(kLost), back = _mm256_set1_ps(kBack);
  for (uint32_t g = 0; g < kRowGroups; ++g) {
    const __m256 gone = _mm256_and_ps(_mm256_cmp_ps(_mm256_load_ps(cut.data() + 8 * g), least, _CMP_LT_OQ),
                                      _mm256_cmp_ps(_mm256_load_ps(out + 8 * g), back, _CMP_GE_OQ));
    if (std::popcount(static_cast<uint32_t>(_mm256_movemask_ps(gone))) >= 4) *lost |= uint64_t{1} << g;
  }
  return cells;
}

void leaned(const float* in, float by, float lean, const int8_t* pans, float* out) noexcept {
  const __m256 k = _mm256_set1_ps(by), more = _mm256_set1_ps(by * lean * dsp::PrintStore::panOf(1));
  for (uint32_t r = 0; r < kRows; r += 8) {
    const __m256 pan = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(pans + r))));
    _mm256_store_ps(out + r, _mm256_mul_ps(_mm256_load_ps(in + r), _mm256_fmadd_ps(more, pan, k)));
  }
}

}  // namespace pq::views::visualizer
