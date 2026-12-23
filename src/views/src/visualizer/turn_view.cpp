#include "turn_view.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iterator>
#include <utility>

#include "../meta/stereo_ribbon.h"
#include "../panel/eq_plot.h"
#include "eq_shape.h"
#include "freq_axis.h"
#include "on_screen.h"
#include "pq/core/grid.h"
#include "pq/dsp/band_dynamics.h"
#include "print_pane.h"
#include "source_colours.h"

namespace pq::views::visualizer {

using namespace pq::ui;
using dsp::PrintStore;

namespace {

constexpr double kColumn = static_cast<double>(PrintStore::kColumnTicks);
constexpr uint32_t kNowColumns = 12;       // stopped, now is the peak of a sixteenth note: what is hit at the marker is loud a little later
constexpr double kHold = 0.5;              // seconds the front edge keeps what was printed last while the analysis catches up
constexpr double kReach = 2.0;             // seconds behind the playhead in which it may still be printing (PrintPane's)
constexpr double kJump = 0.25;             // seconds the playhead moves between two frames at most, unless it jumped
constexpr float kAfterSeconds = 0.3f;
constexpr float kAfterRise = 0.4f, kAfterLight = 0.5f;  // what lies after now: this high, this bright
constexpr float kAheadRise = 0.6f, kAheadLight = 0.9f;  // … with a highlight in it
constexpr float kEqReach = 0.92f;          // ± kEqDb, of the box' half height
constexpr float kSlop = EqLines::kSlip;    // logical px before a press is a drag
constexpr float kMaskDark = 0.72f;
constexpr float kCoatDb = 4.5f;            // a band that makes this much has 63 % of its colour
constexpr float kUnder = 0.16f, kUnderBy = 0.2f;  // a line under another one by that much of the height (16 dB at 1 kHz) has this much of its strength
constexpr Rgba kGround = signal_theme::kBackground;

float mix(float a, float b, float s) noexcept { return a + (b - a) * s; }
double hzOfRow(double row) noexcept { return static_cast<double>(dsp::sourceRowHz(static_cast<float>(row))); }
double rowOfHz(double hz) noexcept { return static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz))); }
float dbOf(std::complex<double> h) noexcept { return static_cast<float>(10.0 * std::log10(std::max(std::norm(h), 1e-12))); }

// The strip between two lines of as many points (painter's units): `top` at the first, `bottom` at the second.
void fillBetween(FacePainter& p, std::span<const Vec2> a, std::span<const Vec2> b, Rgba top, Rgba bottom, std::vector<Vec2>& pts, std::vector<Rgba>& cols,
                 std::vector<uint32_t>& idx) {
  const auto n = static_cast<uint32_t>(std::min(a.size(), b.size()));
  if (n < 2) return;
  pts.resize(2 * size_t{n}), cols.resize(2 * size_t{n}), idx.resize(6 * size_t{n - 1});
  for (uint32_t i = 0; i < n; ++i) pts[2 * i] = a[i], pts[2 * i + 1] = b[i], cols[2 * i] = top, cols[2 * i + 1] = bottom;
  for (uint32_t i = 0; i + 1 < n; ++i) {
    const uint32_t v = 2 * i, t[6] = {v, v + 1, v + 2, v + 1, v + 3, v + 2};
    std::copy(std::begin(t), std::end(t), idx.begin() + 6 * static_cast<std::ptrdiff_t>(i));
  }
  p.mesh(pts, cols, idx);
}

// The same bands under the same ids (PaintEq's == is about the sound alone).
bool sameBands(const doc::PaintEq& a, const doc::PaintEq& b) noexcept {
  return a.id == b.id && a == b && std::equal(a.bands.begin(), a.bands.end(), b.bands.begin(), b.bands.end(), [](const doc::PaintBand& x, const doc::PaintBand& y) { return x.id == y.id; });
}

}  // namespace

TurnView::TurnView(ViewContext& ctx, VisualizerPort& port, PrintPane& pane, PrintPicture& picture)
    : Control("turned"), ctx_(ctx), port_(port), pane_(pane), picture_(picture) {
  setInfo("Spectrogram",
          "The spectrogram, turned: its front edge is what sounds now, what came before runs away from it. Drag to turn it, Shift and drag to move "
          "it, Alt+wheel to come closer; let go of it near Flat or Front and it goes there. Ctrl+wheel shows more or less time, Ctrl+Alt+wheel "
          "and wheel zoom and scroll in frequency, Shift+wheel goes through the song. The EQ that is painted on stands in the front edge: drag its "
          "bands, wheel for Q, double-click for a new one, right-click for more.");
  orbit_.pose = turn::kFlat;
  orbit_.limits = turn::kLimits;
  for (uint32_t r = 0; r < kRows; ++r) perDb_[r] = 1.0f / (kPeakDb - floorDbAt(dsp::sourceRowHz(static_cast<float>(r) + 0.5f)));
  setVisible(false);
}

TurnView::~TurnView() = default;

// ---- which view ------------------------------------------------------------------------------------------------------------

void TurnView::setModeNow(TurnMode m) {
  if (std::exchange(mode_, m) != m && onMode) onMode();
}

void TurnView::setMode(TurnMode m, bool turning) {
  const cam3d::Pose& to = m == TurnMode::Flat ? turn::kFlat : m == TurnMode::Front ? turn::kFront : turn::k3D;
  if (m == TurnMode::Flat && !on_) return;
  (void)cancel();
  if (m != TurnMode::Flat) leave();
  setModeNow(m);
  if (turning) {
    orbit_.turnTo(to, kTurnSeconds);
  } else {
    orbit_.stopSnap();
    orbit_.pose = to;
    if (m == TurnMode::Flat) {
      land();
      return;
    }
  }
  wake();
  changed();
}

void TurnView::leave() {
  if (std::exchange(on_, true)) return;
  picture_.keepHeights(true);
  timed_ = false;
  nowStale_ = true;
  last_ = 0.0;
  setVisible(true);
  pane_.turned(true);
}

void TurnView::land() {
  if (!std::exchange(on_, false)) return;
  picture_.keepHeights(false);
  hover_ = {}, pointer_.reset(), pointed_.clear();
  away_ = 0.0f, front_ = 0.0f;
  edited_ = {};
  eq_.reset(), nodes_.clear(), stands_ = false;
  terrain_.release();  // (its textures: 15 MB in a large window; attach() makes them again)
  setVisible(false);
  setModeNow(TurnMode::Flat);
  pane_.turned(false);
}

void TurnView::setEdited(const Edited& e) {
  if (e == edited_) {
    // (the EQ itself may be another one: every edit comes by here)
    if (on_ && e.lines != nullptr && (e.lines->eq().has_value() != eq_.has_value() || (eq_ && !sameBands(*eq_, *e.lines->eq())))) wake(), changed();
    return;
  }
  if (std::exchange(dragged_, {}).valid() && edited_.lines != nullptr) edited_.lines->end(false);  // (a drag of the picture goes on)
  hover_ = {};
  if (on_ && mode_ == TurnMode::Flat && e.lines == nullptr) {  // on the way back: it stays, in nobody's hands, and fades with all the rest
    edited_.lines = nullptr;
    return;
  }
  if (!(e.time == edited_.time)) eq_.reset(), nodes_.clear();  // (read again)
  edited_ = e;
  nowStale_ = true;
  if (e.together && motion_ != nullptr)
    for (Slot& s : slots_) s.stale = true;
  if (on_) wake(), changed();
}

void TurnView::setHighlight(const HighlightTool* t) {
  highlight_ = t;
  if (on_) changed();
}

void TurnView::setMotion(const BandMotion* m) {
  motion_ = m;
  motionStamp_ = 0;
  nowStale_ = true;
  for (Slot& s : slots_) s.stale = true;
  if (on_) wake(), changed();
}

void TurnView::wake() {
  if (!on_) return;
  if (onScreen(*this)) requestFrame();
  else missed_ = true;
}

void TurnView::sourcesChanged() {
  nowStale_ = true;
  // (Other EQs or colours of the same ones, every step of a drag: what falls goes on falling.)
  const std::span<const PrintPicture::Source> now = pane_.sources();
  if (!std::equal(now.begin(), now.end(), heldOf_.begin(), heldOf_.end(), [](const PrintPicture::Source& a, uint32_t b) { return a.number == b; })) {
    heldOf_.clear();
    for (const PrintPicture::Source& x : now) heldOf_.push_back(x.number);
    held_.fill(0.0f);
    heldEach_.assign(now.size() * kRows, 0.0f);
    other_.fill(0.0f);
  }
  if (on_) wake(), changed();
}

// ---- time ------------------------------------------------------------------------------------------------------------------

double TurnView::ticksPerSecond(double tick) const { return ctx_.doc()->timeline->tempoMap.bpmAt(static_cast<Ticks>(tick)) / 60.0 * static_cast<double>(kPpq); }

bool TurnView::readTime(float dt) {
  const PlayheadSnapshot ph = ctx_.transport().playhead();
  const double shown = pane_.plotRect().w / pane_.devicePxPerTick();
  const double now = static_cast<double>(ph.playing ? ph.tick : ctx_.startMarker());
  double end = ph.playing || now >= shown ? now : shown;
  if (!ph.playing && highlight_ != nullptr && highlight_->has())
    if (const HighlightShape::Bounds& h = highlight_->shape().bounds(); h.x1 > now && h.x0 < now + shown) end = std::max(end, std::min(h.x1 + 0.03 * shown, now + 0.9 * shown));
  const double second = ticksPerSecond(now);
  const bool jumped = timed_ && (ph.playing != playing_ || (ph.playing ? now < now_ || now - now_ > kJump * second : now != now_ || (end != end_ && shown == flatTicks_)));
  bool moved = !timed_ || now != now_ || end != end_ || shown != flatTicks_;
  if (jumped) {
    // From where the box is to where it belongs, in one glide; not across half the song.
    const double way = end_ + slip_ * (1.0 - static_cast<double>(turn::smooth(slipWay_))) - end;
    slip_ = std::fabs(way) <= 2.0 * shown ? way : 0.0;
    slipWay_ = 0.0f;
  }
  const bool gliding = slip_ != 0.0;
  if (gliding && !jumped) {
    slipWay_ = std::min(1.0f, slipWay_ + dt / kGlideSeconds);
    if (slipWay_ >= 1.0f) slip_ = 0.0;
  }
  const float after = ph.playing ? 0.0f : 1.0f;
  if (!timed_) after_ = after, slip_ = 0.0;
  const bool fades = after_ != after;
  if (fades) after_ = after > after_ ? std::min(after, after_ + dt / kAfterSeconds) : std::max(after, after_ - dt / kAfterSeconds);
  if (moved || ph.playing != playing_) nowStale_ = true;
  playing_ = ph.playing, now_ = now, end_ = end, flatTicks_ = shown, timed_ = true;
  return moved || gliding || fades;
}

