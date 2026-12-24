#include "stereo_pane.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>

#include "../common/paint.h"
#include "../meta/stereo_response.h"
#include "freq_axis.h"
#include "highlight.h"
#include "pq/core/fast_math.h"
#include "pq/views/mixer/mixer.h"

namespace pq::views::visualizer {

using namespace pq::ui;
using dsp::PrintStore;
using dsp::SourceColumn;

namespace {

constexpr float kUnit = 2.0f;          // logical px to a unit of the module's face
constexpr float kSilentDb = -140.0f;
constexpr float kStill = 1.0f / 512.0f;  // less than this is not seen to move
constexpr double kJumpSeconds = 0.05;  // the time constant towards another place's print
constexpr float kDimmed = 0.30f;       // opacity while another source's name is pointed at
constexpr float kShine = 0.8f;         // of full contrast: the loudest one's ridge goes so much of the way to white

struct Tables {
  // Tilted as the spectrogram under it: a level's distance from the ceiling, stretched where its floor is higher. (With another
  // range the floor of the lows is higher by the same part of it.)
  alignas(32) std::array<float, (StereoPane::kPoints + 7) & ~7u> slope{}, stretch{}, tilt{};
  float spread = std::pow(10.0f, -0.1f * StereoPane::kSpreadDb);  // of a point's power in its neighbour
  std::array<float, StereoPane::kPlaceReach + 1> place{};         // what a point so far away counts for the place
  Tables() {
    for (uint32_t d = 0; d < place.size(); ++d) place[d] = std::pow(10.0f, -0.1f * StereoPane::kPlaceDb * static_cast<float>(d));
    for (uint32_t i = 0; i < tilt.size(); ++i) {
      const float hz = dsp::sourceRowHz(static_cast<float>(2 * i)), k = (kCeilDb - kFloorDb) / (kCeilDb - floorDbAt(hz));
      slope[i] = 3.01029996f * k;
      stretch[i] = k;
      tilt[i] = kTiltDb * std::log2(hz / 1000.0f);
    }
  }
};
const Tables& tables() {
  static const Tables t;
  return t;
}

}  // namespace

StereoPane::StereoPane(ViewContext& ctx, VisualizerPort& port) : Control("stereo"), ctx_(ctx), port_(port), weights_(port) {
  setLayout(LayoutKind::Custom);  // (arrange())
  setInfo("Stereo Image",
          "Where every track sits between left and right, from the lows at the bottom to the highs at the top, each in its own colour. The "
          "louder, the brighter; a wide sound is a wide band. While the song plays it shows what the tracks send out just then. Otherwise it is "
          "the sound at the start marker, with every EQ as it is now, the same as in the spectrogram. Point at it for the frequency, the "
          "note, the pan and the track. Paint over a sound to read which tracks are in it: Shift adds, Alt + drag changes the brush's size. "
          "Right-click for how quickly it follows the sound and how bright it is.");
  button_ = &add<Button>("response", "Response");
  button_->setFocusable(false);
  button_->setInfo("Response", "Opens the settings of the stereo image: how quickly tracks light up, fade and move, which levels show, and with how much "
                               "contrast. A right click on the image opens them too.");
  button_->onClick = [this] {
    if (onAdjust) onAdjust(true);
  };
  setLevels();
  viewSub_ = ctx.observe([this](uint32_t bits) {
    if ((bits & view_change::kTransport) != 0) refreshTransport();
  });
}

// ---- how it follows the sound ------------------------------------------------------------------------------------------------

void StereoPane::setLevels() noexcept {
  const Tables& t = tables();
  floor_ = response_.floorDb, ceil_ = stereo::ceilingOver(response_.floorDb, response_.ceilDb);
  for (uint32_t i = 0; i < kPad; ++i) {
    tilt_[i] = ceil_ + t.stretch[i] * (t.tilt[i] - ceil_);
    least_[i] = std::exp2((floor_ - tilt_[i]) / t.slope[i]);
  }
}

void StereoPane::setResponse(const VisualizerResponse& r) {
  if (r == response_) return;
  const bool range = r.floorDb != response_.floorDb || r.ceilDb != response_.ceilDb, seen = range || r.contrast != response_.contrast;
  response_ = r;
  if (!seen) return;  // (the next step goes by the new times)
  // What is drawn takes the new levels now, not at the pace of the release.
  const Curve before = tilt_;
  setLevels();
  for (Voice& v : voices_) {
    for (uint32_t i = 0; i < kPad; ++i) v.db[i] += tilt_[i] - before[i], v.dbTo[i] += tilt_[i] - before[i];
    relevel(v);
  }
  markDirty();
  if (range && !playing_) readTime_.reset(), printsChanged();  // (what was too quiet to be seen has not taken its place yet)
}

namespace {
// x^g / (x^g + (1 − x)^g).
inline __m256 curve8(__m256 x, __m256 g) noexcept {
  const __m256 one = _mm256_set1_ps(1.0f), tiny = _mm256_set1_ps(1e-6f);
  const __m256 odds = _mm256_sub_ps(fastLog2(_mm256_max_ps(_mm256_sub_ps(one, x), tiny)), fastLog2(_mm256_max_ps(x, tiny)));
  const __m256 y = _mm256_div_ps(one, _mm256_add_ps(one, fastExp2(_mm256_mul_ps(g, odds))));
  // (the ends exactly)
  return _mm256_blendv_ps(_mm256_and_ps(y, _mm256_cmp_ps(x, _mm256_setzero_ps(), _CMP_GT_OQ)), one, _mm256_cmp_ps(x, one, _CMP_GE_OQ));
}
float steepness(float contrast) noexcept { return std::exp2(0.02f * std::clamp(contrast, 0.0f, 100.0f)); }  // 1 … 4
}  // namespace

float StereoPane::curve(float x, float contrast) noexcept {
  return _mm256_cvtss_f32(curve8(_mm256_set1_ps(std::clamp(x, 0.0f, 1.0f)), _mm256_set1_ps(steepness(contrast))));
}

int32_t StereoPane::axisW() const noexcept { return UiScale(tree() != nullptr ? tree()->scale() : 1.0f).px(kFreqAxisW); }

float StereoPane::unit() const noexcept { return kUnit * (tree() != nullptr ? tree()->scale() : 1.0f); }

StereoImagePlot StereoPane::plot() const noexcept {
  Rect r = rect().toRect();
  r.x0 = std::min(r.x1, r.x0 + static_cast<float>(axisW()));
  const float u = unit();
  StereoImagePlot m;
  m.axis = dsp::FreqAxis(dsp::FreqScale::Log, SourceColumn::kFMin, SourceColumn::kFMax);
  m.plot = {r.x0 + 4.0f * u, r.y0 + 3.0f * u, std::max(r.x0 + 4.0f * u + 1.0f, r.x1 - 4.0f * u), std::max(r.y0 + 3.0f * u + 1.0f, r.y1 - 9.0f * u)};
  return m;
}

// ---- the sources -----------------------------------------------------------------------------------------------------------

void StereoPane::makeColours(Voice& v) const {
  constexpr uint32_t kKnot = 8;
  static_assert((kPoints - 1) % kKnot == 0);
  for (const bool faded : {false, true}) {
    if (v.outdated ? !faded : faded && v.lost == 0) continue;
    auto at = [&](uint32_t i) { return rgbOf(shade(rampAt(v.source.colour, static_cast<float>(i) / static_cast<float>(kPoints - 1)), faded, v.source.dimmed)); };
    Rgbf a = at(0);
    for (uint32_t k = 0; k + 1 < kPoints; k += kKnot) {
      const Rgbf b = at(k + kKnot);
      for (uint32_t i = 0; i <= kKnot; ++i) {
        if (faded && !v.fadedAt(k + i)) continue;
        const stereo::Col c = stereo::mixC({a.r, a.g, a.b}, {b.r, b.g, b.b}, static_cast<float>(i) / kKnot);
        const stereo::Col light = stereo::mixC(c, stereo::lineTint(c), 0.6f);
        v.colour[k + i] = stereo::rgbF(c.r, c.g, c.b);
        v.ridge[k + i] = stereo::rgbF(light.r, light.g, light.b);
      }
      a = b;
    }
  }
}

void StereoPane::setSources(std::span<const PrintPicture::Source> sources, RowGainPtr all, const PrintPicture::Chain& chain) {
  sources = sources.first(std::min<size_t>(sources.size(), stereo::RibbonStack::kMax));
  (void)weights_.setSources(sources);
  if (weights_.setAll(std::move(all), chain)) readTime_.reset(), printsChanged();
  if (std::equal(sources.begin(), sources.end(), voices_.begin(), voices_.end(), [](const PrintPicture::Source& s, const Voice& v) { return s == v.source; })) return;
  bool look = false;  // the prints are to be read again
  if (sources.size() != voices_.size() || !std::equal(sources.begin(), sources.end(), voices_.begin(), [](const PrintPicture::Source& s, const Voice& v) { return s.number == v.source.number; })) {
    // Who stays goes on from where it is.
    std::vector<Voice> next(sources.size());
    for (size_t i = 0; i < sources.size(); ++i) {
      const auto it = std::find_if(voices_.begin(), voices_.end(), [&](const Voice& v) { return v.source.number == sources[i].number; });
      if (it != voices_.end()) {
        next[i] = *it;
      } else {
        silence(next[i]);
        next[i].db.fill(kSilentDb);
        next[i].source.number = sources[i].number;
        next[i].source.colour = {-1.0f, 0.0f, 0.0f};  // (none yet)
      }
    }
    voices_ = std::move(next);
    readTime_.reset();
    look = true;
    markDirty();
  }
  for (size_t i = 0; i < sources.size(); ++i) {
    Voice& v = voices_[i];
    const bool colours = v.source.colour != sources[i].colour || v.source.dimmed != sources[i].dimmed;
    if (v.source.now != sources[i].now || v.source.then != sources[i].then) v.read = false;
    if (!(v.source.over == sources[i].over)) v.read = false, v.column = std::numeric_limits<double>::quiet_NaN();  // (what sounds now, too)
    look = look || !v.read || v.source.revision != sources[i].revision || v.source.still != sources[i].still;
    v.source = sources[i];
    if (colours) makeColours(v), markDirty();
  }
  if (look) printsChanged();
}

void StereoPane::silence(Voice& v) const noexcept {
  v.sounds = false;
  v.column = std::numeric_limits<double>::quiet_NaN();
  v.dbTo.fill(kSilentDb);
  if (!response_.hold) v.posTo.fill(0.0f), v.widthTo.fill(0.0f);  // (as a silent row of a column: aim())
  v.power.fill(0.0f), v.heard.fill(0.0f);
  v.past = {};  // (its place is held while it fades; what comes next decides for itself)
}

// 384 rows → the points: their power, fading into their neighbours, for the level; for the place the pan and the width of the
// points around, each by its power, but by no more than there is at the point itself.
void StereoPane::aim(Voice& v, const float* power, const float* side, const float* width, const float* heard) {
  static constexpr uint32_t kR = 8;  // (points of nothing on each side: kPlaceReach, to a vector)
  static_assert(kPlaceReach <= kR);
  const Tables& t = tables();
  alignas(32) float own[kR + kPad + kR] = {}, pan[kR + kPad + kR] = {}, wide[kR + kPad + kR] = {}, level[kPad] = {};
  for (uint32_t i = 0; i < kPoints; ++i) {
    float p = 0.0f, s = 0.0f, w = 0.0f;
    for (uint32_t r = i > 0 ? 2 * i - 1 : 0; r < std::min(2 * i + 1, kRows); ++r)
      p += power[r], s += side[r], w += power[r] * std::min(width[r / SourceColumn::kWidthRows], 1.0f);
    own[kR + i] = p, pan[kR + i] = s, wide[kR + i] = w;
  }
  const __m256 tiny = _mm256_set1_ps(1e-14f);
  for (uint32_t i = kR; i < kR + kPad; i += 8) {
    const __m256 per = _mm256_div_ps(_mm256_set1_ps(1.0f), _mm256_max_ps(_mm256_load_ps(own + i), tiny));
    _mm256_store_ps(pan + i, _mm256_mul_ps(_mm256_load_ps(pan + i), per));
    _mm256_store_ps(wide + i, _mm256_mul_ps(_mm256_load_ps(wide + i), per));
  }
  float tail = 0.0f;
  for (uint32_t i = 0; i < kPoints; ++i) level[i] = tail = tail * t.spread + own[kR + i];  // upwards
  tail = 0.0f;
  for (uint32_t i = kPoints; i-- > 0;) level[i] += tail * t.spread, tail = tail * t.spread + own[kR + i];  // and downwards
  for (uint32_t i = 0; i < kPad; i += 8) {
    const __m256 here = _mm256_load_ps(level + i);
    __m256 p = _mm256_setzero_ps(), s = p, w = p;
    auto add = [&](uint32_t at, __m256 k) noexcept {
      const __m256 part = _mm256_mul_ps(k, _mm256_min_ps(_mm256_loadu_ps(own + at), here));
      p = _mm256_add_ps(p, part);
      s = _mm256_fmadd_ps(part, _mm256_loadu_ps(pan + at), s);
      w = _mm256_fmadd_ps(part, _mm256_loadu_ps(wide + at), w);
    };
    add(kR + i, _mm256_set1_ps(1.0f));
    for (uint32_t d = 1; d <= kPlaceReach; ++d) {
      const __m256 k = _mm256_set1_ps(t.place[d]);
      add(kR + i - d, k), add(kR + i + d, k);
    }
    const __m256 per = _mm256_div_ps(_mm256_set1_ps(1.0f), _mm256_max_ps(p, tiny));
    _mm256_store_ps(v.dbTo.data() + i, _mm256_fmadd_ps(fastLog2(_mm256_max_ps(here, tiny)), _mm256_load_ps(t.slope.data() + i), _mm256_load_ps(tilt_.data() + i)));
    _mm256_store_ps(v.posTo.data() + i, _mm256_mul_ps(s, per));
    _mm256_store_ps(v.widthTo.data() + i, _mm256_mul_ps(w, per));
    _mm256_store_ps(v.power.data() + i, p);
  }
  if (heard != nullptr)
    for (uint32_t i = 0; i < kPad; ++i) {
      const float h = heard[std::min(2 * i / SourceColumn::kWidthRows, SourceColumn::kWidthCells - 1)];
      v.heard[i] = h > least_[i] ? h : 0.0f;
    }
  v.sounds = true;
}

void StereoPane::relevel(Voice& v) const noexcept {
  const __m256 floor = _mm256_set1_ps(floor_), per = _mm256_set1_ps(1.0f / (ceil_ - floor_)), steep = _mm256_set1_ps(steepness(response_.contrast));
  __m256 loudest = _mm256_setzero_ps();
  for (uint32_t i = 0; i < kPad; i += 8) {
    const __m256 x = _mm256_mul_ps(_mm256_sub_ps(_mm256_load_ps(v.db.data() + i), floor), per);
    const __m256 level = curve8(_mm256_min_ps(_mm256_max_ps(x, _mm256_setzero_ps()), _mm256_set1_ps(1.0f)), steep);
    _mm256_store_ps(v.level.data() + i, level);
    loudest = _mm256_max_ps(loudest, level);
  }
  v.drawn = _mm256_movemask_ps(_mm256_cmp_ps(loudest, _mm256_setzero_ps(), _CMP_GT_OQ)) != 0;
  if (!v.drawn && !v.sounds) v.db.fill(kSilentDb);
}

void StereoPane::follow(Voice& v, const dsp::StereoEase& ease) const noexcept {
  if (!v.sounds && !v.drawn) return;
  ease.step({v.db.data(), v.pos.data(), v.width.data()},
            {v.past.heard.data(), v.past.meanPos.data(), v.past.meanWidth.data(), v.past.weightPos.data(), v.past.weightWidth.data()},
            {v.dbTo.data(), v.posTo.data(), v.widthTo.data(), v.power.data(), v.heard.data()}, kPad);
  relevel(v);
}

float StereoPane::glide(Voice& v, float part) const noexcept {
  if (!v.sounds && !v.drawn) return 0.0f;
  const Curve pos = v.pos, width = v.width, level = v.level;
  for (uint32_t i = 0; i < kPad; ++i) {
    v.db[i] += (v.dbTo[i] - v.db[i]) * part;
    if (v.dbTo[i] <= floor_) continue;  // (it fades out where it is)
    const float way = level[i] > 0.0f ? part : 1.0f;  // (what cannot be seen is there at once)
    v.pos[i] += (v.posTo[i] - v.pos[i]) * way, v.width[i] += (v.widthTo[i] - v.width[i]) * way;
  }
  relevel(v);
  float most = 0.0f;
  for (uint32_t i = 0; i < kPoints; ++i)
    most = std::max(most, std::fabs(v.level[i] - level[i]) + v.level[i] * (std::fabs(v.pos[i] - pos[i]) + std::fabs(v.width[i] - width[i])));
  return most;
}

// ---- playing and standing still ----------------------------------------------------------------------------------------------

double StereoPane::elapsed() noexcept {
  const double now = tree() != nullptr ? tree()->now() : 0.0, dt = now - last_;
  last_ = now;
  return std::clamp(dt, 1e-3, 0.1);
}

void StereoPane::refreshTransport() {
  const bool playing = ctx_.transport().playhead().playing;
  const Ticks marker = ctx_.startMarker();
  if (playing) {
    marker_ = marker;
    if (std::exchange(playing_, true)) return;
    pending_ = false;
    readTime_.reset();
    played_.clear();
    if (empty_ != Empty::No) empty_ = Empty::No, markDirty();
    for (Voice& v : voices_) {
      silence(v);
      if (const bool lost = std::exchange(v.lost, 0) != 0; std::exchange(v.outdated, false) || lost) makeColours(v), markDirty();
    }
    (void)elapsed();
    if (timer_ != 0) cancelTimer(timer_);
    timer_ = requestReadoutTimer();
    if (onPlaying) onPlaying();
    return;
  }
  if (!playing_ && marker == marker_) return;
  const bool was = std::exchange(playing_, false);
  const Columns before = shownTime();
  marker_ = marker;
  if (was || before != shownTime()) {
    if (timer_ != 0) cancelTimer(timer_);
    timer_ = 0;
    printsChanged();
  }
  if (was && onPlaying) onPlaying();
}

StereoPane::Columns StereoPane::shownTime() const noexcept {
  if (range_) return *range_;
  const int64_t c = std::max<Ticks>(marker_, 0) / PrintStore::kColumnTicks;
  return {c, c + kMarkerColumns};
}

void StereoPane::setRange(std::optional<Columns> range) {
  if (range == range_) return;
  range_ = range;
  printsChanged();
}

void StereoPane::printsChanged() {
  if (playing_) return;
  pending_ = true;
  if (onScreen(*this)) requestFrame();  // (else when it is again: arrange)
}

void StereoPane::onFrame(double) {
  if (!pending_ || playing_ || !onScreen(*this)) return;
  readPrint();
}

void StereoPane::arrange(LayoutPass& pass) {
  const StereoImagePlot pm = plot();  // the button: under the picture, before "RIGHT"
  const int32_t w = pass.px(64.0f), h = pass.px(15.0f), right = static_cast<int32_t>(pm.plot.x1) - pass.px(48.0f);
  pass.place(*button_, {right - w, rect().bottom() - pass.px(1.5f) - h, w, h});
  if (marker_ < 0) refreshTransport();
  if (onMapped) onMapped();
  catchUp();
}

void StereoPane::catchUp() {
  if (pending_ && !playing_) requestFrame();
  if (playing_ && (away_ || timer_ == 0)) {
    if (timer_ != 0) cancelTimer(timer_);
    timer_ = requestReadoutTimer();
  }
}

void StereoPane::onTimer(uint32_t id) {
  if (id != timer_) return;
  timer_ = 0;
  const bool away = !onScreen(*this);
  if (!playing_) {
    if (away) pending_ = true, readTime_.reset();  // (it was still on its way)
    else settle();
    return;
  }
  if (away != std::exchange(away_, away) && onAway) onAway();
  // (Read also while away: it is where the port hears that something plays, and prints it.)
  if (!ctx_.transport().playhead().playing) {
    refreshTransport();
    return;
  }
  if (away) {
    if (visible()) timer_ = requestTimer(kAway);  // (its switch is off: the spectrogram is there, and arrange() comes back)
    return;
  }
  listen();
  timer_ = requestReadoutTimer();
}

void StereoPane::listen() {
  if (highlight_ != nullptr && tree() != nullptr) {
    const PlayheadSnapshot at = ctx_.transport().shownPlayhead();
    const doc::Project& p = *ctx_.doc();
    PlayedLately::Loop loop;
    if (p.loop.enabled) loop = {static_cast<double>(p.loop.start), static_cast<double>(p.loop.end)};
    if (at.countingIn) played_.clear();
    else played_.push(tree()->now(), static_cast<double>(at.tick), p.timeline->tempoMap.bpmAt(at.tick) / 60.0 * static_cast<double>(kPpq), loop, port_.prints().stamp());
  }
  dsp::CrossSpectrumConfig c;
  c.attackMs = response_.attackMs, c.releaseMs = response_.releaseMs, c.coherenceMs = response_.widthMs;
  c.holdPos = response_.hold, c.floorDb = floor_;
  const dsp::StereoEase ease(c, static_cast<float>(elapsed()));
  const auto silenced = [&](const Voice& v) { return std::find(silenced_.begin(), silenced_.end(), v.source.number) != silenced_.end(); };
  if (!silenced_.empty()) {
    const int64_t end = std::max<Ticks>(ctx_.transport().shownPlayhead().tick, 0) / PrintStore::kColumnTicks + 1;
    const PrintStore::View view = port_.prints().view(false);
    Mean m;
    for (Voice& v : voices_) {
      if (!silenced(v)) continue;
      sumPrint(view, v.source.number, {end - int64_t{kSilencedColumns}, end}, 0, 0, m);
      if (m.cells) aimAt(v, m, m.columns, true, v.source.over), v.column = std::numeric_limits<double>::quiet_NaN();
      else if (v.sounds) silence(v);
    }
  }
  bool seen = false;
  for (Voice& v : voices_) {
    const bool printed = !silenced_.empty() && silenced(v);
    const SourceColumn* n = printed ? nullptr : port_.newest(v.source.number);
    if (printed) {
      // (above)
    } else if (n == nullptr || n->silent) {
      if (v.sounds) silence(v);
    } else if (n->centre != v.column) {
      if (const doc::SideGains& over = v.source.over; over.one()) {
        aim(v, n->power.data(), n->side.data(), n->width.data(), n->heard.data());
      } else {  // VS.34: behind the mixers of its groups
        const float flat = over.flat(), lean = over.lean();
        std::array<float, kRows> power, side;
        std::array<float, SourceColumn::kWidthCells> around;
        for (uint32_t r = 0; r < kRows; ++r) power[r] = flat * (n->power[r] + lean * n->side[r]), side[r] = flat * (n->side[r] + lean * n->power[r]);
        if (lean == 0.0f) {
          for (uint32_t k = 0; k < SourceColumn::kWidthCells; ++k) around[k] = flat * n->heard[k];
        } else {
          std::array<float, SourceColumn::kWidthCells> own{};
          for (uint32_t r = 0; r < kRows; ++r) own[r / SourceColumn::kWidthRows] += power[r];
          aroundOf(own.data(), around.data());
        }
        aim(v, power.data(), side.data(), n->width.data(), around.data());
      }
      v.column = n->centre;
    }
    seen = seen || v.drawn;
    follow(v, ease);
    seen = seen || v.drawn;
  }
  if (seen) markDirty();
  if (pointer_) tellPointed();
}

// Adds up what is printed of a source in a stretch of the song. `since`: only what was printed after that stamp.
void StereoPane::addPrint(const PrintStore::View& view, uint32_t source, Columns time, uint32_t level, uint32_t since, const float* weight, float lean, Mean& m) const {
  static_assert(SourceColumn::kWidthRows == 4 && kRows % 8 == 0);
  const float* const powers = port_.prints().levelPowers();
  view.blocks(source, time.c0, time.c1, level, [&](const PrintStore::Block& b) {
    const int64_t span = PrintStore::span(b.level);
    for (uint32_t i = 0; i < b.columns; ++i) {
      const int64_t at = b.column + i * span;
      const auto part = static_cast<float>(std::min(at + span, time.c1) - std::max(at, time.c0));
      const uint32_t revision = part > 0.0f ? b.revisions[i].load(std::memory_order_relaxed) : 0;
      if (revision == 0 || (since != 0 && b.stamps[i].load(std::memory_order_acquire) <= since)) continue;
      m.columns += static_cast<double>(part);
      m.revision = m.revision == 0 ? revision : std::min(m.revision, revision);
      if (!b.cells) continue;
      const uint8_t* cell = b.levels + size_t{i} * kRows;
      const int8_t* pan = b.pans + size_t{i} * kRows;
      const uint8_t* width = b.widths + size_t{i} * PrintStore::kWidthCells;
      const __m256 times = _mm256_set1_ps(part), more = _mm256_set1_ps(lean), perPan = _mm256_set1_ps(PrintStore::panOf(1));
      for (uint32_t r = 0; r < kRows; r += 8) {  // two width cells
        const __m128i eight = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(cell + r));
        if (_mm_testz_si128(eight, eight) != 0) continue;
        __m256 p = _mm256_mul_ps(times, _mm256_i32gather_ps(powers, _mm256_cvtepu8_epi32(eight), 4));  // (0: 0)
        if (weight != nullptr) p = _mm256_mul_ps(p, _mm256_loadu_ps(weight + r));
        const __m256 at8 = _mm256_mul_ps(perPan, _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(pan + r)))));
        _mm256_store_ps(m.side.data() + r, _mm256_fmadd_ps(more, p, _mm256_fmadd_ps(p, at8, _mm256_load_ps(m.side.data() + r))));
        p = _mm256_fmadd_ps(more, _mm256_mul_ps(p, at8), p);  // (doc::SideGains)
        _mm256_store_ps(m.power.data() + r, _mm256_add_ps(_mm256_load_ps(m.power.data() + r), p));
        const __m256 two = _mm256_hadd_ps(p, p);
        const __m128 lo = _mm256_castps256_ps128(two), hi = _mm256_extractf128_ps(two, 1);
        const float a = _mm_cvtss_f32(_mm_add_ss(lo, _mm_movehdup_ps(lo))), b4 = _mm_cvtss_f32(_mm_add_ss(hi, _mm_movehdup_ps(hi)));
        const uint32_t w = r / SourceColumn::kWidthRows;
        m.weight[w] += a, m.weight[w + 1] += b4;
        m.width[w] += a * PrintStore::widthOf(width[w]), m.width[w + 1] += b4 * PrintStore::widthOf(width[w + 1]);
        m.cells = true;
      }
    }
  });
}

