// VS.41: the eraser (pq/document/eq_eraser.h).
#include "pq/document/eq_eraser.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

#include "pq/document/edit_clips.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/svf_design.h"

namespace pq::doc {

namespace {

constexpr double kDbSpan = 48.0;       // of the gain's positions 0 … 1
constexpr double kTrace = 0.02;        // of a pass, and dB: less than that is nothing
constexpr double kLittle = 0.1, kSome = 0.3;  // of a bell: less than kLittle of it is nothing, from kSome on it is what it is
constexpr double kRow = 1.0 / 24.0;    // octaves, where one listens to the difference
constexpr int kRows = 240, kThird = 8;
constexpr int kMoments = 40;           // … and at how many moments at the most
constexpr double kAudible = 1.0, kShare = 0.25, kTooMuch = 2.0;  // dB of difference, on average over a third of an octave: may stay; or this share of what is there, up to there
constexpr double kCloser = 0.5, kPerPoint = 0.02;  // dB: found anew they have to be that much closer, and for each point there is more of
constexpr double kPart = 0.5;          // … and only those are that have this share of what may stay

double octOf(double hz) noexcept { return std::log2(std::clamp(hz, BrushMask::kLowHz, BrushMask::kHighHz) / BrushMask::kLowHz); }
double dbOf(float position) noexcept { return kDbSpan * (static_cast<double>(position) - 0.5); }
float positionOf(double db) noexcept { return static_cast<float>(0.5 + db / kDbSpan); }

double ofBell(double left) noexcept { return left >= kSome ? left : std::max(0.0, (left - kLittle) * kSome / (kSome - kLittle)); }

struct Turn {
  std::chrono::steady_clock::time_point until;
  bool all = false;
  bool over() const noexcept { return !all && std::chrono::steady_clock::now() >= until; }
};

// The fewest points through `s`, whose ticks never go down (two on one tick: a jump): a point on each top, in each valley and where it becomes
// 0 dB, curves between them.
std::vector<Breakpoint> fewer(std::span<const Breakpoint> s, double toleranceDb) {
  const double tolerance = toleranceDb / kDbSpan, wave = 2.0 * tolerance;
  std::vector<size_t> cuts{0};
  const auto away = [&](size_t i) { return std::fabs(static_cast<double>(s[i].value) - 0.5); };
  size_t low = 0, high = 0;
  int way = 0;
  const auto cutAt = [&](size_t i) {
    if (i > cuts.back()) cuts.push_back(i);
  };
  for (size_t i = 1; i < s.size(); ++i) {
    const bool jump = s[i].tick == s[i - 1].tick, edge = (s[i].value == 0.5f) != (s[i - 1].value == 0.5f);
    if (jump || edge) {
      cutAt(edge && !jump && s[i].value == 0.5f ? i : i - 1);
      if (jump) cutAt(i);
      low = high = cuts.back(), way = 0;
      if (cuts.back() == i) continue;
    }
    if (away(i) > away(high)) high = i;
    if (away(i) < away(low)) low = i;
    if (way >= 0 && away(high) - away(i) > wave) cutAt(high), way = -1, low = high = i;
    else if (way <= 0 && away(i) - away(low) > wave) cutAt(low), way = 1, low = high = i;
  }
  cutAt(s.size() - 1);
  std::vector<Breakpoint> out{s.front()};
  for (size_t c = 1; c < cuts.size(); ++c) {
    const size_t from = cuts[c - 1], to = cuts[c];
    if (s[to].tick == s[from].tick) {
      out.push_back(s[to]);
      continue;
    }
    const std::vector<Breakpoint> part = ops::fitAutomation(s.subspan(from, to - from + 1), tolerance);
    out.back().curve = part.front().curve;
    out.insert(out.end(), part.begin() + 1, part.end());
  }
  out.back().curve = 0.0f;
  return out;
}

// What stands between two moments of 0 dB and is hardly there any more is not there: it is quiet, or a thin rest beside what is gone (the end of
// a stroke is painted by the rim of the brush, and an eraser of the same size has its rim there). `was`: before the eraser came (the same
// moments); `most`: the loudest of it. `radius`: the eraser's, in ticks. Only what lies within [from, to] whole.
void crumbs(std::vector<Breakpoint>& s, std::span<const double> was, double most, double radius, double from, double to) {
  for (size_t a = 0; a + 1 < s.size();) {
    if (s[a].value != 0.5f || s[a + 1].value == 0.5f) {
      ++a;
      continue;
    }
    size_t z = a + 1;
    double now = 0.0, before = 0.0;
    for (; z < s.size() && s[z].value != 0.5f; ++z) now = std::max(now, std::fabs(dbOf(s[z].value))), before = std::max(before, std::fabs(was[z]));
    if (z == s.size()) return;
    const bool within = static_cast<double>(s[a].tick) >= from && static_cast<double>(s[z].tick) <= to;
    const bool rest = (was[a] != 0.0 || was[z] != 0.0) && static_cast<double>(s[z].tick - s[a].tick) <= radius && now <= std::min(3.0, 0.5 * most);
    if (within && (rest || now <= std::min(std::max(0.1, std::min(1.0, 0.2 * before)), 0.5 * before)))
      for (size_t i = a + 1; i < z; ++i) s[i].value = 0.5f;
    a = z;
  }
}

}  // namespace

EqBrush eraserBrush(double radiusTicks, double radiusOct, double softness, double back) noexcept {
  EqBrush out;
  out.radiusTicks = radiusTicks, out.radiusOct = radiusOct;
  out.softness = 0.5 * std::clamp(softness, 0.0, 1.0);
  out.db = 1.0, out.back = back, out.area = true;
  return out;
}

double eraserLeaves(double passes, double strength) noexcept {
  if (!(passes > 0.0)) return 1.0;
  const double s = std::clamp(strength, 0.0, 1.0);
  double left = 1.0, more = passes;
  for (; more >= 1.0 && left > kTrace; more -= 1.0) left *= 1.0 - s;
  left *= 1.0 - s * std::min(more, 1.0);
  return std::max(0.0, (left - kTrace) / (1.0 - kTrace));
}

double eraseBell(std::span<float> db, std::span<const float> leaves) noexcept {
  const __m256 magnitude = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF)), zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f);
  const auto across = [](__m256 v, auto&& f) {
    alignas(32) std::array<float, 8> x;
    _mm256_store_ps(x.data(), v);
    float out = x[0];
    for (size_t k = 1; k < 8; ++k) out = f(out, x[k]);
    return out;
  };
  __m256 most = zero;
  for (size_t r = 0; r < db.size(); r += 8) most = _mm256_max_ps(most, _mm256_and_ps(magnitude, _mm256_loadu_ps(db.data() + r)));
  const float top = across(most, [](float a, float b) { return std::max(a, b); });
  if (!(top > 0.0f)) return 1.0;
  const __m256 per = _mm256_set1_ps(1.0f / top), core = _mm256_set1_ps(static_cast<float>(kErasedCore));
  __m256 all = zero, left = zero;
  for (size_t r = 0; r < db.size(); r += 8) {
    const __m256 w = _mm256_max_ps(zero, _mm256_fmsub_ps(per, _mm256_and_ps(magnitude, _mm256_loadu_ps(db.data() + r)), core)), w2 = _mm256_mul_ps(w, w);
    all = _mm256_add_ps(all, w2), left = _mm256_fmadd_ps(w2, _mm256_loadu_ps(leaves.data() + r), left);
  }
  const auto sum = [](float a, float b) { return a + b; };
  const auto whole = static_cast<float>(ofBell(std::min(1.0, static_cast<double>(across(left, sum) / across(all, sum)))));  // (its top is far over the core: there is something)
  if (whole == 0.0f) {
    std::fill(db.begin(), db.end(), 0.0f);
    return 0.0;
  }
  // (a fifth of its dB over the core it is only what the eraser does there that counts)
  // (A bell of which only little is left goes with the last of it, its flank too that the eraser did not touch: else that would be there until the
  // moment when nothing is left, and gone at once.)
  const __m256 toOwn = _mm256_set1_ps(5.0f), rest = _mm256_set1_ps(whole), goes = _mm256_set1_ps(std::min(1.0f, whole / static_cast<float>(kSome)));
  for (size_t r = 0; r < db.size(); r += 8) {
    const __m256 v = _mm256_loadu_ps(db.data() + r), share = _mm256_mul_ps(per, _mm256_and_ps(magnitude, v));
    const __m256 own = _mm256_min_ps(one, _mm256_max_ps(zero, _mm256_mul_ps(toOwn, _mm256_sub_ps(share, core))));
    _mm256_storeu_ps(db.data() + r, _mm256_mul_ps(v, _mm256_min_ps(_mm256_loadu_ps(leaves.data() + r), _mm256_mul_ps(goes, _mm256_fmadd_ps(own, _mm256_sub_ps(one, rest), rest)))));
  }
  return static_cast<double>(whole);
}