void TurnView::lay() {
  away_ = turn::awayOf(orbit_.pose), front_ = turn::frontOf(orbit_.pose);
  const double from = pane_.originTick();
  const double way = end_ + slip_ * (1.0 - static_cast<double>(turn::smooth(slipWay_))) - flatTicks_ - from;
  const double s = std::max(0.0, static_cast<double>(away_ - kOver) / (1.0 - static_cast<double>(kOver)));  // (what the flat pane draws over the picture does not slide)
  double gone = way * s;
  dip_ = 1.0f;
  if (std::fabs(way) > 2.0 * flatTicks_) {
    // Too far to slide there: it leaves the one place in the dark and arrives at the other.
    const double step = std::copysign(flatTicks_, way);
    gone = s < 0.5 ? step * 2.0 * s : way - step * 2.0 * (1.0 - s);
    dip_ = turn::smooth(static_cast<float>(std::fabs(2.0 * s - 1.0)));
  }
  window_ = {from + gone, from + gone + flatTicks_, now_};
  if (s >= 1.0 && slip_ == 0.0) window_ = {end_ - flatTicks_, end_, now_};  // (to the last bit: now is in the box)
}

PrintPicture::Span TurnView::span() const noexcept {
  const double per = pane_.devicePxPerTick(), t0 = std::max(0.0, window_.t0);
  return {t0, per, 0.0f, static_cast<float>(std::max(1.0, (window_.t1 - t0) * per))};
}

// ---- the picture's heights --------------------------------------------------------------------------------------------------

void TurnView::printed(PrintPicture::Look look, double from, double to) {
  if (read(look, from, to)) changed();
}

bool TurnView::read(PrintPicture::Look look, double from, double to) {
  const UiTree* t = tree();
  if (!on_ || !timed_ || t == nullptr || t->resources() == nullptr || rect().empty()) return false;
  const PrintPicture::Change c = picture_.sync(t->resources()->images, port_.prints(), span(), look, from, to);
  if (c.any()) {
    if (per_ > 0) {
      const double each = column_ * static_cast<double>(per_);
      for (Slot& s : slots_)
        if (static_cast<double>(s.slice + 1) * each > c.from && static_cast<double>(s.slice) * each < c.to) s.stale = true;
    }
    if (!playing_) nowStale_ = true;
    terrain_.pictureChanged();
  }
  if (c.more) requestFrame();
  return c.any();
}

void TurnView::readShape() {
  const bool has = highlight_ != nullptr && highlight_->has();
  if (has ? shape_ == highlight_->shape() : shape_.empty()) return;
  if (has) shape_ = highlight_->shape();
  else shape_.clear();
  nowStale_ = true;
  for (Slot& s : slots_) s.stale = true;
}

uint32_t TurnView::Moves::key() const noexcept {
  uint32_t h = 0;
  for (size_t i = 0; i < n; ++i) {
    const auto db = static_cast<int32_t>(std::lround(all[i].db * 8.0f));
    if (db != 0) h += static_cast<uint32_t>(std::hash<doc::DeviceId>{}(all[i].band)) * 0x9E3779B1u ^ static_cast<uint32_t>(db) * 0x85EBCA77u;
  }
  return h;
}

bool TurnView::movesAt(double tick, Moves& out) const {
  out.n = motion_ != nullptr && eq_ && eq_->active ? std::min(motion_->at(edited_.source, tick, out.all), out.all.size()) : 0;
  return out.n != 0;
}

bool TurnView::movesNow(Moves& out) const {
  (void)movesAt(now_, out);
  if (!playing_) {
    Moves m;
    for (uint32_t i = 1; i < kNowColumns; ++i) {
      if (!movesAt(now_ + i * kColumn, m)) continue;
      for (size_t k = 0; k < m.n; ++k) {
        const auto end = out.all.begin() + static_cast<std::ptrdiff_t>(out.n);
        const auto had = std::find_if(out.all.begin(), end, [&](const BandMove& x) { return x.band == m.all[k].band; });
        if (had == end) out.all[out.n++] = m.all[k];
        else if (std::fabs(m.all[k].db) > std::fabs(had->db)) *had = m.all[k];
      }
    }
  }
  return out.n != 0;
}

void TurnView::cover(Coat& c, uint32_t i, const float* power) const noexcept {
  constexpr uint32_t kCell = kRows / kMaskCells;
  for (uint32_t k = 0; k < kMaskCells; ++k) {
    const float with = 1.0f + static_cast<float>(eq_->mix) * (std::sqrt(power[k * kCell + kCell / 2]) - 1.0f);
    const float s = 1.0f - std::exp(-std::fabs(20.0f * std::log10(std::max(with, 3e-5f))) / kCoatDb);
    if (s > c.strong[k]) c.strong[k] = s, c.band[k] = static_cast<uint8_t>(i);
  }
}

void TurnView::mark(const Coat& c, const bool* lit, float* cells) const noexcept {
  for (uint32_t k = 0; k < kMaskCells; ++k) cells[k] = terrainMark(lit == nullptr || lit[k], c.strong[k], c.band[k]);
}

bool TurnView::pushOf(const Moves& m, double tick, float* db, Coat* coat) const {
  alignas(32) std::array<float, kRows> power, one;
  power.fill(1.0f);
  bool any = false;
  for (size_t i = 0; i < m.n; ++i) {
    const doc::PaintBand* b = band(m.all[i].band);
    if (b == nullptr || std::fabs(m.all[i].db) < 0.05f) continue;
    one.fill(1.0f);
    timesBand(*b, edited_.time.lane(tick), ctx_.sampleRate() * eq_->oversample, one.data(), static_cast<double>(m.all[i].db));
    if (coat != nullptr) cover(*coat, static_cast<uint32_t>(b - eq_->bands.data()), one.data());
    for (uint32_t r = 0; r < kRows; ++r) power[r] *= one[r];
    any = true;
  }
  if (any)
    for (uint32_t r = 0; r < kRows; ++r) {
      const float with = 1.0f + static_cast<float>(eq_->mix) * (std::sqrt(power[r]) - 1.0f);  // (what a Mix leaves of it)
      db[r] = 20.0f * std::log10(std::max(with, 3e-5f));
    }
  return any;
}

uint32_t TurnView::slice(int64_t n, float* out, Coat& coat) const {
  alignas(32) std::array<uint16_t, kRows> most;
  most.fill(0);
  for (int64_t c = n * per_; c < (n + 1) * per_; ++c)
    if (const uint16_t* h = picture_.heights(c); h != nullptr)
      for (uint32_t r = 0; r < kRows; r += 16)
        _mm256_store_si256(reinterpret_cast<__m256i*>(most.data() + r),
                           _mm256_max_epu16(_mm256_load_si256(reinterpret_cast<const __m256i*>(most.data() + r)), _mm256_loadu_si256(reinterpret_cast<const __m256i*>(h + r))));
  for (uint32_t r = 0; r < kRows; ++r) out[r] = static_cast<float>(most[r]) * (1.0f / 65535.0f);
  const double middle = (static_cast<double>(n) + 0.5) * column_ * static_cast<double>(per_);
  coat = {};
  Moves moves;
  std::array<float, kRows> db;
  if (movesAt(middle, moves) && pushOf(moves, middle, db.data(), &coat) && edited_.together)
    for (uint32_t r = 0; r < kRows; ++r)
      if (out[r] > 0.0f) out[r] = std::clamp(out[r] + db[r] * perDb_[r], 0.0f, 1.0f);
  return moves.key();
}

// The slices [first, last] into their slots, those that are not there or not as they are now.
void TurnView::slices(int64_t first, int64_t last) {
  const double each = column_ * static_cast<double>(per_);
  bool cut = false;
  thread_local std::vector<HighlightShape::Stretch> stretches;  // lint-static-ok: UI thread scratch
  stretches.clear();
  size_t at = 0;
  uint32_t begin = 0;
  batch_.clear();
  const auto flush = [&] {
    if (!batch_.empty()) terrain_.setLevels(begin, batch_);
    batch_.clear();
  };
  for (int64_t n = first; n <= last; ++n) {
    const auto slot = static_cast<uint32_t>(n % kTerrainSlots);
    Slot& s = slots_[slot];
    if (slot == 0 || (s.slice == n && !s.stale)) flush();
    if (s.slice == n && !s.stale) continue;
    if (batch_.empty()) begin = slot;
    const size_t base = batch_.size();
    batch_.resize(base + kTerrainCols, 0.0f);
    float* out = batch_.data() + base;
    Coat coat;
    s = {n, false, slice(n, out, coat)};
    const bool shaped = !shape_.empty();
    std::array<bool, kMaskCells> lit{};
    if (shaped && !std::exchange(cut, true))
      shape_.cut(HighlightShape::Cut::X, 0.0, each, static_cast<double>(n) * each, static_cast<double>(last + 1) * each, stretches);
    while (at < stretches.size() && stretches[at].strip < n) ++at;
    for (size_t k = at; k < stretches.size() && stretches[k].strip == n; ++k) {
      constexpr double kPer = static_cast<double>(kMaskCells) / kRows;
      const auto a = static_cast<int64_t>(std::floor(stretches[k].lo * kPer)), b = static_cast<int64_t>(std::ceil(stretches[k].hi * kPer));
      for (int64_t c = std::max<int64_t>(a, 0); c < std::min<int64_t>(b, kMaskCells); ++c) lit[static_cast<size_t>(c)] = true;
    }
    mark(coat, lit.data(), out + kRows);
  }
  flush();
}

// ---- now -------------------------------------------------------------------------------------------------------------------