// A sound's power in each width cell, with its neighbours', as the analyser says it (SourceColumn::heard).
void StereoPane::aroundOf(const float* cells, float* out) noexcept {
  for (uint32_t k = 0; k < SourceColumn::kWidthCells; ++k) out[k] = cells[k] + 0.5f * ((k > 0 ? cells[k - 1] : 0.0f) + (k + 1 < SourceColumn::kWidthCells ? cells[k + 1] : 0.0f));
}

void StereoPane::leanOver(Mean& m, float by) noexcept {
  if (by == 0.0f) return;
  for (uint32_t k = 0; k < SourceColumn::kWidthCells; ++k) {
    float was = 0.0f, is = 0.0f;
    for (uint32_t r = k * SourceColumn::kWidthRows; r < (k + 1) * SourceColumn::kWidthRows; ++r) {
      const float p = m.power[r], s = m.side[r];
      was += p, is += m.power[r] = std::max(p + by * s, 0.0f);
      m.side[r] = s + by * p;
    }
    if (was > 0.0f) m.weight[k] *= is / was, m.width[k] *= is / was;
  }
}

void StereoPane::aimAt(Voice& v, Mean& m, double columns, bool heard, const doc::SideGains& over) {
  leanOver(m, over.lean());
  const float per = over.flat() * static_cast<float>(1.0 / columns);
  std::array<float, SourceColumn::kWidthCells> around;
  aroundOf(m.weight.data(), around.data());
  for (float& a : around) a *= per;
  for (uint32_t r = 0; r < kRows; ++r) m.power[r] *= per, m.side[r] *= per;
  for (uint32_t k = 0; k < SourceColumn::kWidthCells; ++k) m.width[k] = m.weight[k] > 0.0f ? m.width[k] / m.weight[k] : 0.0f;
  aim(v, m.power.data(), m.side.data(), m.width.data(), heard ? around.data() : nullptr);
}