class EraseJob::Work {
public:
  Work(Snapshot p, std::optional<PaintEq> eq, const BrushMask& mask, double strength, int quick)
      : p_(std::move(p)), eq_(std::move(eq)), mask_(mask), strength_(strength), quick_(quick) {
    if (!eq_ || mask.empty() || !(strength > 0.0)) return;
    first_ = mask.sliceTick(0) - mask.step(), last_ = mask.sliceTick(mask.slices() - 1) + mask.step();
    out_.from = std::max<Ticks>(0, static_cast<Ticks>(std::floor(first_))), out_.to = std::max<Ticks>(0, static_cast<Ticks>(std::ceil(last_)));
    strokes_ = paintedStrokes(*eq_);
    for (uint32_t s = 0; s < strokes_.size(); ++s)
      for (uint32_t k = 0; k < strokes_[s].parts.size(); ++k) {
        Bell b;
        b.stroke = s, b.part = k;
        for (const PaintBand& band : eq_->bands)
          if (band.id == strokes_[s].parts[k].band) b.band = &band;
        b.from = std::max(out_.from, strokes_[s].from), b.to = strokes_[s].endless ? out_.to : std::min(out_.to, strokes_[s].to);
        if (b.band == nullptr || !b.band->gain.lane || b.to <= b.from) continue;
        b.leaves.assign(static_cast<size_t>(mask.slices()), 1.0f);
        bells_.push_back(std::move(b));
      }
    if (bells_.empty()) return;
    rows_.resize(static_cast<size_t>(mask.rows()));
    stage_ = Stage::Over;
  }