void TurnView::readNow(float dt) {
  waited_ += dt;
  if (!nowStale_ && nowAt_ == now_) return;
  dt = std::exchange(waited_, 0.0f);  // (the playhead stands for some frames between two of the engine's blocks)
  const size_t n = picture_.sources();
  std::array<uint16_t, kRows> sum;
  each_.resize(n * kRows);
  heldEach_.resize(n * kRows, 0.0f);
  const bool summed = picture_.summed();  // (each_: how much of the colour is whose)
  if (playing_) {
    printedTo_ = picture_.front(port_.prints(), now_, kHold * ticksPerSecond(now_), sum_.data(), each_.data());
  } else {
    printedTo_ = -1.0;
    read_.resize(n * kRows);
    sum_.fill(0);
    std::fill(each_.begin(), each_.end(), uint16_t{0});
    for (uint32_t i = 0; i < kNowColumns; ++i) {
      if (picture_.front(port_.prints(), now_ + i * kColumn, 0.0, sum.data(), read_.data()) < 0.0) continue;
      if (summed)  // (of the moment it is the loudest)
        for (uint32_t r = 0; r < kRows; ++r)
          for (size_t k = r; k < each_.size() && sum[r] > sum_[r]; k += kRows) each_[k] = read_[k];
      for (uint32_t r = 0; r < kRows; ++r) sum_[r] = std::max(sum_[r], sum[r]);
      for (size_t k = 0; k < each_.size() && !summed; ++k) each_[k] = std::max(each_[k], read_[k]);
    }
  }
  const float keep = playing_ && dt > 0.0f ? std::exp(-dt / kFall) : 0.0f;
  const auto fall = [keep](std::span<float> held, std::span<const uint16_t> now) {
    for (size_t i = 0; i < held.size(); ++i) held[i] = std::max(held[i] * keep, static_cast<float>(now[i]) * (1.0f / 65535.0f));
  };
  fall(held_, sum_);
  if (summed) {  // (whose it is follows quickly: it pulses as partials beat)
    const float still = playing_ && dt > 0.0f ? std::exp(-dt / kFollow) : 0.0f;
    for (size_t i = 0; i < heldEach_.size(); ++i) heldEach_[i] = mix(static_cast<float>(each_[i]) * (1.0f / 65535.0f), heldEach_[i], still);
    for (uint32_t r = 0; r < kRows; ++r) {
      uint32_t theirs = 0;
      for (size_t k = r; k < each_.size(); k += kRows) theirs += each_[k];
      const float rest = sum_[r] != 0 ? 1.0f - static_cast<float>(theirs) * (1.0f / 65535.0f) : 0.0f;
      other_[r] = mix(rest > 0.01f ? rest : 0.0f, other_[r], still);
    }
  }
  else fall(heldEach_, each_);
  nowAt_ = now_;
  nowStale_ = false;

  // Which sources have a line: the loudest, should there be too many; a single one is what is seen anyway.
  // Summed: one line, in the blend of their colours.
  curveOf_.clear();
  if (summed) curveOf_.push_back(0);
  else if (n > 1) {
    std::vector<std::pair<float, uint32_t>> peaks;
    for (uint32_t i = 0; i < n; ++i)
      if (const float p = *std::max_element(heldEach_.begin() + static_cast<std::ptrdiff_t>(i * kRows), heldEach_.begin() + static_cast<std::ptrdiff_t>((i + 1) * kRows)); p > 0.0f) peaks.push_back({p, i});
    if (peaks.size() > kMostCurves) {
      std::nth_element(peaks.begin(), peaks.begin() + kMostCurves, peaks.end(), std::greater<>());
      peaks.resize(kMostCurves);
    }
    for (const auto& p : peaks) curveOf_.push_back(p.second);
    std::sort(curveOf_.begin(), curveOf_.end());
  }

  // The live slot, one a line, the outline.
  std::array<float, kRows> db;
  Coat coat;
  Moves moves;
  pushed_ = movesNow(moves) && pushOf(moves, now_, db.data(), &coat);
  const auto moved = [&](std::span<const float> h, float* out, float way) {
    for (uint32_t r = 0; r < kRows; ++r) out[r] = h[r] > 0.0f && way != 0.0f ? std::clamp(h[r] + way * db[r] * perDb_[r], 0.0f, 1.0f) : h[r];
  };
  const float down = pushed_ && edited_.together ? 1.0f : 0.0f;
  batch_.assign((1 + curveOf_.size() + (pushed_ ? 1 : 0)) * kTerrainCols, 0.0f);
  moved(held_, batch_.data(), down);
  if (summed) {
    const std::span<const PrintPicture::Source> sources = pane_.sources();
    std::vector<std::array<float, 4>> colours;
    for (size_t i = 0; i < std::min(n, sources.size()); ++i) {
      const Rgbf c = rgbOf(shade(rampAt(sources[i].colour, 0.75f), false, sources[i].dimmed));
      colours.push_back(mixable(c.r, c.g, c.b));
    }
    colours.push_back(SumMixer::kUnknown);
    std::vector<float> weights(colours.size());
    float* const line = batch_.data() + kTerrainCols;
    std::copy_n(batch_.data(), kRows, line);
    for (uint32_t c = 0; c < kMaskCells; ++c) {
      // (Where its rows are loud, not where they are many.)
      std::fill(weights.begin(), weights.end(), 0.0f);
      for (uint32_t r = c * kRows / kMaskCells; r < (c + 1) * kRows / kMaskCells; ++r)
        for (size_t i = 0; i < weights.size(); ++i) weights[i] += (i + 1 < weights.size() ? heldEach_[i * kRows + r] : other_[r]) * (held_[r] * held_[r] + 1e-6f);
      const Rgbf x = blended(weights, colours);
      line[kRows + c] = terrainColour(x.r, x.g, x.b);
    }
  }
  for (size_t k = 0; k < curveOf_.size() && !summed; ++k) moved(std::span<const float>(heldEach_).subspan(curveOf_[k] * size_t{kRows}, kRows), batch_.data() + (1 + k) * kTerrainCols, down);
  // A line steps back where another one is over it: 16 of them stay readable, each where it is the loudest.
  constexpr uint32_t kCell = kRows / kMaskCells;
  std::array<float, kMaskCells> top{};
  std::vector<float>& own = cells_;
  own.assign(curveOf_.size() * kMaskCells, 0.0f);
  for (size_t k = 0; k < curveOf_.size() && !summed; ++k)
    for (uint32_t r = 0; r < kRows; ++r) {
      float& cell = own[k * kMaskCells + r / kCell];
      cell = std::max(cell, batch_[(1 + k) * kTerrainCols + r]);
      top[r / kCell] = std::max(top[r / kCell], cell);
    }
  for (size_t k = 0; k < curveOf_.size() && !summed; ++k)
    for (uint32_t c = 0; c < kMaskCells; ++c) batch_[(1 + k) * kTerrainCols + kRows + c] = mix(1.0f, kUnder, turn::smooth((top[c] - own[k * kMaskCells + c]) / kUnderBy));
  if (pushed_) {
    moved(held_, without_.data(), edited_.together ? 0.0f : -1.0f);
    std::copy(without_.begin(), without_.end(), batch_.end() - kTerrainCols);
    mark(coat, nullptr, batch_.data() + batch_.size() - kMaskCells);
  }
  std::array<bool, kMaskCells> lit;
  for (uint32_t c = 0; c < kMaskCells; ++c) lit[c] = shape_.empty() || shape_.contains({now_, (c + 0.5) * kRows / kMaskCells});
  mark(coat, lit.data(), batch_.data() + kRows);
  terrain_.setLevels(kTerrainLiveSlot, batch_);
}

// ---- the EQ ----------------------------------------------------------------------------------------------------------------

const doc::PaintBand* TurnView::band(doc::DeviceId id) const noexcept {
  if (eq_ && id.valid())
    for (const doc::PaintBand& b : eq_->bands)
      if (b.id == id) return &b;
  return nullptr;
}

void TurnView::readEq() {
  if (!editable() && mode_ == TurnMode::Flat) return;  // (it fades)
  const std::optional<doc::PaintEq>* now = edited_.lines != nullptr && edited_.lines->target().track.valid() ? &edited_.lines->eq() : nullptr;
  stands_ = now != nullptr && (!*now || (*now)->form == doc::EqForm::Plain);
  const bool axis = eqRow0_ != across_.row0 || eqRow1_ != across_.row1 || hz_.empty();
  const uint64_t stamp = motion_ != nullptr ? motion_->stamp() : 0;
  if (stands_ && *now && eq_ && !axis && sameBands(*eq_, **now) && !(eqMoves_ && eqTick_ != now_)) {
    if (stamp != eqStamp_ || eqTick_ != now_) {
      eqStamp_ = stamp, eqTick_ = now_;
      if (!totalFull_.empty()) readBands();
    }
    return;
  }
  if (stands_ && axis) {
    // The points lie evenly on the EQ display's axis.
    eqRow0_ = across_.row0, eqRow1_ = across_.row1;
    hz_.resize(kCurvePoints), curveRow_.resize(kCurvePoints);
    const double lo = panel::tOfHz(hzOfRow(eqRow0_)), hi = panel::tOfHz(hzOfRow(eqRow1_));
    for (uint32_t i = 0; i < kCurvePoints; ++i) {
      hz_[i] = panel::hzOfT(lo + (hi - lo) * i / (kCurvePoints - 1));
      curveRow_[i] = rowOfHz(hz_[i]);
    }
  }
  if (!stands_ || !*now) {
    eq_.reset(), nodes_.clear(), total_.clear(), bandDb_.clear(), bandFull_.clear(), totalFull_.clear();
    return;
  }
  eq_ = **now;
  eqTick_ = now_, eqStamp_ = stamp;
  eqMoves_ = std::any_of(eq_->bands.begin(), eq_->bands.end(), [](const doc::PaintBand& b) { return !b.moved && !b.still(); });
  const double rate = ctx_.sampleRate() * eq_->oversample;
  whole_.assign(kCurvePoints, eq_->active && eq_->outputKnown ? std::pow(10.0, eq_->outputDb / 20.0) : 1.0);
  bandDb_.resize(eq_->bands.size()), bandFull_.resize(eq_->bands.size()), dynamicH_.resize(eq_->bands.size()), bandNow_.assign(eq_->bands.size(), 0.0f);
  nodes_.clear();
  bool dynamic = false;
  for (uint32_t i = 0; i < eq_->bands.size(); ++i) {
    const doc::PaintBand& b = eq_->bands[i];
    one_.assign(kCurvePoints, 1.0);
    if (!b.moved) timesBandAt(b, edited_.time.lane(now_), rate, hz_, one_.data());  // (what a cable makes of a band is not known here, nor in the picture)
    dynamicH_[i].clear(), bandFull_[i].clear();
    std::vector<float>& db = b.dynamic && b.active ? bandFull_[i] : bandDb_[i];
    db.resize(kCurvePoints);
    for (uint32_t k = 0; k < kCurvePoints; ++k) db[k] = dbOf(one_[k]);
    if (b.dynamic && b.active) {
      dynamic = dynamic || eq_->active;
      dynamicH_[i] = one_;
    } else if (eq_->active) {
      for (uint32_t k = 0; k < kCurvePoints; ++k) whole_[k] *= one_[k];
    }
    if (b.still()) nodes_.push_back({b.id, i + 1, b.type, panel::bandColour(i), {}, b.moved || !b.active || !eq_->active, doc::bandTypeHasGain(b.type)});
  }
  totalFull_.clear();
  if (dynamic) {
    one_ = whole_;
    for (const std::vector<std::complex<double>>& h : dynamicH_)
      for (size_t k = 0; k < h.size(); ++k) one_[k] *= h[k];
    mixed(one_, totalFull_);
  }
  readBands();
}