namespace {
uint32_t levelFor(int64_t columns) noexcept {
  uint32_t level = 0;
  while (level + 1 < PrintStore::kLevels && columns > int64_t{StereoPane::kRangeColumns} * PrintStore::span(level)) ++level;
  return level;
}
}  // namespace

void StereoPane::sumNow(const PrintStore::View& view, uint32_t source, Columns time, PrintWeights& weights, size_t i, Mean& m) const {
  const uint32_t level = levelFor(time.c1 - time.c0);
  if (!weights.any(i, source)) {
    sumPrint(view, source, time, level, 0, m);
    return;
  }
  m = {};
  const int64_t span = PrintStore::span(level), most = (time.c1 - time.c0 + kRangePieces - 1) / kRangePieces;
  weights.pieces(view, i, source, time, std::max<int64_t>(1, (most + span - 1) / span) * span, [&](Columns t, const float* weight) {
    // (Where another EQ begins inside a column of that level: from the finer ones that have one of the two in them.)
    uint32_t from = level;
    const auto whole = [&](int64_t c) { return c == time.c0 || c == time.c1 || c % PrintStore::span(from) == 0; };
    while (from > 0 && !(whole(t.c0) && whole(t.c1))) --from;
    addPrint(view, source, t, from, 0, weight, weights.lean(), m);
    m.lost |= weights.lost();
  });
}