  bool step(const Turn& turn) {
    while (stage_ != Stage::Done && some(turn))
      if (turn.over()) break;
    return stage_ == Stage::Done;
  }
  StrokesErased take() { return std::move(out_); }

private:
  enum class Stage : uint8_t { Over, Less, Look, Again, Done };
  struct Bell {
    const PaintBand* band = nullptr;
    uint32_t stroke = 0, part = 0;
    Ticks from = 0, to = 0;      // of it, where the eraser was
    std::vector<float> leaves;   // of it as a whole, at every slice of the mask
    std::optional<GainAnew> less;
    double off = 0.0;            // dB: how much one hears that this is not quite what is wanted, as it counts
  };

  bool some(const Turn& turn) {
    switch (stage_) {
      case Stage::Over:
        while (at_ < mask_.slices()) {
          for (int k = 0; k < 16 && at_ < mask_.slices(); ++k, ++at_) over(at_);
          if (turn.over()) return at_ == mask_.slices();
        }
        at_ = 0, stage_ = Stage::Less;
        break;
      case Stage::Less:
        less(bells_[static_cast<size_t>(at_)]);
        if (++at_ == static_cast<int>(bells_.size())) at_ = 0, begin();
        break;
      case Stage::Look:
        look(moments_[static_cast<size_t>(at_)]);
        if (++at_ == static_cast<int>(moments_.size())) at_ = 0, stage_ = Stage::Again;
        break;
      case Stage::Again:
        if (!again(turn)) return false;
        break;
      case Stage::Done: break;
    }
    return true;
  }

