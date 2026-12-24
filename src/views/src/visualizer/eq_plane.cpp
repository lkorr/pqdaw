#include "eq_plane.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <utility>

#include "eq_brush_gain.h"
#include "eq_shape.h"
#include "pq/core/aligned_buffer.h"
#include "pq/core/fast_math.h"
#include "pq/document/modules_eq.h"
#include "pq/ui/color.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/theme.h"
#include "pq/ui/widget.h"

namespace pq::views::visualizer {

using namespace pq::ui;

namespace {
constexpr Rgba kGround = signal_theme::kBackground;

TerrainPicture::Tint tint(Rgba c) noexcept {
  return {static_cast<float>(redOf(c)) / 255.0f, static_cast<float>(greenOf(c)) / 255.0f, static_cast<float>(blueOf(c)) / 255.0f};
}
float mix(float a, float b, float s) noexcept { return a + (b - a) * s; }

// Power to dB; returns the most of it, whichever way.
float toDb(float* v) noexcept {
  const __m256 by = _mm256_set1_ps(3.01029995664f), least = _mm256_set1_ps(1e-6f), sign = _mm256_set1_ps(-0.0f);
  __m256 most = _mm256_setzero_ps();
  for (uint32_t r = 0; r < kRows; r += 8) {
    const __m256 db = _mm256_mul_ps(fastLog2(_mm256_max_ps(_mm256_load_ps(v + r), least)), by);
    _mm256_store_ps(v + r, db);
    most = _mm256_max_ps(most, _mm256_andnot_ps(sign, db));
  }
  alignas(32) float all[8];
  _mm256_store_ps(all, most);
  return *std::max_element(std::begin(all), std::end(all));
}
float mostOf(std::span<const float> v) noexcept {
  float most = 0.0f;
  for (const float x : v) most = std::max(most, std::fabs(x));
  return most;
}
constexpr float kSilentDb = -60.0f;  // (toDb goes no further down)
// The sheet's line at `T` between two of its rows: they are made of two slots at most, as neighbours share one.
TerrainRow lineBetween(const TerrainRow& a, const TerrainRow& b, float T) noexcept {
  const float u = b.T > a.T ? std::clamp((T - a.T) / (b.T - a.T), 0.0f, 1.0f) : 0.0f;
  const std::pair<float, float> of[] = {{a.slotA, (1.0f - u) * (1.0f - a.mix)}, {a.slotB, (1.0f - u) * a.mix}, {b.slotA, u * (1.0f - b.mix)}, {b.slotB, u * b.mix}};
  TerrainRow r;
  float one = 0.0f, other = 0.0f;
  for (const auto& [slot, share] : of) {
    if (share <= 0.0f) continue;
    if (one == 0.0f || slot == r.slotA) r.slotA = slot, one += share;
    else if (other == 0.0f || slot == r.slotB) r.slotB = slot, other += share;
  }
  if (other == 0.0f) r.slotB = r.slotA;
  r.mix = other / (one + other), r.T = T;
  return r;
}

}  // namespace

namespace plane {

namespace {
constexpr float kAt = 0.86f;       // of the box, whose ground is at −turn::kHeight
constexpr float kDepth = 0.40f;    // a cut at full depth goes down to where a sound 7 dB below the loudest there can be stands
// The room for what goes beyond that. Over it: 36, 48 and 72 dB are 1.3, 1.45 and 1.6 times as high as 24 in a middling pane; so much of the
// room is used by 96 dB, and the box is no higher: the land would be smaller for nothing. Under it: a filter's stop band, a sum of cuts. (What
// is that much quieter stands lower itself: it is not reached.)
constexpr float kRoom = 0.36f, kRoomUsed = 0.8f, kRoomUnder = 0.10f;
constexpr float kLeastDb = 0.45f;  // less has no plumb line
// The land's own light to these powers. Older, it goes more slowly than the land. What comes is only a guess of the sound, so the land is thin
// there (a fifth); but the EQ that comes is known, and it is what one looks at while one paints ahead: a little weaker than just played.
constexpr float kOlder = 0.6f, kComing = 0.2f;
constexpr int kReach = 6, kDrift = 5;  // cells: nothing higher within; a ridge moves by no more from line to line
}  // namespace

RowGainPtr gainOf(const RowGainPtr& gain, doc::DeviceId eq) {
  const auto its = [&](const RowGainPtr& p) {
    const auto* e = dynamic_cast<const EqShape*>(p.get());
    return e == nullptr || e->eq().id == eq;
  };
  if (gain == nullptr) return nullptr;
  const std::span<const RowGainPtr> parts = gain->parts();
  if (parts.empty()) return its(gain) ? gain : nullptr;
  if (std::all_of(parts.begin(), parts.end(), its)) return gain;
  std::vector<RowGainPtr> out;
  std::copy_if(parts.begin(), parts.end(), std::back_inserter(out), its);
  return gainProduct(std::move(out));
}

RowGainPtr cutsOf(const RowGainPtr& gain) {
  if (gain == nullptr) return nullptr;
  std::vector<RowGainPtr> out;
  const auto take = [&](const RowGainPtr& p) {
    const auto* e = dynamic_cast<const EqShape*>(p.get());
    if (e == nullptr || !e->eq().active) return;
    doc::PaintEq cuts = e->eq();
    std::erase_if(cuts.bands, [](const doc::PaintBand& b) { return !b.active || doc::bandTypeHasGain(b.type); });
    if (cuts.bands.empty()) return;
    cuts.outputDb = 0.0;
    out.push_back(std::make_shared<const EqShape>(std::move(cuts), e->sampleRate() / e->eq().oversample));
  };
  const std::span<const RowGainPtr> parts = gain->parts().empty() ? std::span<const RowGainPtr>(&gain, 1) : gain->parts();
  // (VS.42: of a cut that is being drawn or moved the EQ as it will be stands for the one that is there.)
  const GainInstead* instead = nullptr;
  for (const RowGainPtr& p : parts)
    if (const auto* i = dynamic_cast<const GainInstead*>(p.get()); i != nullptr) instead = i;
  for (const RowGainPtr& p : parts)
    if (instead == nullptr || instead->is() == nullptr || !p->pairs(*instead->is())) take(p);
  if (instead != nullptr && instead->will() != nullptr) take(instead->will());
  return out.empty() ? nullptr : out.size() == 1 ? out.front() : gainProduct(std::move(out));
}

void plumbs(std::span<const float> db, uint32_t cells, std::span<const uint32_t> at, uint32_t gap, std::vector<Plumb>& out) {
  out.clear();
  if (cells == 0) return;
  struct Ridge {
    Plumb most;
    uint32_t cell = 0, last = 0;
    std::vector<Plumb> marks;
  };
  std::vector<Ridge> open;
  const auto rows = static_cast<uint32_t>(db.size() / cells);
  // (One that passes a single mark does not run on: its line falls from where it is at its most, not from its slope.)
  const auto close = [&](const Ridge& r) {
    if (r.marks.size() < 2) out.push_back(r.most);
    else out.insert(out.end(), r.marks.begin(), r.marks.end());
  };
  size_t next = 0;
  for (uint32_t n = 0; n < rows; ++n) {
    const float* v = db.data() + size_t{n} * cells;
    while (next < at.size() && at[next] < n) ++next;
    const bool line = next < at.size() && at[next] == n;
    for (int c = 0; c < static_cast<int>(cells); ++c) {
      const float x = std::fabs(v[c]);
      if (x < kLeastDb) continue;
      const auto under = [&](int k) { return k < 0 || k >= static_cast<int>(cells) || v[k] * v[c] <= 0.0f || std::fabs(v[k]) < x || (std::fabs(v[k]) == x && k > c); };
      bool most = true;
      for (int k = 1; most && k <= kReach; ++k) most = under(c - k) && under(c + k);  // (from the nearest on: nearly all of a slope is out at once)
      if (!most) continue;
      auto r = std::find_if(open.begin(), open.end(), [&](const Ridge& o) { return o.last < n && o.last + 1 + gap >= n && std::abs(static_cast<int>(o.cell) - c) <= kDrift && o.most.db * v[c] > 0.0f; });
      if (r == open.end()) open.push_back({{n, static_cast<uint32_t>(c), v[c]}, static_cast<uint32_t>(c), n, {}}), r = open.end() - 1;
      r->cell = static_cast<uint32_t>(c), r->last = n;
      if (x > std::fabs(r->most.db)) r->most = {n, r->cell, v[c]};
      if (line) r->marks.push_back({n, r->cell, v[c]});
    }
    std::erase_if(open, [&](const Ridge& r) {
      if (r.last + gap >= n) return false;
      close(r);
      return true;
    });
  }
  for (const Ridge& r : open) close(r);
}

void thin(std::span<const Plumb> of, std::span<std::array<float, 2>> is, std::vector<float>& scratch) {
  if (is.size() <= kPlumbs) return;
  const auto strong = [&](size_t i) { return std::fabs(of[i].db) * is[i][1]; };
  scratch.resize(is.size());
  for (size_t i = 0; i < is.size(); ++i) scratch[i] = strong(i);
  std::nth_element(scratch.begin(), scratch.begin() + kPlumbs - 1, scratch.end(), std::greater<>{});
  const float last = scratch[kPlumbs - 1];
  if (last <= 0.0f) return;
  float all = 0.0f;
  for (size_t i = 0; i < is.size(); ++i) {
    const float t = std::clamp((strong(i) / last - 0.6f) / 0.4f, 0.0f, 1.0f);
    all += scratch[i] = t * t * (3.0f - 2.0f * t);
  }
  const float share = std::min(1.0f, static_cast<float>(kPlumbs) / all);
  for (size_t i = 0; i < is.size(); ++i) is[i][1] *= scratch[i] * share;
}

float deeperIn(const Rect& turned) noexcept { return std::clamp(std::pow(0.25f / turn::standIn(turned).high, 0.45f), 1.0f, 1.4f); }

Ribs ribsFor(double barsInBox, float px, float least) noexcept {
  // Whole ribs lie 1.6 times as far apart as they have to; those halfway come in between once they do as well, one after the other: so
  // none is suddenly there or gone while the view turns or the time is zoomed.
  Ribs r;
  const float apart = 1.6f * std::max(least, 1.0f);
  while (px * static_cast<float>(r.bars) < apart && r.bars < kMostApart) r.bars *= 2;
  r.halves = turn::smooth((0.5f * px * static_cast<float>(r.bars) - least) / (apart - least));
  if (r.bars == 1) r.halves *= 1.0f - turn::smooth(static_cast<float>(barsInBox - 8.0) / 2.0f);
  return r;
}

}  // namespace plane

// ---- what it shows ---------------------------------------------------------------------------------------------------------

bool EqPlane::set(EqMarks::Layer does) {
  if (does == does_) return false;
  if (idle()) {  // (nothing is known of it: turned on it begins anew)
    does_ = std::move(does), cuts_ = plane::cutsOf(does_.gain);
    return false;
  }
  const TickSpan span = does.time == does_.time ? differs(does.gain.get(), does_.gain.get()) : TickSpan::all();
  const bool other = does.source != does_.source;
  does_ = std::move(does), cuts_ = plane::cutsOf(does_.gain);
  if (!other && span.empty()) return false;
  for (Lift& l : lifts_)
    if (other || span.overlaps(does_.time.lane(static_cast<double>(l.slice) * of_.each), does_.time.lane(static_cast<double>(l.slice + 1) * of_.each))) l.stale = true;
  rest_ = 0.0f;
  return on_;
}

bool EqPlane::setOn(bool on) {
  if (std::exchange(on_, on) == on) return false;
  rest_ = 10.0f;  // (nothing to wait for)
  if (!on) there_ = false;
  return true;
}

void EqPlane::answersChanged() noexcept {
  for (Lift& l : lifts_) l.stale = l.stale || l.moved != 0;
}

void EqPlane::rest(Terrain& to) {
  (void)to.attachSheet(0);
  fresh_ = false;
}

void EqPlane::forget() noexcept {
  lifts_.fill({});
  now_.clear();
  fresh_ = freshAxis_ = true;
}

// ---- a frame ---------------------------------------------------------------------------------------------------------------

plane::Stand EqPlane::stand(float away, float front, float perDb, float deeper) const noexcept {
  const float rise = turn::smooth(rise_.is), up = rise * turn::smooth(away) * (1.0f - turn::smooth(front));
  plane::Stand s;
  const float depth = plane::kDepth * deeper, at = plane::kAt - plane::kDepth + depth;  // (a full cut goes as far down in any pane)
  s.at = at * up;
  s.perDb = mix(perDb * (plane::kFronts[0] / axis_.is), depth / scale_.is, up);
  s.there = rise * turn::smooth((away - 0.25f) / 0.6f) * (1.0f - turn::smooth(1.6f * front));
  s.top = mix(turn::kHeight, at + mix(1.04f * depth, depth + plane::kRoomUsed * plane::kRoom, room_.is), up);
  s.half = mix(turn::kHeight, 1.04f * depth, up);
  // (A band that is dragged past the scale stays under the hand: up to all that a band can do a dB is a dB. From the front the display's axis
  // leaves a little.)
  const float whole = perDb * plane::kFronts[0], least = 0.01f;
  s.even = mix(whole, depth * std::clamp(most_, scale_.is, plane::kScales[2]) / scale_.is, up);
  s.over = std::max(least, mix(turn::kHeight - whole, plane::kRoom, up)), s.under = std::max(least, mix(turn::kHeight - whole, plane::kRoomUnder * deeper, up));
  return s;
}

bool EqPlane::Glide::go(float v, float dt, float seconds) noexcept {
  if (v != to) from = is, to = v, way = 0.0f;
  if (way >= 1.0f) return false;
  way = std::min(1.0f, way + dt / seconds);
  is = way >= 1.0f ? to : mix(from, to, turn::smooth(way));
  return true;
}

void EqPlane::setFront(float db, bool playing) noexcept {
  wantedAxis_ = plane::kFronts[2];
  for (const float s : {plane::kFronts[1], plane::kFronts[0]})
    if (db <= plane::kHolds * s) wantedAxis_ = s;
  if (std::exchange(freshAxis_, false)) axis_.set(wantedAxis_);
  if (wantedAxis_ >= axis_.to) calm_ = playing ? 0.0f : 10.0f;  // (stopped there is nothing to wait for)
}

bool EqPlane::tick(float dt, bool held) {
  if (held) {
    rest_ = 0.0f;
    return false;
  }
  // (s: a pass is often followed by another one; what comes and goes while the song plays. Up it goes at once: a tool just taken is to find
  // the land where it stays.)
  constexpr float kAfterHand = 0.35f, kLess = 2.0f;
  // (… and what the front edge does on some beats only: it has not all of the box, as the plane has)
  constexpr float kCalm = 4.0f;
  rest_ = std::min(rest_ + dt, 10.0f), calm_ = std::min(calm_ + dt, 10.0f);
  bool moved = false;
  if (axis_.way < 1.0f || (rest_ >= kAfterHand && (wantedAxis_ > axis_.is || calm_ >= kCalm))) moved = axis_.go(wantedAxis_, dt, 0.35f);
  if (there_ || rest_ >= kAfterHand) moved = rise_.go(there_ ? 1.0f : 0.0f, dt, 0.25f) || moved;
  if (rise_.is == 0.0f) {
    if (scale_.is != wanted_) scale_.set(wanted_);  // (nobody sees it)
    if (room_.is != wantedRoom()) room_.set(wantedRoom());
    return moved;
  }
  if (room_.way < 1.0f || rest_ >= (playing_ && wantedRoom() < room_.is ? kLess : kAfterHand)) moved = room_.go(wantedRoom(), dt, 0.35f) || moved;
  if (scale_.way < 1.0f || rest_ >= (playing_ && wanted_ < scale_.is ? kLess : kAfterHand)) {
    moved = scale_.go(wanted_, dt, 0.35f) || moved;
  }
  return moved;
}

EqPlane::Reach EqPlane::needOf(std::span<const float> db, double lane0, double lane1) const noexcept {
  Reach out;
  if (cuts_ == nullptr) {
    for (const float v : db) out.up = std::max(out.up, v), out.down = std::max(out.down, -v);
    return out;
  }
  alignas(32) std::array<float, kRows> cut;
  if (const float* still = cuts_->still(); still != nullptr) std::copy_n(still, kRows, cut.begin());
  else (void)cuts_->over(lane0, lane1, cut.data());
  (void)toDb(cut.data());
  for (uint32_t r = 0; r < kRows; ++r) {
    const float v = std::max(db[r], kSilentDb);
    out.up = std::max(out.up, v);
    if (v < 0.0f) out.down = std::max(out.down, std::min(-v, std::fabs(v - cut[r])));
  }
  return out;
}

void EqPlane::lift(const Frame& f, const Moved& moved, Terrain& to) {
  if (db_.empty()) db_.assign(size_t{kTerrainSlots} * kCells, 0.0f);
  if (std::exchange(motion_, f.motion) != f.motion) {
    const auto look = [&](Lift& l) {
      if (!l.stale) l.stale = moved((static_cast<double>(l.slice) + 0.5) * f.each, nullptr) != l.moved;
    };
    if (!f.playing) std::for_each(lifts_.begin(), lifts_.end(), look);
    else
      for (const Part& p : parts_) {
        const auto slice = [&](double box) { return static_cast<int64_t>(std::floor((box + p.by) / f.each)); };
        for (int64_t n = std::max(p.first, slice(std::max(p.from, f.near))), last = std::min(p.last, slice(std::min(p.to, f.now))); n <= last; ++n)
          if (Lift& l = lifts_[p.slot(n)]; l.slice == n) look(l);
      }
  }
  const TickSpan acts = does_.gain != nullptr ? does_.gain->acts() : TickSpan{};
  batch_.clear();
  uint32_t begin = 0;
  const auto flush = [&] {
    if (!batch_.empty()) to.setSheet(begin, batch_);
    batch_.clear();
  };
  alignas(32) std::array<float, kRows> v;
  for (const Part& p : parts_) {
    for (int64_t n = p.first; n <= p.last; ++n) {
      const uint32_t slot = p.slot(n);
      Lift& l = lifts_[slot];
      const bool known = l.slice == n && !l.stale;
      if (slot == 0 || known) flush();
      if (known) continue;
      ++version_;
      const double t0 = static_cast<double>(n) * f.each, a = does_.time.lane(t0), b = does_.time.lane(t0 + f.each);
      const bool does = acts.overlaps(a, b);
      if (does) (void)does_.gain->over(a, b, v.data()), (void)toDb(v.data());
      else v.fill(0.0f);
      const uint32_t key = moved(t0 + 0.5 * f.each, v.data());
      const bool flat = !(does || key != 0) || mostOf(v) == 0.0f, there = flat && l.flat;
      l = {n, false, flat, key, flat ? Reach{} : needOf(v, a, b)};
      float* cells = db_.data() + size_t{slot} * kCells;
      if (flat) std::fill_n(cells, kCells, 0.0f);
      else
        for (uint32_t c = 0; c < kCells; ++c) cells[c] = v[c * (kRows / kCells) + kRows / kCells / 2];
      if (there) {  // (as it is in the texture)
        flush();
        continue;
      }
      if (batch_.empty()) begin = slot;
      batch_.insert(batch_.end(), v.begin(), v.end());
    }
    flush();
  }
}

bool EqPlane::read(const Frame& f, const Moved& moved, std::span<const float> now, Terrain& to) {
  if (f.each != of_.each) lifts_.fill({});
  parts_.assign(f.parts.begin(), f.parts.end());
  of_ = f, of_.parts = parts_, playing_ = f.playing;
  if (to.attachSheet(on_ || rise_.is > 0.0f ? kRows : 0)) {
    for (Lift& l : lifts_) l = {};
    for (Lift& l : lifts_) l.flat = true;  // (a new texture is)
    now_.assign(kRows, 0.0f);
  }
  lift(f, moved, to);
  if (!std::equal(now.begin(), now.end(), now_.begin(), now_.end())) {
    now_.assign(now.begin(), now.end());
    to.setSheet(kTerrainSlots, now_);
  }
  const auto linear = [&] { return std::clamp(most_, scale_.is, plane::kScales[2]); };
  const float was = linear();
  const auto here = std::find_if(parts_.begin(), parts_.end(), [&](const Part& p) { return f.now >= p.from && f.now <= p.to; });
  const double lane = does_.time.lane(f.now + (here != parts_.end() ? here->by : 0.0));
  reach_ = needOf(now_, lane, lane + 1.0);
  for (const Part& p : parts_)
    for (int64_t n = p.first; n <= p.last; ++n) reach_.add(lifts_[p.slot(n)].reach);
  most_ = std::max(f.edge, reach_.most());
  const float need = std::max(most_, hand_);
  wanted_ = plane::kScales[2];
  for (const float s : {plane::kScales[1], plane::kScales[0]})
    if (need <= plane::kHolds * s) wanted_ = s;
  // (A stroke that has not come yet, or has gone by, keeps it there: the land would shrink and grow with every one of them while the song plays.)
  there_ = on_ && (need > 0.05f || (does_.gain != nullptr && !does_.gain->acts().empty()));
  if (!std::exchange(fresh_, false)) return linear() != was;  // (Stand::even)
  scale_.set(wanted_), room_.set(wantedRoom()), rise_.set(there_ ? 1.0f : 0.0f);  // (the first look: there is nothing yet that it could move away from)
  return true;
}

std::span<const float> EqPlane::at(int64_t slice, int64_t moved) const noexcept {
  const size_t slot = terrainSlotOf(slice + moved);
  if (slice < 0 || db_.empty() || lifts_[slot].slice != slice) return {};
  return std::span(db_).subspan(slot * kCells, kCells);
}

void EqPlane::lay(const TimeSigMap& sig, std::span<const TerrainRow> rows, std::span<const TerrainRowLook> looks, const turn::Lens& view, const plane::Stand& stand,
                  float scale) {
  ribs_.clear(), plumbIs_.clear();
  if (rows.empty() || parts_.empty()) return;
  const Frame& f = of_;
  const double ticks = f.t1 - f.t0;
  const auto depth = [&](double box) { return static_cast<float>(2.0 * (box - f.t0) / ticks - 1.0); };
  const auto barOf = [&](const Part& p) { return sig.ticksToBarBeat(static_cast<Ticks>(std::max(p.from + p.by, 0.0))).bar; };
  const auto bar = static_cast<double>(ticksPerBar(sig.signatureAt(static_cast<Ticks>(std::max(parts_.front().from + parts_.front().by, 0.0)))));
  // How far a bar is from the next one on the screen, across the ribs, a little behind the middle.
  constexpr float kT = -0.3f, kStep = 0.05f;
  const Vec2 left = view(-1.0f, stand.at, kT), right = view(1.0f, stand.at, kT), o = view(0.0f, stand.at, kT), by = view(0.0f, stand.at, kT + kStep);
  const Vec2 along{right.x - left.x, right.y - left.y}, way{by.x - o.x, by.y - o.y};
  const float length = std::hypot(along.x, along.y);
  const float px = (length > 1.0f ? std::fabs(along.x * way.y - along.y * way.x) / length : std::hypot(way.x, way.y)) / kStep * static_cast<float>(2.0 * bar / ticks);
  spacing_ = plane::ribsFor(ticks / bar, px, 10.0f * scale);
  linesPerBar_ = static_cast<float>(f.bars) / static_cast<float>(spacing_.bars);

  size_t row = 0;
  const auto rowAt = [&](float T) {  // the last one that is not before it (of a seam's: the one that begins there)
    while (row + 1 < rows.size() && rows[row + 1].T <= T) ++row;
    return row;
  };
  for (const Part& p : parts_) {
    const double end = p.to + p.by;
    const auto rib = [&](double tick, float strong) {
      const double at = p.box(tick);
      if (at < p.from || at >= p.to || strong <= 0.0f) return;
      const float T = depth(at);
      const size_t n = rowAt(T);
      TerrainRow r = lineBetween(rows[n], rows[std::min(n + 1, rows.size() - 1)], T);
      r.refA = looks[n].alpha, r.refB = strong, r.invDT = static_cast<float>(n);  // (invDT: the row it comes after)
      ribs_.push_back(r);
    };
    for (int64_t k = barOf(p) / spacing_.bars * spacing_.bars;; k += spacing_.bars) {
      const auto t0 = static_cast<double>(sig.barToTicks(k)), t1 = static_cast<double>(sig.barToTicks(k + spacing_.bars));
      if (t0 >= end) break;
      rib(t0, 1.0f);
      rib(0.5 * (t0 + t1), spacing_.halves);
    }
  }

  // Of what runs on, some three plumb lines, halfway between two bar lines of theirs; what goes over a seam is one.
  int64_t apart = 1;
  while (ticks / (bar * static_cast<double>(apart)) > 4.0) apart *= 2;
  plumbAt_.clear(), plumbKey_.assign(1, static_cast<int64_t>(version_));
  int64_t lines = 0;
  for (const Part& p : parts_) {
    if (p.lines() == 0) continue;
    plumbKey_.insert(plumbKey_.end(), {p.first, p.last, p.moved});
    for (int64_t k = barOf(p) / apart * apart;; k += apart) {
      const double half = 0.5 * static_cast<double>(sig.barToTicks(k) + sig.barToTicks(k + apart));
      if (half >= p.to + p.by) break;
      if (const auto n = static_cast<int64_t>(std::floor(half / f.each)); n >= p.first && n <= p.last) plumbAt_.push_back(static_cast<uint32_t>(lines + n - p.first));
    }
    lines += p.lines();
  }
  if (plumbKey_ != plumbOf_ || plumbAt_ != plumbWas_) {
    plumbOf_ = plumbKey_, plumbWas_ = plumbAt_;
    plumbDb_.resize(static_cast<size_t>(lines) * kCells);
    float* to = plumbDb_.data();
    for (const Part& p : parts_)
      for (int64_t n = p.first; n <= p.last; ++n, to += kCells) std::copy_n(db_.data() + size_t{p.slot(n)} * kCells, kCells, to);
    plane::plumbs(plumbDb_, kCells, plumbAt_, static_cast<uint32_t>(0.6 * bar / f.each), plumbs_);
  }
  // (Before now they are as strong as the plane there.)
  const float now = f.playing ? depth(f.now) : 1.0f;
  for (const plane::Plumb& x : plumbs_) {
    int64_t line = x.row;
    const Part* p = parts_.data();
    while (line >= p->lines()) line -= p->lines(), ++p;
    const float T = depth(p->box((static_cast<double>(p->first + line) + 0.5) * f.each));
    row = 0;
    plumbIs_.push_back({T, (0.45f + 0.55f * (0.5f + 0.5f * T)) * (T > now ? std::pow(looks[rowAt(T)].alpha, plane::kComing) : 1.0f)});
  }
  plane::thin(plumbs_, plumbIs_, plumbBy_);
}

TerrainSheet EqPlane::sheet(const plane::Stand& stand, TextureId heights, float alpha, float scale) const noexcept {
  TerrainSheet s;
  s.heights = heights, s.at = stand.at, s.perDb = stand.perDb, s.alpha = alpha;
  s.behind = plane::kOlder, s.before = plane::kComing;
  s.even = stand.even, s.over = stand.over, s.under = stand.under;
  s.above = tint(kMarkBoost), s.below = tint(kMarkCut), s.flat = {0.72f, 0.76f, 0.84f};
  s.fill = 0.32f, s.rim = 0.65f, s.along = {0.05f, 0.34f}, s.across = {0.13f, 0.95f}, s.border = {0.25f, 0.7f};
  s.curtain = 0.36f, s.shade = 0.8f;
  s.fullDb = std::min(0.35f * scale_.is, 5.0f);  // (of the lines: a half dB has to be seen where 6 are all there is)
  s.widthPx = 1.15f * scale;
  s.linesPerBar = linesPerBar_, s.halves = spacing_.halves;
  return s;
}

// ---- painting --------------------------------------------------------------------------------------------------------------

void EqPlane::paintPlumbs(PaintContext& ctx, const turn::Lens& view, const turn::Across& across, const Land& land, const plane::Stand& stand, float alpha) const {
  if (alpha <= 0.0f || plumbs_.empty()) return;
  const float s = ctx.scale.factor;
  FacePainter p(ctx.dl, {{0.0f, 0.0f}, 1.0f});
  for (size_t i = 0; i < plumbIs_.size(); ++i) {
    const plane::Plumb& x = plumbs_[i];
    const auto [T, light] = plumbIs_[i];
    if (light < 0.03f) continue;  // (thin)
    const float F = across.at((x.cell + 0.5) * kRows / kCells);
    if (std::fabs(F) > 1.0f || std::fabs(T) > 1.0f) continue;
    const float ground = land.cloth(F, T);
    const Vec2 top = view(F, stand.heightOf(x.db), T), foot = view(F, ground, T);
    const float strong = alpha * (0.35f + 0.65f * (1.0f - std::exp(-std::fabs(x.db) / 3.0f))) * light * (land.seen({F, ground, T}) ? 1.0f : 0.45f);
    const Rgba c = x.db < 0.0f ? kMarkCut : kMarkBoost;
    const auto ink = [&](float k) { return withAlpha(c, static_cast<uint8_t>(std::lround(255.0f * std::clamp(k * strong, 0.0f, 1.0f)))); };
    p.line(top, foot, 2.6f * s, mulAlpha(kGround, 0.45f * strong));
    p.line(top, foot, 1.0f * s, ink(0.75f));
    p.disc(foot, 3.4f * s, mulAlpha(kGround, 0.6f * strong));
    p.disc(foot, 2.2f * s, ink(1.0f));
  }
}

void EqPlane::paintRange(PaintContext& ctx, const turn::Lens& view, const plane::Stand& stand, float t, float alpha) const {
  TextSystem* ts = ctx.res.text;
  if (alpha <= 0.0f || ts == nullptr || ctx.res.uiFonts == nullptr) return;
  // At the end of the edge that no land lies behind.
  const float side = view.R[2] >= 0.0f ? 1.0f : -1.0f, s = ctx.scale.factor, full = scale_.is;
  const FontId font = ctx.res.uiFonts->small;
  const float cap = std::round(0.727f * static_cast<float>(ts->metrics(font).pixelSize));
  const Rgba ink = withAlpha(rgba(198, 202, 212), static_cast<uint8_t>(std::lround(170.0f * std::clamp(alpha, 0.0f, 1.0f))));
  FacePainter p(ctx.dl, {{0.0f, 0.0f}, 1.0f});
  const auto spot = [&](float db) { return view(side, stand.heightOf(db), t); };
  char buf[16];
  // (Seen from high above there is no room for three words, then for none.)
  const float apart = std::fabs(spot(full).y - spot(0.0f).y);
  const bool one = apart < 1.5f * cap;
  // What goes beyond the scale has marks of its own, twice as far each, up to the first that holds it. The last one is named, the others where
  // there is room.
  struct Mark {
    float db, alpha;
  };
  std::array<Mark, 3 + 2 * 5> marks{{{0.0f, 1.0f}, {full, 1.0f}, {-full, 1.0f}}};
  size_t n = 3;
  for (const float way : {1.0f, -1.0f}) {
    const float reach = way > 0.0f ? reach_.up : reach_.down, strong = turn::smooth((reach / full - plane::kHolds) / 0.15f);
    if (strong <= 0.0f) continue;
    float last = 2.0f * full;
    for (int k = 0; k < 4 && last < reach; ++k) last *= 2.0f;
    for (float db = last; db > 1.5f * full; db *= 0.5f) marks[n++] = {way * db, strong};
    p.line(spot(way * full), spot(way * last), 1.0f * s, mulAlpha(ink, 0.5f * strong));
  }
  p.line(spot(full), spot(-full), 1.0f * s, mulAlpha(ink, 0.5f));
  if (apart < 3.0f * s) return;
  std::array<float, marks.size()> named{};
  size_t names = 0;
  for (size_t i = 0; i < n; ++i) {
    const auto [db, strong] = marks[i];
    const Vec2 v = spot(db);
    p.line(v, {v.x + side * 4.0f * s, v.y}, 1.0f * s, mulAlpha(ink, strong));
    if (one ? db != 0.0f : std::any_of(named.begin(), named.begin() + static_cast<std::ptrdiff_t>(names), [&](float y) { return std::fabs(y - v.y) < 1.35f * cap; })) continue;
    named[names++] = v.y;
    const std::string_view name(buf, static_cast<size_t>(std::max(0, one ? std::snprintf(buf, sizeof buf, "\xC2\xB1%ld dB", std::lround(full)) : db == 0.0f ? std::snprintf(buf, sizeof buf, "0 dB") : std::snprintf(buf, sizeof buf, "%s%ld", db > 0.0f ? "+" : "\xE2\x88\x92", std::lround(std::fabs(db))))));
    const auto w = static_cast<float>(ts->measure(font, name));
    ts->draw(ctx.dl, font, {std::round(side > 0.0f ? v.x + 6.0f * s : v.x - 6.0f * s - w), std::round(v.y + 0.5f * cap)}, name, mulAlpha(ink, strong));
  }
}

}  // namespace pq::views::visualizer