void StereoPane::readPrint() {
  pending_ = false;
  Mean m;
  const Columns time = weights_.under(shownTime());
  const uint32_t stamp = port_.prints().stamp();
  const PrintStore::View view = port_.prints().view(false);
  const SourceShare chain = weights_.chainAge(view, time);  // (After: not known what it does there, or as it was before an edit)
  auto age = [&](Voice& v, uint64_t lost) {
    if (v.oldest == 0) return;
    bool old = v.oldest < v.source.revision;
    if ((old && v.source.still != nullptr) || weights_.after()) {  // (the oldest may be right again, and what was printed since not)
      SourceShare share;
      coverage(view, v.source.number, v.source.revision, time.c0, time.c1, share, v.source.still.get());
      old = share.outdated > 0.0f || chain.outdated > 0.0f || chain.missing > share.missing;
    }
    if (old == v.outdated && lost == v.lost) return;
    v.outdated = old, v.lost = lost;
    makeColours(v), markDirty();
  };
  const bool same = readTime_ == time && readStamp_ == stamp;
  if (same && std::all_of(voices_.begin(), voices_.end(), [](const Voice& v) { return v.read; })) {
    for (Voice& v : voices_) age(v, v.lost);  // a track was edited, nothing was printed: a fader that is dragged does it every frame
    return;
  }
  if (!same)
    for (Voice& v : voices_) v.read = false;
  readTime_ = time, readStamp_ = stamp, ++reads_;
  weights_.begin();
  bool printed = false, sounds = false;
  for (size_t i = 0; i < voices_.size(); ++i) {
    Voice& v = voices_[i];
    if (!std::exchange(v.read, true)) {
      sumNow(view, v.source.number, time, weights_, i, m);
      v.printed = m.columns > 0.0;
      v.oldest = m.cells ? m.revision : 0;
      if (m.cells) aimAt(v, m, m.columns);
      else silence(v);
      age(v, m.lost);
    } else {
      age(v, v.lost);
    }
    printed = printed || v.printed;
    sounds = sounds || v.sounds;
  }
  const auto gaveUp = [&] {
    for (const Voice& v : voices_)
      for (int64_t c = time.c0; c < time.c1; ++c)
        if (view.gaveUp(v.source.number, c)) return true;
    return false;
  };
  const Empty empty = !printed ? (gaveUp() ? Empty::GivenUp : Empty::NotPrinted) : !sounds ? Empty::Silent : Empty::No;
  if (std::exchange(empty_, empty) != empty) markDirty();
  (void)elapsed();
  settle();
}