  // How often it went over each row at a slice, as what it leaves there. False: it was not there at all.
  bool leaves(int slice) {
    const std::span<const float> power = mask_.slice(slice);
    bool any = false;
    for (size_t r = 0; r < rows_.size(); ++r) {
      any = any || power[r] > 1.0002f;
      rows_[r] = power[r] > 1.0002f ? static_cast<float>(eraserLeaves(10.0 * std::log10(static_cast<double>(power[r])), strength_)) : 1.0f;
    }
    return any;
  }
  double leavesAt(double oct) const noexcept {
    const double r = std::clamp(oct / mask_.rowStep(), 0.0, static_cast<double>(rows_.size()) - 1.0);
    const size_t i = std::min(static_cast<size_t>(r), rows_.size() - 2);
    const double f = r - static_cast<double>(i);
    return static_cast<double>(rows_[i]) * (1.0 - f) + static_cast<double>(rows_[i + 1]) * f;
  }
  // What eraseBell returns, looked at in a few places: a bell's middle, a shelf's own side.
  void over(int slice) {
    if (!leaves(slice)) return;
    const double slice0 = mask_.sliceTick(slice);
    for (Bell& b : bells_) {  // (the slices beside it, too: up to them its last moments go)
      const double tick = std::clamp(slice0, static_cast<double>(b.from), static_cast<double>(b.to));
      if (std::fabs(tick - slice0) > mask_.step()) continue;
      const double oct = octOf(b.band->frequency.at(tick));
      const bool low = b.band->type == static_cast<uint32_t>(dsp::SvfMode::LowShelf), high = b.band->type == static_cast<uint32_t>(dsp::SvfMode::HighShelf);
      double all = 0.0, left = 0.0;
      if (low || high) {
        for (double to = low ? 0.0 : oct; to <= (low ? oct : std::log2(BrushMask::kHighHz / BrushMask::kLowHz)); to += 0.25) all += 1.0, left += leavesAt(to);
      } else {
        const double wide = bellHalfWidth(b.band->q.at(tick));
        for (int k = -6; k <= 6; ++k) {
          const double u = 0.25 * k, w = 1.0 / (1.0 + u * u) - kErasedCore;
          all += w * w, left += w * w * leavesAt(oct + u * wide);
        }
      }
      if (all > 0.0) b.leaves[static_cast<size_t>(slice)] = static_cast<float>(ofBell(left / all));
    }
  }
  double leavesOf(const Bell& b, double tick) const noexcept {
    const double s = (tick - mask_.sliceTick(0)) / mask_.step(), i = std::floor(s);
    const auto at = [&](double n) { return n < 0.0 || n >= static_cast<double>(b.leaves.size()) ? 1.0 : static_cast<double>(b.leaves[static_cast<size_t>(n)]); };
    return at(i) + (at(i + 1.0) - at(i)) * (s - i);
  }