// A dynamic band lets a share of what it makes of the sound at its Gain into it (pq/dsp/band_dynamics.h).
void TurnView::readBands() {
  Moves moves;
  (void)movesNow(moves);
  one_ = whole_;
  for (size_t i = 0; i < dynamicH_.size(); ++i) {
    if (dynamicH_[i].empty()) continue;
    const doc::DeviceId id = eq_->bands[i].id;
    bandNow_[i] = 0.0f;
    for (size_t k = 0; k < moves.n; ++k)
      if (moves.all[k].band == id) bandNow_[i] = moves.all[k].db;
    const double share = dsp::bandDynamicsShare(std::fabs(static_cast<double>(bandNow_[i])), eq_->bands[i].gain.at(edited_.time.lane(now_)));
    bandDb_[i].resize(kCurvePoints);
    for (uint32_t k = 0; k < kCurvePoints; ++k) {
      const std::complex<double> h = 1.0 + share * (dynamicH_[i][k] - 1.0);
      bandDb_[i][k] = dbOf(h);
      if (eq_->active) one_[k] *= h;
    }
  }
  mixed(one_, total_);
}

void TurnView::mixed(std::span<const std::complex<double>> wet, std::vector<float>& db) const {
  const double much = eq_->active && eq_->mixKnown ? eq_->mix : 1.0;
  db.resize(wet.size());
  for (size_t k = 0; k < wet.size(); ++k) db[k] = dbOf(1.0 + much * (wet[k] - 1.0));
}

Vec2 TurnView::place(double hz, double db) const noexcept {
  const double t = window_.t1 > window_.t0 ? 2.0 * (window_.now - window_.t0) / (window_.t1 - window_.t0) - 1.0 : 1.0;
  return view_(across_.at(rowOfHz(hz)), static_cast<float>(std::clamp(db / kEqDb, -1.0 / kEqReach, 1.0 / kEqReach)) * kEqReach * turn::kHeight, static_cast<float>(std::clamp(t, -1.0, 1.0)));
}

void TurnView::placeNodes() {
  for (Node& n : nodes_) {
    const doc::PaintBand* b = band(n.band);
    const double hz = b->frequency.at(now_);
    double db = n.gains ? b->gain.at(now_) : 0.0;
    if (!n.gains) {  // on its own curve
      const auto k = static_cast<size_t>(std::upper_bound(hz_.begin(), hz_.end(), hz) - hz_.begin());
      const std::vector<float>& v = bandDb_[n.number - 1];
      if (k > 0 && k < v.size()) db = v[k - 1] + (v[k] - v[k - 1]) * (hz - hz_[k - 1]) / (hz_[k] - hz_[k - 1]);
      db = std::clamp(db, -kEqDb, kEqDb);
    }
    n.at = place(hz, db);
    if (hz < hz_.front() * 0.999 || hz > hz_.back() * 1.001) n.at = {-1e6f, -1e6f};  // (scrolled out of the picture)
  }
}

std::optional<Vec2> TurnView::nodeOf(doc::DeviceId id) const {
  for (const Node& n : nodes_)
    if (n.band == id) return n.at;
  return std::nullopt;
}

const TurnView::Node* TurnView::nodeAt(Vec2 p) const noexcept {
  if (!editable() || facing() < kFacing) return nullptr;
  const float unit = kEqSize * (tree() != nullptr ? tree()->scale() : 1.0f), r = panel::nodeReach(unit) * unit;
  const Node* best = nullptr;
  float most = r * r;
  for (const Node& n : nodes_) {
    const float dx = n.at.x - p.x, dy = n.at.y - p.y, d = dx * dx + dy * dy;
    if (d <= most) best = &n, most = d;
  }
  return best;
}

// ---- the terrain -----------------------------------------------------------------------------------------------------------