void StereoPane::give(Mean& m, Columns time, const float* weight, PanSlice& out) {
  out.sounds = m.cells && time.c1 > time.c0;
  if (!out.sounds) return;
  aimAt(probe_, m, static_cast<double>(time.c1 - time.c0));
  out.power = {};
  for (uint32_t r = 0; r < kRows; ++r) out.power[(r + 1) / 2] += weight != nullptr ? m.power[r] * weight[r] : m.power[r];
  out.pos = probe_.posTo, out.width = probe_.widthTo;
}

void StereoPane::slice(const PrintStore::View& view, uint32_t source, Columns time, uint32_t since, const float* weight, float by, PanSlice& out) {
  Mean m;
  sumPrint(view, source, time, since != 0 ? 0 : levelFor(time.c1 - time.c0), since, m);
  leanOver(m, by);
  give(m, time, weight, out);
}

void StereoPane::slice(const PrintStore::View& view, uint32_t source, Columns time, PrintWeights& weights, size_t i, PanSlice& out) {
  Mean m;
  sumNow(view, source, time, weights, i, m);
  give(m, time, nullptr, out);
}

void StereoPane::settle() {
  const float part = 1.0f - static_cast<float>(std::exp(-elapsed() / kJumpSeconds));
  float most = 0.0f;
  for (Voice& v : voices_) most = std::max(most, glide(v, part));
  if (most > 0.01f * kStill) markDirty();
  if (pointer_) tellPointed();
  if (most > kStill) {
    timer_ = requestReadoutTimer();
    return;
  }
  float rest = 0.0f;  // the rest of the way: nobody sees it …
  for (Voice& v : voices_) rest = std::max(rest, glide(v, 1.0f));
  if (rest > 0.01f * kStill) markDirty();  // … but for what comes out of silence: its first step stayed under the floor
}