  // Its gain where the eraser was.
  void less(Bell& b) {
    if (std::all_of(b.leaves.begin(), b.leaves.end(), [](float v) { return v > 0.999f; })) return;
    const PaintedStroke& of = strokes_[b.stroke];
    const PaintParam& gain = b.band->gain;
    const std::vector<Breakpoint>& pts = gain.lane->points;
    std::vector<Breakpoint> s;
    const auto put = [&](Ticks t, double position) { s.push_back({t, static_cast<float>(position), 0.0f, {}}); };
    const auto zero = [](float v) { return std::fabs(dbOf(v)) <= kBrushZeroDb; };
    // The points on its first tick (from the last 0 dB on, where it begins there) and on its last.
    auto p = std::lower_bound(pts.begin(), pts.end(), b.from, [](const Breakpoint& x, Ticks t) { return x.tick < t; });
    const auto after = std::upper_bound(p, pts.end(), b.from, [](Ticks t, const Breakpoint& x) { return t < x.tick; });
    if (p == after) {
      const double v = gain.positionAt(static_cast<double>(b.from));
      put(b.from, b.from == of.from && std::fabs(v - 0.5) < 1e-4 ? 0.5 : v);  // (it crosses 0 dB there)
    } else {
      if (b.from == of.from)
        for (auto q = p; q != after; ++q)
          if (zero(q->value)) p = q;
      for (; p != after; ++p) s.push_back(*p);
    }
    for (int i = 0; i < mask_.slices(); ++i) {
      const Ticks t = std::llround(mask_.sliceTick(i));
      if (t <= b.from || t >= b.to) continue;
      for (; p != pts.end() && p->tick <= t; ++p) s.push_back(*p);
      if (s.back().tick < t) put(t, gain.positionAt(static_cast<double>(t)));
    }
    for (; p != pts.end() && p->tick < b.to; ++p) s.push_back(*p);
    if (p == pts.end() || p->tick != b.to) {
      const double v = gain.positionAt(static_cast<double>(b.to));
      put(b.to, !of.endless && b.to == of.to && std::fabs(v - 0.5) < 1e-4 ? 0.5 : v);
    }
    for (bool end = false; !end && p != pts.end() && p->tick == b.to; ++p) s.push_back(*p), end = !of.endless && b.to == of.to && zero(p->value);
    // What is left of it.
    std::vector<double> was(s.size());
    size_t from = s.size(), to = 0;
    double most = 0.0;
    std::vector<Breakpoint> now = s;
    for (size_t i = 0; i < s.size(); ++i) {
      was[i] = dbOf(s[i].value);
      most = std::max(most, std::fabs(was[i]));
      const double part = leavesOf(b, static_cast<double>(s[i].tick)), db = was[i] * part;
      if (part < 0.9999) now[i].value = std::fabs(db) < kTrace ? 0.5f : positionOf(db);
      if (std::fabs(was[i]) <= kBrushZeroDb) now[i].value = 0.5f;
    }
    const double radius = mask_.brush().radiusTicks, by = 0.125 * radius;  // (a stroke painted with the same brush may begin a little further out)
    crumbs(now, was, most, radius, first_ - by, last_ + by);
    double change = 0.0;
    for (size_t i = 0; i < s.size(); ++i)
      if (now[i].value != s[i].value) from = std::min(from, i), to = i, change = std::max(change, std::fabs(dbOf(now[i].value) - was[i]));
    if (from > to || change < std::min(kTrace, 0.5 * most)) return;  // (nothing that one would hear)
    from = from > 0 ? from - 1 : 0, to = std::min(to + 1, s.size() - 1);
    if (s[to].tick <= s[from].tick) return;
    b.less = GainAnew{b.band->id, s[from].tick, s[to].tick, fewer(std::span<const Breakpoint>(now).subspan(from, to - from + 1), std::clamp(0.05 * most, 0.04, 0.25))};
  }