bool TurnView::prepare(TexturePool* images) {
  const IRect r = rect();
  if (images == nullptr || r.empty()) return false;
  if (terrain_.attach(images, kMostCurves + 2)) {
    for (Slot& s : slots_) s = {};
    nowStale_ = true;
  }
  if (!timed_) (void)readTime(0.0f);
  lay();
  (void)read(PrintPicture::Look::None);
  if (picture_.texture() == 0 || picture_.columnTicks() <= 0.0) return false;

  const float s = tree()->scale();
  const Rect all = r.toRect();
  const Rect turned{all.x0 + 34.0f * s, all.y0 + 16.0f * s, all.x1 - 34.0f * s, all.y1 - 26.0f * s};
  view_ = turn::projector(orbit_.pose, pane_.plotRect().toRect(), turned);
  across_ = {pane_.row0(), pane_.row1(), away_};

  const double ticks = window_.t1 - window_.t0;
  const auto per = std::max<int64_t>(1, static_cast<int64_t>(std::ceil(ticks / picture_.columnTicks() / (kTerrainSlots - 5))));
  if (per != per_ || picture_.columnTicks() != column_) {
    per_ = per, column_ = picture_.columnTicks();
    for (Slot& x : slots_) x = {};
  }
  readShape();
  readEq();
  if (motion_ != nullptr)
    if (const uint64_t stamp = motion_->stamp(); stamp != motionStamp_) {
      motionStamp_ = stamp;
      nowStale_ = true;
      const double each = column_ * static_cast<double>(per_), near = playing_ ? now_ - kReach * ticksPerSecond(now_) : -1.0;
      Moves m;  // (only where they did something else than what is on the terrain)
      for (Slot& x : slots_)
        if (!x.stale && static_cast<double>(x.slice + 1) * each > near) (void)movesAt((static_cast<double>(x.slice) + 0.5) * each, m), x.stale = m.key() != x.moved;
    }
  readNow(0.0f);
  placeNodes();

  // The rows: the box' far edge, a slice's middle each, now, the near edge.
  const double each = column_ * static_cast<double>(per_);
  const double a = std::max(window_.t0, 0.0), b = window_.t1;
  const double heard = playing_ ? printedTo_ >= 0.0 ? std::min(printedTo_, now_) : now_ : b;  // while playing nothing is known after it
  wall_ = now_ >= a && now_ <= b;
  const auto first = std::max<int64_t>(0, static_cast<int64_t>(std::floor(a / each - 0.5))), last = static_cast<int64_t>(std::floor(b / each + 0.5));
  // Turned and playing a slice is there once all of it is known, so that it is uploaded once; the wall stands before the next one.
  const bool whole = playing_ && away_ >= 1.0f;
  slices(first, whole ? std::min(last, static_cast<int64_t>(std::floor(heard / each)) - 1) : last);

  rows_.clear(), looks_.clear();
  // (from a whole number of the ring's lines on, so that a row's column is a small number)
  const double lines = picture_.lines(), base = std::floor(a / column_ / lines) * lines;
  const TimeSigMap& sig = ctx_.doc()->timeline->sigMap;
  const double bar = static_cast<double>(ticksPerBar(sig.signatureAt(static_cast<Ticks>(a))));
  int64_t bars = 1;
  while (ticks / (bar * static_cast<double>(bars)) > 12.0) bars *= 2;
  const int64_t bar0 = sig.ticksToBarBeat(static_cast<Ticks>(a)).bar / bars * bars;
  const auto barAt = [&](double tick) {
    const auto at = static_cast<Ticks>(tick);
    const int64_t n = sig.ticksToBarBeat(at).bar;
    const Ticks t0 = sig.barToTicks(n), t1 = sig.barToTicks(n + 1);
    return static_cast<float>((static_cast<double>(n - bar0) + (tick - static_cast<double>(t0)) / static_cast<double>(t1 - t0)) / static_cast<double>(bars));
  };
  const float tNow = static_cast<float>(2.0 * (now_ - window_.t0) / ticks - 1.0);
  const float after = turn::smooth(after_), behind = mix(1.0f, 0.18f, front_);
  // The dark around a highlight: none while nothing of it is in the box; it comes and goes within 0.3 s of the song.
  float dark = 0.0f;
  bool ahead = false;  // it is (also) in what comes after now: that part is there to be looked at
  if (!shape_.empty()) {
    const HighlightShape::Bounds& h = shape_.bounds();
    const auto in = [soft = 0.3 * ticksPerSecond(now_)](double far) { return turn::smooth(static_cast<float>(far / soft)); };
    ahead = after > 0.0f && h.x1 > now_ && h.x0 < window_.t1;
    dark = std::max(std::min(in(now_ - h.x0), in(h.x1 - window_.t0)), ahead ? after * (1.0f - front_) : 0.0f);
  }
  const float afterRise = ahead ? kAheadRise : kAfterRise, afterLight = ahead ? kAheadLight : kAfterLight;
  const auto add = [&](double tick, float slotA, float slotB, float share, bool later) {
    TerrainRow row;
    row.slotA = slotA, row.slotB = slotB, row.mix = share;
    row.T = static_cast<float>(2.0 * (tick - window_.t0) / ticks - 1.0);
    if (!rows_.empty()) {
      const TerrainRow& p = rows_.back();
      row.refA = p.slotA, row.refB = p.slotB, row.refMix = p.mix;
      row.invDT = row.T - p.T > 1e-5f ? 1.0f / (row.T - p.T) : 0.0f;
    }
    // Older: darker, slowly at first; at the back it is all but gone.
    const float age = 0.5f * std::max(0.0f, tNow - row.T);
    const float light = later ? after * afterLight * (1.0f - front_) : behind * (1.0f - 0.9f * turn::smooth(age * 0.95f));
    rows_.push_back(row);
    looks_.push_back({static_cast<float>(tick / column_ - base), later ? mix(1.0f, afterRise, away_) : 1.0f, mix(1.0f, light, away_) * dip_, barAt(tick)});
  };
  // At `tick`, between the middles of the two slices around it.
  const auto between = [&](double tick, bool later) {
    const double at = std::max(0.0, tick / each - 0.5);
    const auto n = static_cast<int64_t>(at);
    add(tick, static_cast<float>(n % kTerrainSlots), static_cast<float>((n + 1) % kTerrainSlots), static_cast<float>(at - static_cast<double>(n)), later);
  };
  const auto live = [&] {
    if (rows_.empty()) between(a, false);
    frontRow_ = static_cast<uint32_t>(rows_.size());
    add(now_, static_cast<float>(kTerrainLiveSlot), static_cast<float>(kTerrainLiveSlot), 0.0f, false);
  };
  bool passed = !wall_;
  const bool unseen = away_ >= 1.0f && after <= 0.0f;  // what lies after now
  if (!wall_ || now_ > a) between(a, now_ < a);
  for (int64_t n = first; n <= last; ++n) {
    const double at = (static_cast<double>(n) + 0.5) * each;
    if (at <= a) continue;
    if (at >= b) break;
    if (!passed && at > now_) {
      live(), passed = true;
      if (unseen) break;
      between(now_, true);
    }
    if (whole && static_cast<double>(n + 1) * each > heard) continue;
    add(at, static_cast<float>(n % kTerrainSlots), static_cast<float>(n % kTerrainSlots), 0.0f, passed && now_ < at && wall_);
  }
  if (!passed) live();
  if (!(unseen && wall_) && window_.t1 - now_ > 1e-6 * ticks) {
    if (wall_ && rows_.size() == frontRow_ + 1) between(now_, true);
    between(b, wall_ || now_ < a);
  }
  if (!wall_) frontRow_ = static_cast<uint32_t>(rows_.size() - 1);
  if (rows_.size() < 2) return false;

  TerrainView v;
  std::copy_n(view_.R, 9, v.R);
  v.sx = view_.sx, v.sy = view_.sy, v.cx = view_.cx - all.x0, v.cy = view_.cy - all.y0, v.perspK = view_.perspK;
  v.floorDb = 0.0f, v.invRange = 1.0f, v.height = turn::kHeight;
  v.shading = 0.75f * away_ * (1.0f - front_), v.emissive = 1.0f;
  TerrainPicture pic;
  pic.texture = picture_.texture();
  pic.lines = static_cast<float>(picture_.lines()), pic.rows = static_cast<float>(kRows);
  pic.row0 = static_cast<float>(across_.row0), pic.row1 = static_cast<float>(across_.row1);
  pic.hz0 = dsp::SourceColumn::kFMin, pic.octaves = std::log2(dsp::SourceColumn::kFMax / dsp::SourceColumn::kFMin);
  pic.bend = across_.bend, pic.bendHz = static_cast<float>(panel::kAxisHz);
  const float lift = 1.0f + 0.3f * away_ * (1.0f - front_);  // (turned, the ground can be told from the room it stands in)
  pic.ground[0] = static_cast<float>(redOf(kGround)) / 255.0f * lift, pic.ground[1] = static_cast<float>(greenOf(kGround)) / 255.0f * lift;
  pic.ground[2] = static_cast<float>(blueOf(kGround)) / 255.0f * lift;
  pic.lift = 0.85f * away_ * (1.0f - 0.5f * front_);
  pic.thin = front_;
  pic.lit = kMaskDark * dark * away_;
  if (motion_ != nullptr && eq_) {  // where dynamic bands work, in their colours
    pic.tint = away_ * (1.0f - 0.4f * front_);
    for (uint32_t i = 0; i < kTerrainTints; ++i) {
      const Rgba c = panel::bandColour(i);
      pic.tints[i] = {static_cast<float>(redOf(c)) / 255.0f, static_cast<float>(greenOf(c)) / 255.0f, static_cast<float>(blueOf(c)) / 255.0f};
    }
  }
  pic.ruleAlpha = 0.08f * away_, pic.barAlpha = 0.17f * away_ * (1.0f - front_);
  pic.wallAlpha = wall_ ? mix(0.0f, mix(0.85f, 0.55f, front_), away_) * dip_ : 0.0f;
  std::fill(std::begin(pic.rules), std::end(pic.rules), -1.0f);
  size_t rules = 0;
  frequencies(hzOfRow(across_.row0), hzOfRow(across_.row1), [&](double hz, int rank) {
    if (rank <= (across_.row1 - across_.row0 < 0.5 * kRows ? 2 : 1) && rules < kTerrainRules) pic.rules[rules++] = static_cast<float>(rowOfHz(hz));
  });
  pic.front = frontRow_;

  curves_.clear();
  if (wall_ && away_ > 0.0f) {
    const float k = away_ * dip_, clear = eq_ && facing() > kFacing ? 0.75f : 1.0f, fill = 0.42f * std::sqrt(std::min(1.0f, 6.0f / static_cast<float>(std::max<size_t>(curveOf_.size(), 1))));  // under the EQ's curve they step back a little
    const auto line = [&](uint32_t slot, float half, float glow, float under, Rgbf c, float alpha) {
      curves_.push_back({static_cast<float>(slot), half * s, glow, under, c.r, c.g, c.b, std::clamp(alpha * k, 0.0f, 1.0f)});
    };
    const std::span<const PrintPicture::Source> sources = pane_.sources();
    if (picture_.summed()) {
      if (!curveOf_.empty()) line(kTerrainLiveSlot + 1, 0.9f, 0.18f, 0.5f, Rgbf{1.0f, 1.0f, 1.0f}, clear), curves_.back().coat = TerrainCurve::kCells;
    } else for (size_t i = 0; i < curveOf_.size(); ++i) {
      if (curveOf_[i] >= sources.size()) continue;
      const PrintPicture::Source& x = sources[curveOf_[i]];
      line(kTerrainLiveSlot + 1 + static_cast<uint32_t>(i), 0.75f, 0.16f, fill, rgbOf(rampAt(x.colour, 0.75f)), clear * (x.dimmed ? 0.3f : 0.95f));
    }
    const Rgbf one = sources.size() == 1 ? rgbOf(rampAt(sources[0].colour, 0.9f)) : Rgbf{0.92f, 0.93f, 0.96f};
    if (sources.size() == 1) line(kTerrainLiveSlot, 0.9f, 0.2f, 0.45f, one, 1.0f);
    else if (const bool sum = picture_.summed(); !sum || !shape_.empty()) line(kTerrainLiveSlot, 0.6f, 0.0f, 0.0f, one, 0.3f * clear);  // (the sum's line is the outline)
    if (curves_.back().slot == static_cast<float>(kTerrainLiveSlot)) curves_.back().coat = TerrainCurve::kOwnLit;
    // What dynamic bands do now: a sheet in their colours from the level without them down (or up) to the one with them, as
    // strong as they work, its lower edge lit.
    if (pushed_) {
      const auto without = static_cast<float>(kTerrainLiveSlot + 1 + curveOf_.size());
      const Rgbf white{1.0f, 1.0f, 1.0f};
      line(kTerrainLiveSlot + 1 + static_cast<uint32_t>(curveOf_.size()), 0.8f, 0.0f, 0.95f, white, 1.0f);
      curves_.back().to = static_cast<float>(kTerrainLiveSlot), curves_.back().coat = without;
      line(kTerrainLiveSlot, 1.4f, 0.4f, 0.0f, white, 1.0f);
      curves_.back().coat = without;
    }
  }
  return terrain_.render(static_cast<uint32_t>(r.w), static_cast<uint32_t>(r.h), rows_, v, pic, looks_, curves_);
}

// ---- frames ----------------------------------------------------------------------------------------------------------------

void TurnView::onFrame(double now) {
  const float dt = last_ > 0.0 ? static_cast<float>(std::clamp(now - last_, 0.0, 0.1)) : 0.0f;  // (the first after a rest: from here on)
  last_ = now;
  if (!on_) return;
  ++frames_;
  const bool turns = orbit_.tick(dt);
  if (orbit_.pose == turn::kFlat && !orbit_.snapping() && !turning_) {
    last_ = 0.0;
    land();
    return;
  }
  const bool moves = readTime(dt);
  lay();
  // What was printed or edited meanwhile.
  if (playing_) {
    const double reach = kReach * ticksPerSecond(now_);
    printed(PrintPicture::Look::Near, std::max(0.0, now_ - reach), now_ + kColumn);
    readNow(dt);
  } else {
    printed(PrintPicture::Look::All);
    if (moves && pane_.lift_.on()) pane_.printsChanged();  // (VS.12: something else of it is in view)
  }
  if (pointer_) readPointer();
  if (turns || moves || playing_) changed();
  const bool more = turns || moves || playing_, seen = more && onScreen(*this);
  if (seen) requestFrame();
  else last_ = 0.0, missed_ = more;
}

// ---- painting --------------------------------------------------------------------------------------------------------------