// ---- the highlight -----------------------------------------------------------------------------------------------------------

void StereoPane::setHighlight(PlotTool* tool) {
  if (tool == highlight_) return;
  (void)cancelDrag();
  if (highlight_ != nullptr) highlight_->leave(), highlight_->damage = nullptr;
  highlight_ = tool;
  if (tool != nullptr)
    tool->damage = [this](const IRect& part) {
      const IRect r = intersect(part, rect());
      if (part.empty()) markDirty();
      else if (!r.empty() && visible() && tree() != nullptr) tree()->damage().add(r.toRect());
    };
  markDirty();
}

PlotMap StereoPane::plotMap() const noexcept {
  const StereoImagePlot pm = plot();
  const double per = static_cast<double>(kRows) / static_cast<double>(pm.plot.y1 - pm.plot.y0);
  PlotMap m;
  const auto x0 = static_cast<int32_t>(std::floor(pm.plot.x0)), y0 = static_cast<int32_t>(std::floor(pm.plot.y0));
  m.rect = {x0, y0, static_cast<int32_t>(std::ceil(pm.plot.x1)) - x0, static_cast<int32_t>(std::ceil(pm.plot.y1)) - y0};
  m.ticksPerPx = 1.0 / static_cast<double>(pm.halfW());
  m.tick0 = (static_cast<double>(x0) - static_cast<double>(pm.cx())) * m.ticksPerPx;
  m.row0 = (static_cast<double>(pm.plot.y1) - m.rect.bottom()) * per;
  m.row1 = (static_cast<double>(pm.plot.y1) - m.rect.y) * per;
  m.scale = tree() != nullptr ? tree()->scale() : 1.0f;
  return m;
}