  // The moments at which one listens to it.
  void begin() {
    std::vector<int> painted;
    for (int i = 0; i < mask_.slices(); ++i) {
      const std::span<const float> power = mask_.slice(i);
      if (*std::max_element(power.begin(), power.end()) > 1.0002f) painted.push_back(i);
    }
    const size_t n = std::min<size_t>(painted.size(), kMoments);
    for (size_t k = 0; k < n; ++k) moments_.push_back(painted[(2 * k + 1) * painted.size() / (2 * n)]);
    stage_ = moments_.empty() ? Stage::Again : Stage::Look;
  }
  static double heard(std::span<const float> db) noexcept {
    double sum = 0.0, out = 0.0;
    for (int r = 0; r < kRows; ++r) {
      sum += static_cast<double>(db[static_cast<size_t>(r)]);
      if (r >= kThird) sum -= static_cast<double>(db[static_cast<size_t>(r - kThird)]);
      out = std::max(out, std::fabs(sum) / kThird);
    }
    return out;
  }
  // What is wanted there against what the gains alone make of it.
  void look(int slice) {
    if (!leaves(slice)) return;
    const double tick = mask_.sliceTick(slice);
    alignas(32) std::array<float, kRows> left, bell, off;
    for (int r = 0; r < kRows; ++r) left[static_cast<size_t>(r)] = static_cast<float>(leavesAt(r * kRow));
    std::array<std::array<float, kRows>, 2> all{};
    for (Bell& b : bells_) {
      if (b.band->type != static_cast<uint32_t>(dsp::SvfMode::Bell) || tick < static_cast<double>(b.from) || tick > static_cast<double>(b.to)) continue;
      const double g = b.band->gain.at(tick), hz = b.band->frequency.at(tick), q = b.band->q.at(tick);
      if (std::fabs(g) < 0.1) continue;
      const auto least = static_cast<float>(leavesOf(b, tick));
      for (int r = 0; r < kRows; ++r) bell[static_cast<size_t>(r)] = static_cast<float>(bellDb(hz, q, g, BrushMask::kLowHz * std::exp2(r * kRow)));
      for (size_t r = 0; r < off.size(); ++r) off[r] = least * bell[r];
      (void)eraseBell(bell, left);
      std::array<float, kRows>& sum = all[b.band->dynamic ? 1 : 0];
      for (size_t r = 0; r < off.size(); ++r) off[r] -= bell[r], sum[r] += off[r], off[r] *= 2.0f - left[r];
      b.off = std::max(b.off, heard(off));
      peak_[b.band->dynamic ? 1 : 0] = std::max(peak_[b.band->dynamic ? 1 : 0], std::fabs(g));
    }
    // (What is still there where it is to be gone counts twice.)
    for (size_t k = 0; k < 2; ++k) {
      off_[k] = std::max(off_[k], heard(all[k]));
      for (size_t r = 0; r < left.size(); ++r) all[k][r] *= 2.0f - left[r];
      need_[k] = std::max(need_[k], heard(all[k]));
    }
  }