void TurnView::paint(PaintContext& ctx) {
  if (!on_ || rect().empty()) return;
  if (std::exchange(missed_, false)) requestFrame();
  pane_.catchUp();
  const Rect all = rect().toRect(), plot = pane_.plotRect().toRect();
  DrawList& dl = ctx.dl;
  const bool there = prepare(ctx.res.images);
  dl.pushClip(intersect(rect(), ctx.clip).toRect());
  const float veil = std::clamp(away_ / kVeil, 0.0f, 1.0f);
  dl.addRectFilled(all, withAlpha(kGround, static_cast<uint8_t>(std::lround(255.0f * veil))));
  dl.addRectFilled(plot, kGround);
  const float facingAll = std::clamp((front_ - 0.5f) * 2.0f, 0.0f, 1.0f);
  const Theme* th = ctx.res.theme;
  // Seen from the front: the display's grid, behind everything.
  const float unit = kEqSize * ctx.scale.factor;
  const float left = view_(-1.0f, 0.0f, 1.0f).x, wide = (view_(1.0f, 0.0f, 1.0f).x - left) / unit;
  FacePainter p(dl, {{left, 0.0f}, unit});
  p.setText(ctx.res.text);
  const auto yOfDb = [&](double db) { return place(1000.0, db).y / unit; };
  if (facingAll > 0.0f && th != nullptr) {
    const uint32_t from = dl.vtxCurrentIdx();
    panel::paintFreqRules(p, *th, wide, view_(0.0f, turn::kHeight, 1.0f).y / unit, view_(0.0f, -turn::kHeight, 1.0f).y / unit,
                          [&](double hz) { return (view_(across_.at(rowOfHz(hz)), 0.0f, 1.0f).x - left) / unit; });
    if (stands_) panel::paintDbRules(p, *th, wide, kEqDb, yOfDb);
    dl.fadeSince(from, facingAll);
  }
  if (there) terrain_.draw(dl, all.x0, all.y0);
  if (away_ < kOver) {
    const uint32_t from = dl.vtxCurrentIdx();
    pane_.paintMarks(ctx);
    dl.fadeSince(from, 1.0f - away_ / kOver);
  }
  if (th != nullptr && there) {
    paintLabels(ctx, std::clamp((away_ - kVeil) / 0.5f, 0.0f, 1.0f));
    const float stands = wall_ ? std::clamp((facing() - 0.15f) / 0.25f, 0.0f, 1.0f) * away_ * dip_ : 0.0f;
    if (stands > 0.0f) paintEq(ctx, stands);
    if (facingAll > 0.0f && stands_) {
      const uint32_t from = dl.vtxCurrentIdx();
      panel::paintDbLabels(p, *th, wide, kEqDb, yOfDb);
      dl.fadeSince(from, facingAll);
    }
  }
  pane_.paintLift(ctx, rect());
  if (port_.prints().bytes() != 0) pane_.paintHint(ctx, rect());  // (nothing played at all: the floor alone)
  if (pointer_ && !pointed_.empty() && ctx.res.text != nullptr && ctx.res.uiFonts != nullptr)
    paintPointerBox(ctx, pointerBox(*ctx.res.text, *ctx.res.uiFonts, ctx.scale, pointed_, *pointer_, rect()), pointed_);
  dl.popClip();
}

// The names of the frequencies along the front edge of the floor, the bars' along the side that is seen.
void TurnView::paintLabels(PaintContext& ctx, float alpha) {
  TextSystem* ts = ctx.res.text;
  if (ts == nullptr || ctx.res.uiFonts == nullptr || alpha <= 0.0f) return;
  const FontId font = ctx.res.uiFonts->small;
  const auto size = static_cast<float>(ts->metrics(font).pixelSize), cap = std::round(0.727f * size), gap = std::round(static_cast<float>(ctx.scale.px(6.0f)));
  Rect taken[64];
  size_t n = 0;
  // Its cap height's middle at `at`; align 0 … 1: how much of it lies left of there.
  const auto say = [&](Vec2 at, float align, std::string_view s, float a, float room) {
    const float w = static_cast<float>(ts->measure(font, s));
    const Rect box{std::round(at.x - align * w), std::round(at.y - 0.5f * cap), std::round(at.x - align * w) + w, std::round(at.y + 0.5f * cap)};
    if (n == std::size(taken) || a <= 0.0f || box.x0 < static_cast<float>(rect().x) + 2.0f || box.x1 > static_cast<float>(rect().right()) - 2.0f || box.y1 > static_cast<float>(rect().bottom()) - 1.0f) return;
    for (size_t i = 0; i < n; ++i)
      if (box.x0 < taken[i].x1 + room && box.x1 > taken[i].x0 - room && box.y0 < taken[i].y1 + 0.4f * room && box.y1 > taken[i].y0 - 0.4f * room) return;
    taken[n++] = box;
    ts->draw(ctx.dl, font, {box.x0, box.y1}, s, rgba(198, 202, 212, static_cast<uint8_t>(std::lround(200.0f * std::min(a, 1.0f)))));
  };
  const float across = std::clamp(4.0f * std::fabs(view_.R[0]), 0.0f, 1.0f), along = std::clamp(4.0f * std::fabs(view_.R[2]) - 0.6f, 0.0f, 1.0f);
  char buf[kRulerLabelMaxChars];
  frequencies(hzOfRow(across_.row0), hzOfRow(across_.row1), [&](double hz, int rank) {
    if (rank > 4) return;
    const Vec2 at = view_(across_.at(rowOfHz(hz)), -turn::kHeight, 1.0f);
    say({at.x, at.y + gap + 0.5f * cap}, 0.5f, {buf, formatHz(hz, buf)}, alpha * across, (rank < 2 ? 1.0f : 1.8f) * size);
  });
  // (the side F = −1 is the near one while T points to the right)
  const float side = view_.R[2] >= 0.0f ? -1.0f : 1.0f;
  const TimeSigMap& sig = ctx_.doc()->timeline->sigMap;
  const double ticks = window_.t1 - window_.t0, a = std::max(0.0, window_.t0);
  const double bar = static_cast<double>(ticksPerBar(sig.signatureAt(static_cast<Ticks>(a))));
  int64_t bars = 1;
  while (ticks / (bar * static_cast<double>(bars)) > 12.0) bars *= 2;
  for (int64_t k = sig.ticksToBarBeat(static_cast<Ticks>(a)).bar / bars * bars;; k += bars) {
    const auto tick = static_cast<double>(sig.barToTicks(k));
    if (tick > window_.t1) break;
    if (tick < a) continue;
    const auto t = static_cast<float>(2.0 * (tick - window_.t0) / ticks - 1.0);
    const Vec2 at = view_(side, -turn::kHeight, t);
    const std::string_view name(buf, static_cast<size_t>(std::max(0, std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(k + 1)))));
    say({at.x + side * gap, at.y + 0.5f * gap}, side < 0.0f ? 1.0f : 0.0f, name, alpha * along * (0.35f + 0.65f * (0.5f + 0.5f * t)), 0.6f * size);
  }
}

void TurnView::paintEq(PaintContext& ctx, float alpha) {
  if (!stands_ || hz_.size() != kCurvePoints) return;
  const Theme& th = *ctx.res.theme;
  const float unit = kEqSize * ctx.scale.factor;
  FacePainter p(ctx.dl, {{0.0f, 0.0f}, unit});
  p.setText(ctx.res.text);
  const auto tNow = static_cast<float>(std::clamp(2.0 * (now_ - window_.t0) / (window_.t1 - window_.t0) - 1.0, -1.0, 1.0));
  const uint32_t from = ctx.dl.vtxCurrentIdx();
  // Its points in the front edge, and those of 0 dB under them.
  thread_local std::vector<float> F;  // lint-static-ok: UI thread scratch
  F.resize(kCurvePoints);
  for (uint32_t k = 0; k < kCurvePoints; ++k) F[k] = across_.at(curveRow_[k]);
  const auto put = [&](std::span<const float> db, uint32_t a, uint32_t b) {
    pts_.resize(b - a), base_.resize(b - a);
    for (uint32_t k = a; k < b; ++k) {
      const float h = std::clamp(db[k] / static_cast<float>(kEqDb), -1.0f / kEqReach, 1.0f / kEqReach) * kEqReach * turn::kHeight;
      const Vec2 at = view_(F[k], h, tNow), zero = view_(F[k], 0.0f, tNow);
      pts_[k - a] = {at.x / unit, at.y / unit}, base_[k - a] = {zero.x / unit, zero.y / unit};
    }
  };
  const Rgba m = th.device.response;
  // In between, two posts: they say that it stands in the front edge, and how high 0 dB is over the ground.
  if (eq_ && front_ < 1.0f)
    for (const float f : {-1.0f, 1.0f}) {
      const Vec2 foot = view_(f, -turn::kHeight, tNow), top = view_(f, 0.0f, tNow);
      p.line({foot.x / unit, foot.y / unit}, {top.x / unit, top.y / unit}, 0.8f, withAlpha(m, static_cast<uint8_t>(std::lround(80.0f * (1.0f - front_)))));
    }
  if (!eq_) {  // none yet: from the front, where 0 dB is and how one is made
    if (front_ <= 0.0f) return;
    total_.assign(kCurvePoints, 0.0f);
    put(total_, 0, kCurvePoints);
    p.series(base_, 0.9f, withAlpha(m, 110));
    if (ctx.res.text != nullptr && ctx.res.uiFonts != nullptr) {
      const Rect all = rect().toRect();  // (where a band's numbers are otherwise)
      ctx.res.text->draw(ctx.dl, ctx.res.uiFonts->small, {std::round(all.x0 + 12.0f * ctx.scale.factor), std::round(all.y0 + 16.0f * ctx.scale.factor)},
                         "Double-click for an EQ band", withAlpha(m, 200));
    }
    ctx.dl.fadeSince(from, alpha * front_);
    return;
  }
  // Dark under it: it stands clear of whatever the sources do there.
  put(total_, 0, kCurvePoints);
  p.series(base_, 0.8f, withAlpha(m, 70));
  fillBetween(p, pts_, base_, mulAlpha(kGround, 0.34f), mulAlpha(kGround, 0.10f), dev_, cols_, idx_);
  const doc::DeviceId selected = editable() ? edited_.lines->selected() : doc::DeviceId{};
  if (!totalFull_.empty()) {  // with every dynamic band at its Gain, faint; over it as it is now
    put(totalFull_, 0, kCurvePoints);
    p.series(pts_, 2.6f, mulAlpha(kGround, 0.35f));
    p.series(pts_, 1.0f, mulAlpha(m, 0.5f));
  }
  if (eq_->active && (eq_->bands.size() > 1 || !totalFull_.empty()))
    for (uint32_t i = 0; i < eq_->bands.size(); ++i) {
      uint32_t a = 0, b = 0;
      const bool sel = eq_->bands[i].id == selected;
      const Rgba c = panel::bandColour(i);
      if (eq_->bands[i].active && panel::bandSpan(bandFull_[i], a, b)) {  // (none of a band that does not answer to the sound)
        put(bandFull_[i], a, b);
        panel::paintBandLine(p, pts_, std::span<const float>(bandFull_[i]).subspan(a, b - a), mulAlpha(c, 0.55f), sel, dev_, cols_);
      }
      if (!eq_->bands[i].active || !panel::bandSpan(bandDb_[i], a, b)) continue;
      put(bandDb_[i], a, b);
      fillBetween(p, pts_, base_, mulAlpha(c, panel::bandFill(sel)), mulAlpha(c, panel::kBandFill0), dev_, cols_, idx_);
      panel::paintBandLine(p, pts_, std::span<const float>(bandDb_[i]).subspan(a, b - a), c, sel, dev_, cols_);
    }
  put(total_, 0, kCurvePoints);
  fillBetween(p, pts_, base_, mulAlpha(m, panel::kTotalFill), mulAlpha(m, panel::kTotalFill0), dev_, cols_, idx_);
  p.series(pts_, 4.4f, mulAlpha(kGround, 0.55f));
  panel::paintTotalLine(p, pts_, eq_->active ? m : th.device.bandOff);
  for (const Node& n : nodes_) {
    const Vec2 c{n.at.x / unit, n.at.y / unit};
    const Rgba col = n.off ? th.device.bandOff : n.colour;
    const bool sel = n.band == selected, hot = n.band == hover_ || n.band == dragged_;
    p.disc(c, 8.6f, mulAlpha(kGround, 0.5f));
    if (!n.off) panel::paintNodeGlow(p, c, col, sel || hot);
    panel::paintNode(p, th, c, col, n.number, n.off, sel, hot);
  }
  // The band that is held, pointed at or selected, in words, where the display has them.
  const doc::DeviceId about = dragged_.valid() ? dragged_ : hover_.valid() ? hover_ : selected;
  for (const Node& n : nodes_)
    if (n.band == about) {
      const doc::PaintBand& b = *band(about);
      const Rect all = rect().toRect();
      panel::paintBandText(p, th, {(all.x0 + ctx.scale.factor * 12.0f) / unit, (all.y0 + ctx.scale.factor * 12.0f) / unit},
                           {b.frequency.at(now_), b.gain.at(now_), n.gains, true, n.off, panel::fmt("%.2f", b.q.at(now_)), b.type, doc::bandTypeHasStages(b.type) ? b.stages : 1u,
                            b.dynamic ? panel::bandNow(static_cast<double>(bandNow_[n.number - 1])) : std::string()},
                           n.off ? th.device.bandOff : n.colour);
    }
  ctx.dl.fadeSince(from, alpha);
}