bool StereoPane::cancelDrag() {
  if (!std::exchange(held_, false)) return false;
  over_ = true;
  (void)highlight_->cancel();
  return true;
}

void StereoPane::onCaptureLost() {
  (void)cancelDrag();
  over_ = false;
}

bool StereoPane::onKey(const KeyEvent& e) { return e.down && e.key == key::kEscape && cancelDrag(); }  // (it holds the pointer)

Cursor StereoPane::cursorAt(Vec2 p) const {
  if (highlight_ != nullptr)
    if (const PlotMap m = plotMap(); held_ || m.rect.contains(p)) return highlight_->cursorAt(p, m);
  return Control::cursorAt(p);
}

// ---- the picture -------------------------------------------------------------------------------------------------------------

void StereoPane::paint(PaintContext& ctx) {
  catchUp();
  DrawList& dl = ctx.dl;
  dl.addRectFilled(intersect(rect(), ctx.clip).toRect(), signal_theme::kBackground);
  const StereoImagePlot pm = plot();
  const float u = unit();
  FacePainter p(dl, FaceTransform{});
  p.setText(ctx.res.text);
  // The rules, on whole pixels: the axis' decades and its 2 and 5, the quarters of the image, its middle.
  auto across = [&](float hz, Rgba c) {
    const float y = std::round(pm.yOf(hz));
    dl.addRectFilled({pm.plot.x0, y, pm.plot.x1, y + 1.0f}, c);
  };
  auto down = [&](float pos, float w, Rgba c) {
    const float x = std::round(pm.xOf(pos) - 0.5f * w);
    dl.addRectFilled({x, pm.plot.y0, x + w, pm.plot.y1}, c);
  };
  frequencies(static_cast<double>(SourceColumn::kFMin), static_cast<double>(SourceColumn::kFMax), [&](double hz, int rank) {
    if (rank <= 1) across(static_cast<float>(hz), freqRuleColour(rank));
  });
  for (const float g : {-1.0f, -0.5f, 0.5f, 1.0f}) down(g, 1.0f, freqRuleColour(1));
  down(0.0f, static_cast<float>(std::max(1, ctx.scale.px(1.0f))), rgba(255, 255, 255, 45));
  const float shine = 0.01f * kShine * response_.contrast;
  ribbons_.clear();
  for (const Voice& v : voices_)
    if (v.drawn) ribbons_.push_back({v.pos.data(), v.width.data(), v.level.data(), v.colour.data(), v.ridge.data(), v.source.dimmed ? kDimmed : 1.0f, shine});
  stack_.draw(dl, pm, ribbons_, kPoints, u);
  stereo::sideLabels(p, pm, pm.plot.y1 + 4.5f * u, u, rgba(198, 202, 212, 150));
  if (highlight_ != nullptr) highlight_->paint(ctx, plotMap());
  if (range_ && !playing_ && ctx.res.uiFonts != nullptr) {  // (it is not the start marker's sound)
    const Rect& f = pm.plot;
    paint::text(ctx, ctx.res.uiFonts->small, {static_cast<int32_t>(f.x0), static_cast<int32_t>(f.y0) + ctx.scale.px(3.0f), static_cast<int32_t>(f.width()), ctx.scale.px(16.0f)},
                "The highlighted time", rgba(255, 255, 255, 130), TextAlign::Left, ctx.scale.px(6.0f), 0);
  }
  if (empty_ != Empty::No && ctx.res.uiFonts != nullptr) {
    const std::string_view s = empty_ == Empty::GivenUp ? "The memory was full, and this was given up. Play it again."
                               : range_ ? (empty_ == Empty::Silent ? "Silence in the highlighted time." : "Nothing played yet in the highlighted time.")
                                        : (empty_ == Empty::Silent ? "Silence at the start marker." : "Nothing played yet at the start marker.");
    const FontId font = ctx.res.uiFonts->body;
    const Rect& f = pm.plot;
    const IRect at{static_cast<int32_t>(f.x0), static_cast<int32_t>(f.y0), static_cast<int32_t>(f.width()), static_cast<int32_t>(f.height())};
    if (ctx.res.text != nullptr) {  // (no line through it)
      const int32_t w = std::min(at.w, ctx.res.text->measure(font, s) + ctx.scale.px(16.0f)), h = ctx.scale.px(20.0f);
      dl.addRectFilled(IRect{at.x + (at.w - w) / 2, at.y + (at.h - h) / 2, w, h}.toRect(), signal_theme::kBackground);
    }
    paint::text(ctx, font, at, s, rgba(255, 255, 255, 120), TextAlign::Center);
  }
  if (pointer_ && !held_) paintPointer(ctx, p, pm);
  paintFreqAxis(ctx, {rect().x, rect().y, std::min(axisW(), rect().w), rect().h}, static_cast<double>(SourceColumn::kFMin), static_cast<double>(SourceColumn::kFMax),
                [&](double hz) { return pm.yOf(static_cast<float>(hz)); });
}