  // The strokes that need it, found anew: the static ones, then the dynamic ones.
  bool again(const Turn& turn) {
    for (; kind_ < 2; ++kind_) {
      const auto k = static_cast<size_t>(kind_);
      const double may = std::clamp(kShare * peak_[k], kAudible, kTooMuch);
      if (need_[k] <= may) continue;
      const bool dynamic = kind_ == 1;
      if (!job_) {
        std::vector<PaintedStroke> those;
        std::vector<double> much;
        for (const Bell& b : bells_) {
          if (b.band->dynamic != dynamic || b.off <= kPart * may) continue;
          const PaintedStroke& of = strokes_[b.stroke];
          const auto has = std::find_if(those.begin(), those.end(), [&](const PaintedStroke& s) { return s.from == of.from && s.to == of.to && s.parts.front().db * of.db() > 0.0; });
          if (has != those.end()) {
            has->parts.push_back(of.parts[b.part]);
            much[static_cast<size_t>(has - those.begin())] += b.off;
            continue;
          }
          those.push_back(of), much.push_back(b.off);
          those.back().parts = {of.parts[b.part]};
        }
        under_ = strokesUnder(*p_, *eq_, mask_, those, much, dynamic, quick_ == 0);
        if (under_.bells.empty()) continue;  // (somebody set them by hand, or the fit could not follow them)
        BrushFitOptions options;
        // (One more than there are, for a hole. An eraser is not to make an EQ heavier. What the static ones may have added is no room for the
        // dynamic ones: at most a band for each of theirs that does not go on in its own.)
        uint32_t room = strokeRoom(eq_, under_.window.from, under_.window.to, dynamic, under_.gone);
        for (const StrokesErased::Again& a : out_.again)
          room -= std::min(room, std::min(kMaxBandsPerChain - static_cast<uint32_t>(std::min<size_t>(eq_->bands.size(), kMaxBandsPerChain)),
                                          static_cast<uint32_t>(std::count_if(a.fit.tracks.begin(), a.fit.tracks.end(), [](const BrushTrack& t) { return !t.band.valid(); }))));
        options.maxBands = std::min(room, static_cast<uint32_t>(under_.bells.size() + 1));
        options.window = under_.window, options.quick = quick_, options.erase = strength_;
        job_.emplace(mask_, options, under_.bells);
      }
      const double ms = turn.all ? std::numeric_limits<double>::infinity() : std::chrono::duration<double, std::milli>(turn.until - std::chrono::steady_clock::now()).count();
      if (!job_->step(std::max(0.0, ms))) return false;
      BrushFit fit = job_->take();
      job_.reset();
      if (off_[k] - fit.heardDb < kCloser + kPerPoint * std::max(0.0, points(fit) - points(under_))) continue;
      for (BrushTrack& t : fit.tracks) quiet(t);
      std::erase_if(fit.tracks, [](const BrushTrack& t) { return !t.band.valid() && std::all_of(t.gain.begin(), t.gain.end(), [](const Breakpoint& p) { return p.value == 0.5f; }); });
      for (Bell& b : bells_)
        if (b.less && std::any_of(under_.bells.begin(), under_.bells.end(), [&](const BrushUnder& u) { return u.band == b.less->band && u.from < b.less->to && u.to > b.less->from; })) b.less.reset();
      out_.again.push_back({std::move(fit), std::move(under_), dynamic});
    }
    for (Bell& b : bells_)
      if (b.less) out_.less.push_back(std::move(*b.less));
    stage_ = Stage::Done;
    return true;
  }
  // Of all lanes, in the window.
  static double points(const BrushFit& fit) noexcept {
    size_t n = 0;
    for (const BrushTrack& t : fit.tracks)
      for (const std::vector<Breakpoint>* l : {&t.gain, &t.frequency, &t.q}) n += l->size() > 1 ? l->size() : 0;
    return static_cast<double>(n);
  }
  double points(const StrokesUnder& under) const noexcept {
    std::ptrdiff_t n = 0;
    for (const BrushUnder& u : under.bells)
      for (const PaintBand& b : eq_->bands)
        if (b.id == u.band)
          for (const PaintParam* x : {&b.gain, &b.frequency, &b.q})
            if (x->lane) n += std::count_if(x->lane->points.begin(), x->lane->points.end(), [&](const Breakpoint& p) { return p.tick >= u.from && p.tick <= u.to; });
    return static_cast<double>(n);
  }
  // Moments at which it does next to nothing: it does nothing there. (Not at its ends: what is beside it goes on from there.)
  static void quiet(BrushTrack& t) {
    constexpr double kNext = 0.15;  // dB
    std::vector<Breakpoint>& g = t.gain;
    const auto little = [&](size_t i) { return std::fabs(dbOf(g[i].value)) <= kNext; };
    for (size_t i = 1; i + 1 < g.size(); ++i)
      if (little(i) && (little(i - 1) || little(i + 1))) g[i].value = 0.5f;
    for (size_t i = 0; i + 1 < g.size(); ++i)
      if (g[i].value == 0.5f && g[i + 1].value == 0.5f) g[i].curve = 0.0f;
  }

  const Snapshot p_;
  const std::optional<PaintEq> eq_;
  const BrushMask& mask_;
  const double strength_;
  const int quick_;
  double first_ = 0.0, last_ = 0.0;  // ticks: outside it was nowhere
  std::vector<PaintedStroke> strokes_;
  std::vector<Bell> bells_;
  std::vector<float> rows_;    // leaves(): of the mask's rows
  std::vector<int> moments_;   // slices
  std::array<double, 2> off_{}, need_{}, peak_{};  // static, dynamic: how far off all of them are together, as is and as it counts; the loudest
  Stage stage_ = Stage::Done;
  int at_ = 0, kind_ = 0;
  StrokesUnder under_;
  std::optional<BrushFitJob> job_;
  StrokesErased out_;
};

EraseJob::EraseJob(Snapshot p, std::optional<PaintEq> eq, const BrushMask& mask, double strength, int quick)
    : work_(std::make_unique<Work>(std::move(p), std::move(eq), mask, strength, quick)) {}
EraseJob::~EraseJob() = default;
EraseJob::EraseJob(EraseJob&&) noexcept = default;
EraseJob& EraseJob::operator=(EraseJob&&) noexcept = default;

bool EraseJob::step(double ms) {
  using Clock = std::chrono::steady_clock;
  if (!(ms < 1e6)) return work_->step({{}, true});
  return work_->step({Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(std::max(0.0, ms))), false});
}
StrokesErased EraseJob::take() { return work_->take(); }

}  // namespace pq::doc