// ---- the pointer -----------------------------------------------------------------------------------------------------------

// Over the front edge: which frequency, who is loudest there now, how loud.
void TurnView::readPointer() {
  std::vector<PointerLine> lines;
  float F = 0.0f, H = 0.0f;
  if (pointer_ && !turning_ && !dragged_.valid() && !hover_.valid() && wall_ && facing() >= kFacing &&
      turn::onPlane(view_, *pointer_, static_cast<float>(2.0 * (now_ - window_.t0) / (window_.t1 - window_.t0) - 1.0), F, H) && std::fabs(F) <= 1.0f &&
      std::fabs(H) <= turn::kHeight) {
    const double row = across_.rowOf(F);
    const float hz = static_cast<float>(hzOfRow(row));
    const std::span<const PrintPicture::Source> sources = pane_.sources();
    const auto r = static_cast<size_t>(std::clamp(row, 0.0, static_cast<double>(kRows - 1)));
    std::pair<float, size_t> first{0.0f, 0}, second{0.0f, 0};
    for (size_t i = 0; i < sources.size() && (i + 1) * kRows <= heldEach_.size(); ++i) {
      const float h = heldEach_[i * kRows + r];
      if (h > first.first) second = std::exchange(first, {h, i});
      else if (h > second.first) second = {h, i};
    }
    const bool summed = picture_.summed();
    const auto dbOf = [&](float h) { return floorDbAt(hz) + h / perDb_[r] - kTiltDb * std::log2(hz / 1000.0f) - static_cast<float>(pane_.liftDb()); };  // (as loud as it is)
    const auto tell = [&](const std::pair<float, size_t>& x, Rgba ink) {
      PointerLine l;
      const PrintPicture::Source& src = sources[x.second];
      l.text = pane_.nameOf(src.number);
      l.swatch = packed(rgbOf(rampAt(src.colour, static_cast<float>(row) / static_cast<float>(kRows))));
      l.ink = ink;
      char buf[24];
      std::snprintf(buf, sizeof buf, "\xE2\x88\x92%.0f dB", static_cast<double>(std::fabs(dbOf(x.first))));
      if (!summed) l.value = buf;
      lines.push_back(std::move(l));
    };
    if (summed) {
      if (held_[r] <= 0.0f) first.first = second.first = 0.0f;
      else {
        char buf[24];
        std::snprintf(buf, sizeof buf, "\xE2\x88\x92%.0f dB", static_cast<double>(std::fabs(dbOf(held_[r]))));
        lines.push_back({"Sum", 0, rgba(255, 255, 255, 235), buf});
      }
      if (second.first < 0.1f) second.first = 0.0f;  // (a tenth of the colour)
    }
    const auto tellOther = [&] {
      if (held_[r] > 0.0f && other_[r] >= 0.1f) lines.push_back({kOtherName, packed(blended({}, {})), rgba(255, 255, 255, 235), {}});
    };
    const bool mostly = summed && other_[r] > first.first;
    if (mostly) tellOther();
    if (mostly && first.first < 0.1f) first.first = 0.0f;
    if (first.first > 0.0f) tell(first, rgba(255, 255, 255, 235));
    if (second.first > 0.0f && (summed || dbOf(first.first) - dbOf(second.first) <= PrintPane::kRunnerDb)) tell(second, rgba(255, 255, 255, 190));
    if (summed && !mostly) tellOther();
    char freq[24], note[24], text[64];
    stereo::hzText(hz, freq, sizeof freq);
    stereo::noteText(hz, note, sizeof note);
    std::snprintf(text, sizeof text, "%s   %s", freq, note);
    lines.push_back({text, 0, rgba(255, 255, 255, lines.empty() ? 210 : 165), {}});
  }
  if (lines != pointed_) pointed_ = std::move(lines), changed();
  else if (!pointed_.empty()) changed();
}

bool TurnView::onPointer(const PointerEvent& e) {
  UiTree* t = tree();
  if (!on_ || t == nullptr) return false;
  const float s = t->scale();
  const Node* n = e.type == PointerType::Up ? nullptr : nodeAt(e.pos);
  if (e.type != PointerType::Wheel) pointer_ = e.pos;
  switch (e.type) {
    case PointerType::Down: {
      if (dragged_.valid() || armed_) return true;  // (another button)
      wheelKey_ = 0;
      t->setFocus(&pane_);
      if (e.button == PointerButton::Right) {
        if (n != nullptr) {
          edited_.lines->select(n->band);
          openMenu(*n, e.pos);
        }
        return true;
      }
      if (e.button != PointerButton::Left) return false;
      if (n != nullptr) {
        const doc::PaintBand& b = *band(n->band);
        edited_.lines->select(b.id);
        if (e.clickCount >= 2) {
          doc::ops::PaintBandEdit zero;
          zero.band = b.id, zero.gainDb = 0.0;
          if (n->gains) (void)edited_.lines->edit(zero, "Reset Band Gain");
        } else {
          dragged_ = b.id, resting_ = true, dragPress_ = e.pos, dragFrom_ = n->at;
          dragQ_ = b.q.positionAt(now_);
        }
        pointed_.clear();
        changed();
        return true;
      }
      if (e.clickCount >= 2 && facing() >= kFacing && stands_ && editable() && addAt(e.pos)) return true;
      if (edited_.lines != nullptr && edited_.lines->selected().valid()) edited_.lines->select({}), changed();
      armed_ = true, press_ = e.pos;
      return true;
    }
    case PointerType::Move:
      if (dragged_.valid()) {
        dragNode(e);
        return true;
      }
      if (armed_ && !turning_ && std::max(std::fabs(e.pos.x - press_.x), std::fabs(e.pos.y - press_.y)) >= kSlop * s) {
        turning_ = true;
        const bool pan = (e.mods & mod::kShift) != 0, stops = orbit_.snapping();  // (on its way to a view it does not get there now)
        orbit_.begin(pan ? cam3d::Orbit::Drag::Pan : cam3d::Orbit::Drag::Orbit, press_);
        if (!pan || stops) setModeNow(TurnMode::Turned);
      }
      if (turning_) {
        const cam3d::Pose was = orbit_.pose;
        orbit_.move(e.pos, static_cast<float>(rect().w), static_cast<float>(rect().h));
        if (!(was == orbit_.pose)) wake(), changed();
        return true;
      }
      if (const doc::DeviceId id = n != nullptr ? n->band : doc::DeviceId{}; std::exchange(hover_, id) != id) wheelKey_ = 0, changed();
      readPointer();
      return true;
    case PointerType::Up: {
      if (e.button != PointerButton::Left) return true;
      if (dragged_.valid()) {
        dragged_ = {};
        edited_.lines->end(true);
        changed();
        return true;
      }
      armed_ = false;
      if (std::exchange(turning_, false)) {
        const bool panned = orbit_.pose.panX != 0.0f || orbit_.pose.panY != 0.0f;
        orbit_.end();
        orbit_.stopSnap();
        const cam3d::Pose& at = orbit_.pose;
        // Near one of its two ends it goes there.
        if (at.yaw > 74.0f && at.pitch > 76.0f && !panned) setMode(TurnMode::Flat);
        else if (std::fabs(at.yaw) < 9.0f && at.pitch < 9.0f && !panned) setMode(TurnMode::Front);
        wake();
      }
      return true;
    }
    case PointerType::Wheel: {
      if (n != nullptr && wheelNode(e)) return true;
      const auto notches = static_cast<double>(e.wheel.y);
      const bool ctrl = (e.mods & mod::kCtrl) != 0, alt = (e.mods & mod::kAlt) != 0, shift = (e.mods & mod::kShift) != 0;
      float F = 0.0f, H = 0.0f;
      if (ctrl && alt) {
        const bool over = turn::onPlane(view_, e.pos, 1.0f, F, H) && std::fabs(F) <= 1.0f;
        pane_.zoomRowsAt(pane_.yOfRow(over ? across_.rowOf(F) : 0.5 * (pane_.row0() + pane_.row1())), std::pow(1.15, notches));
      } else if (ctrl) {
        const Rect plot = pane_.plotRect().toRect();
        pane_.zoomAt(std::clamp(pane_.xOfTick(now_), plot.x0, plot.x1), std::pow(1.25, notches));
      } else if (alt) {
        const bool stops = orbit_.snapping();
        orbit_.wheel(e.wheel.y);
        if (stops) setModeNow(TurnMode::Turned);
        wake(), changed();
      } else if (shift || e.wheel.x != 0.0f) {
        if (!playing_) {
          const double step = 48.0 * static_cast<double>(s) / pane_.devicePxPerTick() * static_cast<double>(e.wheel.x != 0.0f ? e.wheel.x : -e.wheel.y);
          Ticks to = pane_.snapped(now_ + step, mod::kNone);
          const auto was = static_cast<Ticks>(now_);
          if (to == was) to = pane_.snapped(now_ + std::copysign(std::max(std::fabs(step), 0.75 * static_cast<double>(kPpq)), step), mod::kNone);
          if (to != was) ctx_.placeStart(to);
        }
      } else {
        pane_.scrollRowsByPx(notches * 48.0 * static_cast<double>(s));
      }
      return true;
    }
    default: return false;
  }
}