StereoPane::Shown StereoPane::shown(uint32_t source, float hz) const noexcept {
  for (const Voice& v : voices_)
    if (v.source.number == source) {
      const auto i = static_cast<size_t>(std::clamp(std::lround(0.5f * dsp::sourceRowOf(hz)), 0l, static_cast<long>(kPoints - 1)));
      return {v.level[i], v.pos[i], v.width[i], v.fadedAt(static_cast<uint32_t>(i))};
    }
  return {};
}

std::optional<uint32_t> StereoPane::sourceAt(Vec2 at) const noexcept {
  const StereoImagePlot pm = plot();
  if (at.x < pm.plot.x0 || at.x > pm.plot.x1 || at.y < pm.plot.y0 || at.y > pm.plot.y1) return std::nullopt;
  const float u = unit(), slack = 2.0f * u;
  const auto i = static_cast<size_t>(std::clamp(std::lround(pm.axis.unit(pm.hzAt(at.y)) * static_cast<float>(kPoints - 1)), 0l, static_cast<long>(kPoints - 1)));
  const Voice* best = nullptr;
  float least = 0.0f;
  for (const Voice& v : voices_) {
    if (v.level[i] < 0.08f) continue;
    const float half = stereo::RibbonStack::halfPx(pm, v.width[i], v.level[i], u);
    if (std::fabs(at.x - pm.xOf(v.pos[i])) > half + slack || (best != nullptr && half >= least)) continue;
    best = &v, least = half;
  }
  return best != nullptr ? std::optional<uint32_t>(best->source.number) : std::nullopt;
}

void StereoPane::paintPointer(PaintContext& ctx, FacePainter& p, const StereoImagePlot& pm) {
  const Vec2 at = *pointer_;
  if (at.x < pm.plot.x0 || at.x > pm.plot.x1 || at.y < pm.plot.y0 || at.y > pm.plot.y1 || ctx.res.text == nullptr || ctx.res.uiFonts == nullptr) return;
  const float u = unit();
  p.line({pm.plot.x0, at.y}, {pm.plot.x1, at.y}, 0.5f * u, rgba(255, 255, 255, 40));
  const float hz = pm.hzAt(at.y);
  char freq[24], note[24], text[80];
  stereo::hzText(hz, freq, sizeof freq);
  stereo::noteText(hz, note, sizeof note);
  // The pan of a sound that is there: the image's own reading of a position (as the Stereo Imager's curve: pan_curve.h).
  const double pan = std::asin(std::clamp(static_cast<double>(pm.posAt(at.x)), -1.0, 1.0)) * 2.0 / 3.14159265358979;
  std::snprintf(text, sizeof text, "%s   %s   %s", freq, note, formatPan(pan).c_str());
  std::array<PointerLine, 2> lines;
  size_t n = 0;
  if (const auto who = sourceAt(at)) {
    for (const VisualizerSource& s : port_.sources())
      if (s.source == *who) lines[0].text = s.name;
    for (const Voice& v : voices_)
      if (v.source.number == *who) lines[0].swatch = v.colour[kPoints / 2];
    n = lines[0].text.empty() ? 0 : 1;
  }
  lines[n] = {text, 0, rgba(255, 255, 255, n == 0 ? 210 : 165), {}};
  const auto x0 = static_cast<int32_t>(pm.plot.x0), y0 = static_cast<int32_t>(pm.plot.y0);
  const std::span<const PointerLine> shown(lines.data(), n + 1);
  paintPointerBox(ctx, pointerBox(*ctx.res.text, *ctx.res.uiFonts, ctx.scale, shown, at, {x0, y0, static_cast<int32_t>(pm.plot.x1) - x0, static_cast<int32_t>(pm.plot.y1) - y0}), shown);
}

void StereoPane::tellPointed() {
  const std::optional<uint32_t> now = pointer_ && !held_ ? sourceAt(*pointer_) : std::nullopt;
  if (std::exchange(pointed_, now) != now && onPointed) onPointed(now);
}

bool StereoPane::onPointer(const PointerEvent& e) {
  if (e.type == PointerType::Move && (!pointer_ || pointer_->x != e.pos.x || pointer_->y != e.pos.y)) {
    pointer_ = e.pos;
    if (!held_) markDirty();
    tellPointed();
  }
  if (e.type == PointerType::Up && e.button == PointerButton::Left && std::exchange(over_, false)) return true;
  if (over_) return true;
  // A right click opens the settings, unless a highlight is in hand (its press is all of the pointer's).
  if (!held_ && e.type == PointerType::Down && e.button == PointerButton::Right) {
    if (onAdjust) onAdjust(false);
    return true;
  }
  if (highlight_ == nullptr) return false;
  const PlotMap m = plotMap();
  if (!held_ && !m.rect.contains(e.pos)) return highlight_->leave(), false;
  const bool took = highlight_->pointer(e, m);
  if (took && e.type == PointerType::Down) held_ = true, markDirty();  // (without the pointer's line)
  if (e.type == PointerType::Up && e.button == PointerButton::Left && std::exchange(held_, false)) markDirty();
  return took;
}

void StereoPane::onHoverChanged(bool hovered) {
  if (!hovered && highlight_ != nullptr) highlight_->leave();
  if (hovered || !std::exchange(pointer_, std::nullopt)) return;
  markDirty();
  tellPointed();
}

}  // namespace pq::views::visualizer
