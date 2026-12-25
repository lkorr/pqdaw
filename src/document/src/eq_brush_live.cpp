// VS.49: the bells of a stroke of the EQ brush while it is painted (pq/document/eq_brush_live.h).
#include "pq/document/eq_brush_live.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "pq/document/edit_eq_brush.h"
#include "pq/document/paint_eq.h"

namespace pq::doc {

namespace {
constexpr double kMostDb = 24.0;       // one bell's
constexpr double kNothing = 0.003;     // dB: no paint
constexpr double kNoBell = 0.02;       // … no bell
constexpr int64_t kAhead = 1;          // radii: a band is good for a pass that is free so much further than what it has
constexpr size_t kMostRows = 1024;
constexpr float kLeastHalf = 0.018f, kMostHalf = 3.4f;  // octaves: Q 40 and 0.1
double octaves() noexcept { return std::log2(BrushMask::kHighHz / BrushMask::kLowHz); }
double hzOf(double oct) noexcept { return BrushMask::kLowHz * std::exp2(oct); }

// Of `points` as few as say the same: each that is left out lies within its `off` of the line between those beside it.
struct Point {
  Ticks tick;
  double value, off;
};
void few(const std::vector<Point>& points, std::vector<Breakpoint>& out) {
  constexpr size_t kFar = 64;
  for (size_t i = 0; i < points.size();) {
    out.push_back({points[i].tick, static_cast<float>(points[i].value), 0.0f, {}});
    size_t next = i + 1;
    // The slopes from here that pass all the points between.
    double lo = -HUGE_VAL, hi = HUGE_VAL;
    for (size_t j = i + 1; j < points.size() && j <= i + kFar; ++j) {
      const double by = static_cast<double>(points[j].tick - points[i].tick), rise = points[j].value - points[i].value;
      if (by <= 0.0) break;
      if (rise / by >= lo && rise / by <= hi) next = j;
      lo = std::max(lo, (rise - points[j].off) / by), hi = std::min(hi, (rise + points[j].off) / by);
      if (lo > hi) break;
    }
    i = next;
  }
}
}  // namespace

LiveBells::LiveBells(const EqBrush& brush)
    : radius_(std::max(1.0, brush.radiusTicks)),
      back_(brush.back * radius_),
      sign_(brush.db < 0.0 ? -1.0 : 1.0),
      step_(std::max(1.0, radius_ * std::max(brush.ramp() / 8.0, 1.0 / 24.0))),
      gap_(static_cast<int64_t>(std::ceil(static_cast<double>(kBrushGap) / step_))),
      rows_(std::clamp<size_t>(static_cast<size_t>(std::ceil(octaves() * 5.0 / brush.halfWidthOct())), 64, kMostRows)),
      rowStep_(octaves() / static_cast<double>(rows_)),
      column_(rows_) {}

void LiveBells::add(std::span<const Band> bands) {
  for (const Band& b : bands)
    if (std::none_of(bands_.begin(), bands_.end(), [&](const Band& is) { return is.id == b.id; })) bands_.push_back(b);
}

Ticks LiveBells::tickOf(int64_t n) const noexcept { return std::max<Ticks>(0, std::llround(static_cast<double>(n) * step_)); }

void LiveBells::moves(const BrushMask& mask, double tick, int pen) {
  Pen& p = pens_[static_cast<size_t>(pen)];
  if (!p.down) {
    p.down = true, p.tick = p.turn = tick;
    return;
  }
  if (p.way == 0) {
    if (std::fabs(tick - p.turn) > back_) p.way = tick > p.turn ? 1 : -1, p.turn = tick;
  } else if ((tick - p.turn) * p.way > 0.0) {
    p.turn = tick;
  } else if ((p.turn - tick) * p.way > back_) {
    catchUp(mask);  // (it is of the way until here)
    if (p.pass != kNone) passes_[p.pass].paint.clear(), p.pass = kNone;
    p.way = -p.way, p.turn = tick;
  }
  p.tick = tick;
}

void LiveBells::painted(BrushMask::Range r) noexcept {
  if (r.to > r.from) changed_ = changed_.to > changed_.from ? BrushMask::Range{std::min(changed_.from, r.from), std::max(changed_.to, r.to)} : r;
}

// Centre and width from where half of it is left, and as high as comes closest to it.
LiveBells::Bell LiveBells::bellOf(std::span<const float> paint) const noexcept {
  const auto top = static_cast<size_t>(std::max_element(paint.begin(), paint.end()) - paint.begin());
  const double most = paint[top];
  if (most < kNoBell) return {};
  const auto half = static_cast<float>(0.5 * most);
  size_t lo = 0, hi = paint.size() - 1;
  while (paint[lo] < half) ++lo;
  while (paint[hi] < half) --hi;
  const auto cross = [&](size_t in, size_t out) { return (static_cast<double>(paint[in]) - half) / std::max(1e-6, static_cast<double>(paint[in]) - paint[out]); };
  // (At an end of what can be heard: as far as on the other side of the highest place.)
  double a = lo > 0 ? static_cast<double>(lo) - cross(lo, lo - 1) : -1.0, b = hi + 1 < paint.size() ? static_cast<double>(hi) + cross(hi, hi + 1) : -1.0;
  if (a < 0.0 && b >= 0.0) a = std::min(0.0, 2.0 * static_cast<double>(top) - b);
  if (b < 0.0) b = std::max(static_cast<double>(paint.size() - 1), 2.0 * static_cast<double>(top) - std::max(a, 0.0));
  if (a < 0.0 && lo == 0 && hi + 1 == paint.size()) a = 0.0;
  Bell out;
  out.oct = static_cast<float>(std::clamp((0.5 * (a + b) + 0.5) * rowStep_, 0.0, octaves()));
  out.half = std::clamp(static_cast<float>(0.5 * (b - a) * rowStep_), kLeastHalf, kMostHalf);
  const double hz = hzOf(out.oct), q = bellQ(out.half), is = std::min(most, kMostDb);
  double both = 0.0, own = 0.0;
  const auto reach = static_cast<double>(out.half) * 2.5 / rowStep_, middle = 0.5 * (a + b);
  const auto r0 = static_cast<size_t>(std::max(0.0, middle - reach)), r1 = static_cast<size_t>(std::clamp(middle + reach, 0.0, static_cast<double>(paint.size() - 1)));
  const size_t by = std::max<size_t>(1, (r1 - r0) / 24);
  for (size_t r = r0; r <= r1; r += by) {
    const double y = bellDb(hz, q, is, hzOf((static_cast<double>(r) + 0.5) * rowStep_));
    both += y * paint[r], own += y * y;
  }
  out.db = static_cast<float>(own > 0.0 ? std::clamp(is * both / own, 0.0, kMostDb) : 0.0);
  return out;
}

// Two bells as one: their area, its middle and its spread. It is the one where the other is not.
LiveBells::Bell LiveBells::merged(const Bell& a, const Bell& b) const noexcept {
  if (a.db < 1e-4f) return b;
  if (b.db < 1e-4f) return a;
  constexpr float kSpread = 1.386f;  // of a bell curve: (half width / deviation)²
  const float w = a.db / (a.db + b.db), d = a.oct - b.oct;
  Bell out;
  out.oct = w * a.oct + (1.0f - w) * b.oct;
  out.half = std::clamp(std::sqrt(w * a.half * a.half + (1.0f - w) * b.half * b.half + kSpread * w * (1.0f - w) * d * d), kLeastHalf, kMostHalf);
  out.db = std::min((a.db * a.half + b.db * b.half) / out.half, static_cast<float>(kMostDb));
  return out;
}

double LiveBells::loss(const Pass& a, const Pass& b, int64_t from, int64_t to) const noexcept {
  const auto db = [](const Bell& x, double oct) { return x.db < 1e-4f ? 0.0 : bellDb(hzOf(x.oct), bellQ(x.half), x.db, hzOf(oct)); };
  double most = 0.0;
  const int64_t lo = std::max({a.first, b.first, from}), hi = std::min({a.last(), b.last(), to}), by = std::max<int64_t>(1, (hi - lo) / 24);
  for (int64_t n = lo; n <= hi; n += by) {
    const Bell x = a.at(n), y = b.at(n), one = merged(x, y);
    if (x.db < 0.05f || y.db < 0.05f) continue;
    for (const double at : {static_cast<double>(x.oct), static_cast<double>(y.oct), static_cast<double>(one.oct), static_cast<double>(one.oct) - one.half, static_cast<double>(one.oct) + one.half})
      most = std::max(most, std::fabs(db(x, at) + db(y, at) - db(one, at)));
  }
  return most;
}

// Whether a pass can be in that band from moment a to b: nothing else of its lies there, nor so near that its bell would be heard on its way.
bool LiveBells::may(int band, int64_t a, int64_t b, size_t but) const noexcept {
  const Band& is = bands_[static_cast<size_t>(band)];
  if (is.from > 0 && tickOf(a - 1) < is.from + kBrushGap) return false;
  if (is.to != kNoEnd && tickOf(b + 1) > is.to - kBrushGap) return false;
  for (size_t i = 0; i < passes_.size(); ++i) {
    const Pass& p = passes_[i];
    if (i != but && p.band == band && !p.bells.empty() && p.first - gap_ - 2 <= b && p.last() + gap_ + 2 >= a) return false;
  }
  return true;
}

// The first it can go on in for a while. (Not the one that is free the longest: that is always one that was made for this stroke, and what sounds when the
// button is let go stays where it is, so each stroke would leave a band more. A pass can be cut anywhere.)
int LiveBells::bandFor(int64_t a, int64_t b, int way) const noexcept {
  const auto radius = static_cast<int64_t>(radius_ / step_) + 1;
  int out = -1;
  int64_t most = -1;
  for (int k = 0; k < static_cast<int>(bands_.size()); ++k) {
    if (!may(k, a, b)) continue;
    int64_t far = 0;
    while (far < kAhead && may(k, way > 0 ? a : a - (far + 1) * radius, way < 0 ? b : b + (far + 1) * radius)) ++far;
    if (far > most) most = far, out = k;
  }
  return out;
}

void LiveBells::dirty(int band, int64_t a, int64_t b) {
  const auto [s, fresh] = dirty_.try_emplace(band, Span{a, b});
  if (!fresh) s->second = {std::min(s->second.a, a), std::max(s->second.b, b)};
}

void LiveBells::into(Pass& to, const Pass& what) {
  dirty(to.band, std::min(to.first, what.first), std::max(to.last(), what.last()));
  if (what.first < to.first) to.bells.insert(to.bells.begin(), static_cast<size_t>(to.first - what.first), Bell{}), to.first = what.first;
  if (what.last() > to.last()) to.bells.resize(static_cast<size_t>(what.last() - to.first + 1));
  for (int64_t n = what.first; n <= what.last(); ++n) {
    Bell& is = to.bells[static_cast<size_t>(n - to.first)];
    is = merged(is, what.at(n));
  }
}

// Two passes that lie there become one, so that a band is free there. False: any two would lose too much. The shorter one moves if it can: what
// plays begins anew in the other band, and the longer one is more likely to be under the playhead.
bool LiveBells::makeRoom(int64_t a, int64_t b) {
  std::vector<size_t> there;
  for (size_t i = 0; i < passes_.size(); ++i)
    if (const Pass& p = passes_[i]; !p.bells.empty() && p.paint.empty() && p.first - gap_ - 2 <= b && p.last() + gap_ + 2 >= a) there.push_back(i);
  size_t from = kNone, to = kNone;
  double least = HUGE_VAL;
  for (const size_t i : there)
    for (const size_t j : there) {  // i into j's band
      const Pass &x = passes_[i], &y = passes_[j];
      // (One after the other they lose nothing, but so near to each other the way from one bell to the next is heard: may().)
      if (const int64_t apart = std::max(x.first, y.first) - std::min(x.last(), y.last()); apart > 0 && apart <= gap_ + 2) continue;
      if (x.band == y.band || !may(y.band, std::min(x.first, y.first), std::max(x.last(), y.last()), j) || !may(x.band, a, b, i)) continue;
      if (const double l = loss(x, y, x.first, x.last()), cost = x.bells.size() > y.bells.size() ? l + kFine : l; l < kFine && cost < least) least = cost, from = i, to = j;
    }
  if (from == kNone) return false;
  into(passes_[to], passes_[from]);
  dirty(passes_[from].band, passes_[from].first, passes_[from].last());
  passes_[from].bells.clear();
  return true;
}

// There is no band for it: into the bell that loses the least by it.
void LiveBells::fold(const Pass& what) {
  size_t to = kNone;
  double least = HUGE_VAL;
  for (size_t i = 0; i < passes_.size(); ++i) {
    const Pass& p = passes_[i];
    if (p.bells.empty() || !p.paint.empty() || p.first > what.last() + 1 || p.last() < what.first - 1) continue;
    if (!may(p.band, std::min(p.first, what.first), std::max(p.last(), what.last()), i)) continue;
    if (const double l = loss(p, what, what.first, what.last()); l < least) least = l, to = i;
  }
  if (to != kNone) into(passes_[to], what);
  tight_ = tight_ || least > kPoor;
}

// Paint that the pen has put down in the moments from a on.
void LiveBells::put(Pen& pen, int64_t a, std::vector<std::vector<float>> paint) {
  const int64_t b = a + static_cast<int64_t>(paint.size()) - 1;
  if (pen.pass != kNone) {
    const Pass& is = passes_[pen.pass];
    if (a > is.last() + 2 || b < is.first - 2 || !may(is.band, std::min(a, is.first), std::max(b, is.last()), pen.pass)) passes_[pen.pass].paint.clear(), pen.pass = kNone;
  }
  if (pen.pass == kNone) {
    Pass fresh;
    fresh.band = bandFor(a, b, pen.way), fresh.first = a;
    if (fresh.band < 0 && makeRoom(a, b)) fresh.band = bandFor(a, b, pen.way);
    if (fresh.band < 0) {
      for (const std::vector<float>& p : paint) fresh.bells.push_back(bellOf(p));
      return fold(fresh);
    }
    pen.pass = passes_.size();
    passes_.push_back(std::move(fresh));
  }
  Pass& p = passes_[pen.pass];
  if (p.bells.empty()) p.first = a;
  const std::vector<float> none(rows_, 0.0f);
  if (a < p.first) {
    const auto more = static_cast<size_t>(p.first - a);
    p.bells.insert(p.bells.begin(), more, Bell{}), p.paint.insert(p.paint.begin(), more, none), p.first = a;
  }
  if (b > p.last()) p.bells.resize(static_cast<size_t>(b - p.first + 1)), p.paint.resize(p.bells.size(), none);
  for (size_t i = 0; i < paint.size(); ++i) {
    const size_t at = static_cast<size_t>(a - p.first) + i;
    for (size_t r = 0; r < rows_; ++r) p.paint[at][r] += paint[i][r];
    p.bells[at] = bellOf(p.paint[at]);
  }
  dirty(p.band, a, b);
}

void LiveBells::catchUp(const BrushMask& mask) {
  if (bands_.empty() || !(changed_.to > changed_.from)) return;  // (without a band yet: it is kept until there is one)
  const auto from = static_cast<int64_t>(std::ceil(std::max(0.0, changed_.from) / step_)), to = static_cast<int64_t>(std::floor(changed_.to / step_));
  changed_ = {};
  size_t of = kNone;
  int64_t first = 0;
  std::vector<std::vector<float>> run;
  const auto done = [&] {
    if (!run.empty()) put(pens_[of], first, std::exchange(run, {}));
  };
  for (int64_t n = from; n <= to; ++n) {
    const double tick = static_cast<double>(n) * step_;
    mask.column(tick, column_);
    std::vector<float>& was = seen_[n];
    if (was.empty()) was.assign(rows_, 0.0f);
    std::vector<float> more(rows_);
    float most = 0.0f;
    for (size_t r = 0; r < rows_; ++r) most = std::max(most, more[r] = std::max(0.0f, std::fabs(column_[r]) - was[r]));
    if (most < kNothing) {
      done();
      continue;
    }
    for (size_t r = 0; r < rows_; ++r) was[r] += more[r];
    size_t pen = 0;
    for (size_t k = 1; k < pens_.size(); ++k)
      if (pens_[k].down && (!pens_[pen].down || std::fabs(pens_[k].tick - tick) < std::fabs(pens_[pen].tick - tick))) pen = k;
    if (pen != of) done();
    if (run.empty()) of = pen, first = n;
    run.push_back(std::move(more));
  }
  done();
}

// `s`: as far as passes of its reach that begin or end in it.
LiveBells::Track LiveBells::track(int band, Span& s) const {
  std::vector<const Pass*> in;
  for (bool more = true; more;) {
    more = false;
    for (const Pass& p : passes_)
      if (p.band == band && !p.bells.empty() && p.first <= s.b + 1 && p.last() >= s.a - 1 && std::find(in.begin(), in.end(), &p) == in.end())
        in.push_back(&p), s = {std::min(s.a, p.first), std::max(s.b, p.last())}, more = true;
  }
  std::sort(in.begin(), in.end(), [](const Pass* x, const Pass* y) { return x->first < y->first; });
  Track out;
  out.band = bands_[static_cast<size_t>(band)].id, out.from = tickOf(s.a - 1), out.to = tickOf(s.b + 1);
  if (in.empty() || in.front()->first > s.a) out.gain.push_back({out.from, kStrokeRest, 0.0f, {}});
  // How far before and after a pass its frequency stands: half of the way to what is beside it in the band.
  Ticks before = bands_[static_cast<size_t>(band)].from;
  for (const Pass& p : passes_)
    if (p.band == band && !p.bells.empty() && p.last() < s.a) before = std::max(before, tickOf(p.last() + 1));
  for (size_t i = 0; i < in.size(); ++i) {
    const Pass& p = *in[i];
    Ticks after = bands_[static_cast<size_t>(band)].to;
    for (const Pass& o : passes_)
      if (o.band == band && !o.bells.empty() && o.first > p.last()) after = std::min(after, tickOf(o.first - 1));
    const Ticks a = tickOf(p.first - 1), b = tickOf(p.last() + 1);
    std::vector<Point> g, x, q;
    g.push_back({a, kStrokeRest, 0.0});
    for (int64_t n = p.first; n <= p.last(); ++n) {
      const Bell e = p.at(n);
      const Ticks t = tickOf(n);
      // (Painted over the song's start: it is there at once.)
      if (e.db < kNoBell) {
        g.push_back({t, kStrokeRest, 0.0});
        continue;
      }
      g.push_back({t, paintPosition(BandRole::Gain, sign_ * static_cast<double>(e.db)), kSame / (2.0 * kMostDb)});
      // What a shift does: at its steepest place 0.7 of the gain for each half width; of the width half of the gain for each e.
      const double off = kSame / std::max(0.02, static_cast<double>(e.db));
      const double hz = hzOf(e.oct), wide = bellQ(e.half);
      x.push_back({t, paintPosition(BandRole::Frequency, hz), std::fabs(paintPosition(BandRole::Frequency, hz * std::exp2(off / 0.7 * e.half)) - paintPosition(BandRole::Frequency, hz))});
      q.push_back({t, paintPosition(BandRole::Q, wide), std::fabs(paintPosition(BandRole::Q, wide * std::exp(off / 0.5)) - paintPosition(BandRole::Q, wide))});
    }
    g.push_back({b, kStrokeRest, 0.0});
    few(g, out.gain);
    if (x.empty()) continue;
    const Ticks lead = std::min(kBrushLead, (a - before) / 2), tail = after == kNoEnd ? kBrushLead : std::min(kBrushLead, (after - b) / 2);
    for (std::vector<Point>* l : {&x, &q}) {
      if (a - lead < l->front().tick) l->insert(l->begin(), Point{a - lead, l->front().value, 0.0});
      l->push_back({b + tail, l->back().value, 0.0});
    }
    few(x, out.frequency), few(q, out.q);
    before = b;
  }
  if (in.empty() || in.back()->last() < s.b) out.gain.push_back({out.to, kStrokeRest, 0.0f, {}});
  return out;
}

std::vector<LiveBells::Track> LiveBells::next(const BrushMask& mask) {
  catchUp(mask);
  for (const auto& [band, s] : asked_) dirty(band, s.a, s.b);
  asked_ = std::exchange(dirty_, {});
  std::vector<Track> out;
  for (auto& [band, s] : asked_) out.push_back(track(band, s));
  return out;
}

}  // namespace pq::doc