bool TurnView::pull(const PointerEvent& e) {
  UiTree* t = tree();
  if (t == nullptr) return false;
  if (e.type == PointerType::Down && e.button == PointerButton::Left && !pulled_ && !on_ && (e.mods & mod::kAlt) != 0 && (e.mods & (mod::kCtrl | mod::kShift)) == 0) {
    pulled_ = true, press_ = e.pos;
    return true;
  }
  if (!pulled_) return false;
  if (e.type == PointerType::Move) {
    if (!turning_ && std::max(std::fabs(e.pos.x - press_.x), std::fabs(e.pos.y - press_.y)) >= kSlop * t->scale()) {
      turning_ = true;
      leave();
      orbit_.begin(cam3d::Orbit::Drag::Orbit, press_);
      setModeNow(TurnMode::Turned);
    }
    if (turning_) {
      orbit_.move(e.pos, static_cast<float>(rect().w), static_cast<float>(rect().h));
      wake(), changed();
    }
  } else if (e.type == PointerType::Up && e.button == PointerButton::Left) {
    pulled_ = false;
    if (std::exchange(turning_, false)) {
      orbit_.end(), orbit_.stopSnap();
      if (orbit_.pose.yaw > 74.0f && orbit_.pose.pitch > 76.0f) setMode(TurnMode::Flat);
      else if (std::fabs(orbit_.pose.yaw) < 9.0f && orbit_.pose.pitch < 9.0f) setMode(TurnMode::Front);
      wake();
    } else {
      ctx_.placeStart(pane_.snapped(pane_.tickAtX(press_.x), e.mods));  // (a click: the marker, as without Alt)
    }
  }
  return true;
}

bool TurnView::panBegin(Vec2 pos) {
  if (!on_) return false;
  pointed_.clear();
  const bool stops = orbit_.snapping();
  orbit_.begin(cam3d::Orbit::Drag::Pan, pos);
  if (stops) setModeNow(TurnMode::Turned);
  panFrom_ = pos;
  return true;
}
void TurnView::panBy(Vec2 d) {
  panFrom_.x += d.x, panFrom_.y += d.y;
  orbit_.move(panFrom_, static_cast<float>(rect().w), static_cast<float>(rect().h));
  wake(), changed();
}

void TurnView::onHoverChanged(bool hovered) {
  if (hovered || dragged_.valid() || turning_) return;
  pointer_.reset(), pointed_.clear();
  hover_ = {}, wheelKey_ = 0;
  changed();
}

void TurnView::onCaptureLost() { (void)cancel(); }

bool TurnView::cancel() {
  const bool any = dragged_.valid() || turning_;
  if (std::exchange(dragged_, {}).valid() && edited_.lines != nullptr) edited_.lines->end(false);
  armed_ = pulled_ = false;
  if (std::exchange(turning_, false)) orbit_.end(), orbit_.stopSnap();
  if (any) changed();
  return any;
}

bool TurnView::key(const KeyEvent& e) {
  if (!on_ || !e.down || edited_.lines == nullptr || (e.mods & mod::kChordMask) != mod::kNone || (e.key != key::kDelete && e.key != key::kBackspace)) return false;
  const doc::DeviceId id = edited_.lines->selected();
  if (dragged_.valid() || band(id) == nullptr) return false;
  (void)edited_.lines->remove(id);
  changed();
  return true;
}

Cursor TurnView::cursorAt(Vec2 p) const { return turning_ ? Cursor::Move : nodeAt(p) != nullptr || dragged_.valid() ? Cursor::Pointer : Cursor::Arrow; }

// ---- the bands ------------------------------------------------------------------------------------------------------------

void TurnView::dragNode(const PointerEvent& e) {
  const doc::PaintBand* b = band(dragged_);
  if (b == nullptr) return;
  const float s = tree()->scale(), unit = kEqSize * s;
  if (resting_ && std::max(std::fabs(e.pos.x - dragPress_.x), std::fabs(e.pos.y - dragPress_.y)) < kSlop * s) return;
  resting_ = false;  // (and all of the way counts, as with an EQ line)
  const Vec2 from{dragFrom_.x / unit, dragFrom_.y / unit};
  const Vec2 to = panel::draggedTo(from, dragPress_, e.pos, e.mods, unit);
  float F = 0.0f, H = 0.0f;
  if (!turn::onPlane(view_, {to.x * unit, to.y * unit}, static_cast<float>(2.0 * (now_ - window_.t0) / (window_.t1 - window_.t0) - 1.0), F, H)) return;
  doc::ops::PaintBandEdit m;
  m.band = b->id;
  m.hz = std::clamp(hzOfRow(across_.rowOf(std::clamp(F, -1.0f, 1.0f))), static_cast<double>(dsp::SourceColumn::kFMin), panel::kTopHz);
  if (doc::bandTypeHasGain(b->type)) {
    m.gainDb = std::clamp(static_cast<double>(H / (kEqReach * turn::kHeight)) * kEqDb, -kEqDb, kEqDb);
  } else {
    const double fine = (e.mods & mod::kShift) != 0 ? 0.1 : 1.0;
    m.q = dsp::evalCurveUnits(b->q.curve, std::clamp(dragQ_ - static_cast<double>(e.pos.y - dragPress_.y) * fine / (200.0 * static_cast<double>(std::max(s, 0.5f))), 0.0, 1.0));
  }
  if (edited_.lines->begin("Move Band") && edited_.lines->edit(m, "Move Band")) wake(), changed();
}

bool TurnView::wheelNode(const PointerEvent& e) {
  const Node* n = nodeAt(e.pos);
  if (n == nullptr || dragged_.valid() || e.wheel.y == 0.0f || (e.mods & mod::kCtrl) != 0) return false;
  const doc::PaintBand& b = *band(n->band);
  if ((e.mods & mod::kAlt) != 0) {
    const auto s = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(b.stages) + (e.wheel.y > 0.0f ? 1 : -1), 1, 64));
    if (doc::bandTypeHasStages(b.type) && s != b.stages) run(doc::ops::setBandStages(*ctx_.doc(), b.id, s), "Band Stages");
    return true;
  }
  if (wheelKey_ == 0 || wheeled_ != b.id) {  // (a run of notches is one step; never read back, so what the knob rounds does not add up)
    wheelKey_ = uint64_t{0x5452} << 32 | ctx_.store().ids().device().value;
    wheeled_ = b.id;
    wheelQ_ = b.q.positionAt(now_);
  }
  wheelQ_ = std::clamp(wheelQ_ + ((e.mods & mod::kShift) != 0 ? 0.004 : 0.02) * static_cast<double>(e.wheel.y), 0.0, 1.0);
  doc::ops::PaintBandEdit q;
  q.band = b.id, q.q = dsp::evalCurveUnits(b.q.curve, wheelQ_);
  const doc::DeviceId id = b.id;
  if (edited_.lines->edit(q, "Band Q", wheelKey_)) edited_.lines->select(id), wake(), changed();
  return true;
}

bool TurnView::addAt(Vec2 at) {
  float F = 0.0f, H = 0.0f;
  if (!turn::onPlane(view_, at, static_cast<float>(2.0 * (now_ - window_.t0) / (window_.t1 - window_.t0) - 1.0), F, H) || std::fabs(F) > 1.0f || std::fabs(H) > turn::kHeight) return false;
  doc::ops::PaintBandEdit add;
  add.hz = std::clamp(hzOfRow(across_.rowOf(std::clamp(F, -1.0f, 1.0f))), static_cast<double>(dsp::SourceColumn::kFMin), panel::kTopHz);
  add.gainDb = std::clamp(static_cast<double>(H / (kEqReach * turn::kHeight)) * kEqDb, -kEqDb, kEqDb);
  if (edited_.lines->edit(add, "Add Band")) pointed_.clear(), wake(), changed();
  return true;
}

void TurnView::run(const doc::ops::EditResult& r, const char* label) {
  const Status st = r.ok() ? ctx_.store().dispatch(r->command) : Status(r.error());
  if (!st.ok()) ctx_.setStatus(std::string(label) + ": " + st.error().message);
}

void TurnView::openMenu(const Node& n, Vec2 at) {
  const doc::PaintBand& b = *band(n.band);
  const doc::Device* d = doc::findDevice(*ctx_.doc(), b.id).device;
  const doc::DeviceValue* solo = d != nullptr ? d->setting(doc::kBandSoloSetting) : nullptr;
  // (The menu goes with the window it was opened from, which owns this.)
  const auto choose = [this](auto op) {
    return [this, op] { run(op(*ctx_.doc(), ctx_.store().ids()), "EQ Band"); };
  };
  (void)openContextMenu(*this, at,
                        panel::bandMenu({b.id, true, doc::bandTypeHasStages(b.type), !b.active, solo != nullptr && solo->value >= 0.5, true, b.type, b.stages, doc::bandTypeHasGain(b.type), b.dynamic}, choose,
                                        [this, id = b.id] {
                                          if (editable()) (void)edited_.lines->remove(id);
                                        }));
}

}  // namespace pq::views::visualizer
