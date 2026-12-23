#include "stereo_pane.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>

#include "../common/paint.h"
#include "freq_axis.h"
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
constexpr stereo::RibbonLook kLook{kFloorDb, kCeilDb, 1.0f};

struct Tables {
  // As bright as the spectrogram under it: a level's distance from the ceiling, stretched where the floor is higher.
  alignas(32) std::array<float, (StereoPane::kPoints + 7) & ~7u> slope{}, tilt{};
  // Of a point's power in its neighbour: for the level, for the place.
  float level = std::pow(10.0f, -0.1f * StereoPane::kSpreadDb), place = std::pow(10.0f, -0.1f * StereoPane::kPlaceDb);
  Tables() {
    for (uint32_t i = 0; i < tilt.size(); ++i) {
      const float hz = dsp::sourceRowHz(static_cast<float>(2 * i)), k = (kCeilDb - kFloorDb) / (kCeilDb - floorDbAt(hz));
      slope[i] = 3.01029996f * k;
      tilt[i] = kCeilDb + k * (kTiltDb * std::log2(hz / 1000.0f) - kCeilDb);
    }
  }
};
const Tables& tables() {
  static const Tables t;
  return t;
}

}  // namespace

StereoPane::StereoPane(ViewContext& ctx, VisualizerPort& port) : Control("stereo"), ctx_(ctx), port_(port) {
  setLayout(LayoutKind::Custom);  // (arrange())
  setInfo("Stereo Image",
          "Where every track sits between left and right, from the lows at the bottom to the highs at the top, each in its own colour. The "
          "louder, the brighter; a wide sound is a wide band. While the song plays it shows what you hear, otherwise the sound at the "
          "start marker. Point at it for the frequency, the note, the pan and the track.");
  viewSub_ = ctx.observe([this](uint32_t bits) {
    if ((bits & view_change::kTransport) != 0) refreshTransport();
  });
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
  auto at = [&](uint32_t i) { return rgbOf(shade(rampAt(v.source.colour, static_cast<float>(i) / static_cast<float>(kPoints - 1)), v.outdated, v.source.dimmed)); };
  Rgbf a = at(0);
  for (uint32_t k = 0; k + 1 < kPoints; k += kKnot) {
    const Rgbf b = at(k + kKnot);
    for (uint32_t i = 0; i <= kKnot; ++i) {
      const stereo::Col c = stereo::mixC({a.r, a.g, a.b}, {b.r, b.g, b.b}, static_cast<float>(i) / kKnot);
      const stereo::Col light = stereo::mixC(c, stereo::lineTint(c), 0.6f);
      v.colour[k + i] = stereo::rgbF(c.r, c.g, c.b);
      v.ridge[k + i] = stereo::rgbF(light.r, light.g, light.b);
    }
    a = b;
  }
}

void StereoPane::setSources(std::span<const PrintPicture::Source> sources) {
  sources = sources.first(std::min<size_t>(sources.size(), stereo::RibbonStack::kMax));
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
    look = true;
    markDirty();
  }
  for (size_t i = 0; i < sources.size(); ++i) {
    Voice& v = voices_[i];
    const bool colours = v.source.colour != sources[i].colour || v.source.dimmed != sources[i].dimmed;
    look = look || v.source.revision != sources[i].revision;
    v.source = sources[i];
    if (colours) makeColours(v), markDirty();
  }
  if (look) printsChanged();
}

void StereoPane::silence(Voice& v) noexcept {
  v.sounds = false;
  v.column = std::numeric_limits<double>::quiet_NaN();
  v.dbTo.fill(kSilentDb);
}

// 384 rows → the points: the power for the level; power, power · pan and power · width for the place; each fading into its
// neighbours.
void StereoPane::aim(Voice& v, const float* power, const float* side, const float* width) {
  const Tables& t = tables();
  alignas(32) float sums[4 * kPad] = {};  // {power (level), power (place), side, power · width} a point
  for (uint32_t i = 0; i < kPoints; ++i) {
    __m128 s = _mm_setzero_ps();
    for (uint32_t r = i > 0 ? 2 * i - 1 : 0; r < std::min(2 * i + 1, kRows); ++r)
      s = _mm_add_ps(s, _mm_setr_ps(power[r], power[r], side[r], power[r] * std::min(width[r / SourceColumn::kWidthRows], 1.0f)));
    _mm_store_ps(sums + 4 * i, s);
  }
  const __m128 keep = _mm_setr_ps(t.level, t.place, t.place, t.place);
  __m128 tail = _mm_setzero_ps();
  for (uint32_t i = 0; i < kPoints; ++i) {  // upwards
    tail = _mm_fmadd_ps(tail, keep, _mm_load_ps(sums + 4 * i));
    _mm_store_ps(sums + 4 * i, tail);
  }
  // Downwards: y[i] = up[i] + down[i + 1] · keep, the upward sums' own part taken out (x[i] = up[i] − keep · up[i − 1]).
  tail = _mm_setzero_ps();
  for (uint32_t i = kPoints; i-- > 0;) {
    const __m128 up = _mm_load_ps(sums + 4 * i), under = i > 0 ? _mm_load_ps(sums + 4 * i - 4) : _mm_setzero_ps();
    const __m128 own = _mm_fnmadd_ps(under, keep, up);
    _mm_store_ps(sums + 4 * i, _mm_fmadd_ps(tail, keep, up));
    tail = _mm_fmadd_ps(tail, keep, own);
  }
  const __m256 tiny = _mm256_set1_ps(1e-14f);
  for (uint32_t i = 0; i < kPad; i += 8) {
    // Eight points of four → four of eight.
    const __m256 a = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_load_ps(sums + 4 * i)), _mm_load_ps(sums + 4 * i + 16), 1);
    const __m256 b = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_load_ps(sums + 4 * i + 4)), _mm_load_ps(sums + 4 * i + 20), 1);
    const __m256 c = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_load_ps(sums + 4 * i + 8)), _mm_load_ps(sums + 4 * i + 24), 1);
    const __m256 d = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_load_ps(sums + 4 * i + 12)), _mm_load_ps(sums + 4 * i + 28), 1);
    const __m256 ab = _mm256_unpacklo_ps(a, b), cd = _mm256_unpacklo_ps(c, d), ab2 = _mm256_unpackhi_ps(a, b), cd2 = _mm256_unpackhi_ps(c, d);
    const __m256 p = _mm256_max_ps(_mm256_shuffle_ps(ab, cd, 0x44), tiny), s = _mm256_shuffle_ps(ab2, cd2, 0x44), w = _mm256_shuffle_ps(ab2, cd2, 0xEE);
    const __m256 per = _mm256_div_ps(_mm256_set1_ps(1.0f), _mm256_max_ps(_mm256_shuffle_ps(ab, cd, 0xEE), tiny));
    _mm256_store_ps(v.dbTo.data() + i, _mm256_fmadd_ps(fastLog2(p), _mm256_load_ps(t.slope.data() + i), _mm256_load_ps(t.tilt.data() + i)));
    _mm256_store_ps(v.posTo.data() + i, _mm256_mul_ps(s, per));
    _mm256_store_ps(v.widthTo.data() + i, _mm256_mul_ps(w, per));
  }
  v.sounds = true;
}

float StereoPane::move(Voice& v, const dsp::StereoEase& ease) noexcept {
  if (!v.sounds && !v.drawn) return 0.0f;
  float most = 0.0f, loudest = 0.0f;
  for (uint32_t i = 0; i < kPoints; ++i) {
    const float pos = v.pos[i], width = v.width[i], level = v.level[i];
    ease.step(v.db[i], v.pos[i], v.width[i], v.dbTo[i], v.posTo[i], v.widthTo[i]);
    const float now = v.level[i] = kLook.levelOf(v.db[i]);
    loudest = std::max(loudest, now);
    most = std::max(most, std::fabs(now - level) + now * (std::fabs(v.pos[i] - pos) + std::fabs(v.width[i] - width)));
  }
  v.drawn = loudest > 0.0f;
  if (!v.drawn && !v.sounds) v.db.fill(kSilentDb);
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
    if (empty_ != Empty::No) empty_ = Empty::No, markDirty();
    for (Voice& v : voices_) {
      silence(v);
      if (std::exchange(v.outdated, false)) makeColours(v), markDirty();
    }
    (void)elapsed();
    if (timer_ != 0) cancelTimer(timer_);
    timer_ = requestReadoutTimer();
    return;
  }
  if (!playing_ && marker == marker_) return;
  playing_ = false;
  marker_ = marker;
  if (timer_ != 0) cancelTimer(timer_);
  timer_ = 0;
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

void StereoPane::arrange(LayoutPass&) {
  if (marker_ < 0) refreshTransport();
  if (pending_ && !playing_) requestFrame();
  if (playing_ && (away_ || timer_ == 0)) {  // shown again
    if (timer_ != 0) cancelTimer(timer_);
    timer_ = requestReadoutTimer();
  }
}

void StereoPane::onTimer(uint32_t id) {
  if (id != timer_) return;
  timer_ = 0;
  const bool away = !onScreen(*this);
  if (!playing_) {
    if (away) pending_ = true;
    else settle();
    return;
  }
  if (away != std::exchange(away_, away) && onAway) onAway();
  if (away) {
    if (visible()) timer_ = requestTimer(kAway);  // (its switch is off: the spectrogram is there, and arrange() comes back)
    return;
  }
  if (!ctx_.transport().playhead().playing) {
    refreshTransport();
    return;
  }
  listen();
  timer_ = requestReadoutTimer();
}

void StereoPane::listen() {
  dsp::CrossSpectrumConfig c;  // (the module's own times)
  c.floorDb = kFloorDb;
  const dsp::StereoEase ease(c, static_cast<float>(elapsed()));
  bool seen = false;
  for (Voice& v : voices_) {
    const SourceColumn* n = port_.newest(v.source.number);
    if (n == nullptr || n->silent) {
      if (v.sounds) silence(v);
    } else if (n->centre != v.column) {
      aim(v, n->power.data(), n->side.data(), n->width.data());
      v.column = n->centre;
    }
    seen = seen || v.drawn;
    (void)move(v, ease);
    seen = seen || v.drawn;
  }
  if (seen) markDirty();
}

void StereoPane::readPrint() {
  pending_ = false;
  struct Mean {
    alignas(32) std::array<float, kRows> power, side;
    alignas(32) std::array<float, SourceColumn::kWidthCells> width, weight;
  };
  Mean m;
  const int64_t c0 = marker_ / PrintStore::kColumnTicks, c1 = c0 + kMarkerColumns;
  bool printed = false, sounds = false;
  const PrintStore& store = port_.prints();
  const PrintStore::View view = port_.prints().view(false);
  for (Voice& v : voices_) {
    double columns = 0.0;
    bool cells = false, old = false;
    m = {};
    view.blocks(v.source.number, c0, c1, 0, [&](const PrintStore::Block& b) {
      const int64_t span = PrintStore::span(b.level);
      for (uint32_t i = 0; i < b.columns; ++i) {
        const int64_t at = b.column + i * span;
        const auto part = static_cast<float>(std::min(at + span, c1) - std::max(at, c0));
        const uint32_t revision = part > 0.0f ? b.revisions[i].load(std::memory_order_relaxed) : 0;
        if (revision == 0) continue;
        columns += static_cast<double>(part);
        old = old || revision < v.source.revision;
        if (!b.cells) continue;
        const uint8_t* level = b.levels + size_t{i} * kRows;
        const int8_t* pan = b.pans + size_t{i} * kRows;
        const uint8_t* width = b.widths + size_t{i} * PrintStore::kWidthCells;
        for (uint32_t r = 0; r < kRows; ++r) {
          if (level[r] == 0) continue;
          const float p = part * store.levelPower(level[r]), c = p * PrintStore::widthOf(width[r / SourceColumn::kWidthRows]);
          m.power[r] += p, m.side[r] += p * PrintStore::panOf(pan[r]);
          m.width[r / SourceColumn::kWidthRows] += c, m.weight[r / SourceColumn::kWidthRows] += p;
          cells = true;
        }
      }
    });
    printed = printed || columns > 0.0;
    sounds = sounds || cells;
    if (cells) {
      const auto per = static_cast<float>(1.0 / columns);
      for (uint32_t r = 0; r < kRows; ++r) m.power[r] *= per, m.side[r] *= per;
      for (uint32_t k = 0; k < SourceColumn::kWidthCells; ++k) m.width[k] = m.weight[k] > 0.0f ? m.width[k] / m.weight[k] : 0.0f;
      aim(v, m.power.data(), m.side.data(), m.width.data());
      if (std::exchange(v.outdated, old) != old) makeColours(v), markDirty();
    } else {
      silence(v);
    }
  }
  const Empty empty = !printed ? Empty::NotPrinted : !sounds ? Empty::Silent : Empty::No;
  if (std::exchange(empty_, empty) != empty) markDirty();
  (void)elapsed();
  settle();
}

void StereoPane::settle() {
  dsp::StereoEase ease;
  ease.attack = ease.release = ease.coherence = 1.0f - static_cast<float>(std::exp(-elapsed() / kJumpSeconds));
  ease.floorDb = kFloorDb;
  float most = 0.0f;
  for (Voice& v : voices_) most = std::max(most, move(v, ease));
  if (most > 0.01f * kStill) markDirty();
  if (most > kStill) {
    timer_ = requestReadoutTimer();
    return;
  }
  ease.attack = ease.release = ease.coherence = 1.0f;  // the rest of the way: nobody sees it …
  float rest = 0.0f;
  for (Voice& v : voices_) rest = std::max(rest, move(v, ease));
  if (rest > 0.01f * kStill) markDirty();  // … but for what comes out of silence: its first step stayed under the floor
}

// ---- the picture -------------------------------------------------------------------------------------------------------------

void StereoPane::paint(PaintContext& ctx) {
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
  ribbons_.clear();
  for (const Voice& v : voices_)
    if (v.drawn) ribbons_.push_back({v.pos.data(), v.width.data(), v.level.data(), v.colour.data(), v.ridge.data(), v.source.dimmed ? kDimmed : 1.0f});
  stack_.draw(dl, pm, ribbons_, kPoints, u);
  stereo::sideLabels(p, pm, pm.plot.y1 + 4.5f * u, u);
  if (empty_ != Empty::No && ctx.res.uiFonts != nullptr) {
    const std::string_view s = empty_ == Empty::Silent ? "Silence at the start marker." : "Nothing played yet at the start marker.";
    const FontId font = ctx.res.uiFonts->body;
    const Rect& f = pm.plot;
    const IRect at{static_cast<int32_t>(f.x0), static_cast<int32_t>(f.y0), static_cast<int32_t>(f.width()), static_cast<int32_t>(f.height())};
    if (ctx.res.text != nullptr) {  // (no line through it)
      const int32_t w = std::min(at.w, ctx.res.text->measure(font, s) + ctx.scale.px(16.0f)), h = ctx.scale.px(20.0f);
      dl.addRectFilled(IRect{at.x + (at.w - w) / 2, at.y + (at.h - h) / 2, w, h}.toRect(), signal_theme::kBackground);
    }
    paint::text(ctx, font, at, s, rgba(255, 255, 255, 120), TextAlign::Center);
  }
  if (pointer_) paintPointer(ctx, p, pm);
  paintFreqAxis(ctx, {rect().x, rect().y, std::min(axisW(), rect().w), rect().h}, static_cast<double>(SourceColumn::kFMin), static_cast<double>(SourceColumn::kFMax),
                [&](double hz) { return pm.yOf(static_cast<float>(hz)); });
}

StereoPane::Shown StereoPane::shown(uint32_t source, float hz) const noexcept {
  for (const Voice& v : voices_)
    if (v.source.number == source) {
      const auto i = static_cast<size_t>(std::clamp(std::lround(0.5f * dsp::sourceRowOf(hz)), 0l, static_cast<long>(kPoints - 1)));
      return {v.level[i], v.pos[i], v.width[i], v.outdated};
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
  std::string name;
  Rgba colour = 0;
  if (const auto n = sourceAt(at)) {
    for (const VisualizerSource& s : port_.sources())
      if (s.source == *n) name = s.name;
    for (const Voice& v : voices_)
      if (v.source.number == *n) colour = v.colour[kPoints / 2];
  }
  // Beside the pointer, on the side with room.
  const FontId font = ctx.res.uiFonts->small;
  const auto px = [&](float v) { return ctx.scale.px(v); };
  const int32_t line = px(15.0f), pad = px(6.0f), swatch = px(8.0f), wide = ctx.res.text->measure(font, text);
  const int32_t w = 2 * pad + std::max(wide, name.empty() ? 0 : std::min(ctx.res.text->measure(font, name), px(160.0f)) + swatch + px(5.0f)), h = line * (name.empty() ? 1 : 2) + px(5.0f);
  const auto x0 = static_cast<int32_t>(pm.plot.x0), x1 = static_cast<int32_t>(pm.plot.x1), y0 = static_cast<int32_t>(pm.plot.y0), y1 = static_cast<int32_t>(pm.plot.y1);
  int32_t x = static_cast<int32_t>(at.x) + px(12.0f), y = static_cast<int32_t>(at.y) - h - px(5.0f);
  if (x + w > x1) x = static_cast<int32_t>(at.x) - px(12.0f) - w;
  if (y < y0) y = static_cast<int32_t>(at.y) + px(6.0f);
  x = std::max(x, x0), y = std::clamp(y, y0, std::max(y0, y1 - h));
  ctx.dl.addRoundedRectFilled(IRect{x, y, w, h}.toRect(), static_cast<float>(px(3.0f)), rgba(18, 20, 26, 225));
  int32_t row = y + px(2.5f);
  if (!name.empty()) {
    ctx.dl.addRectFilled(IRect{x + pad, row + (line - swatch) / 2, swatch, swatch}.toRect(), colour);
    paint::text(ctx, font, {x, row, w, line}, name, rgba(255, 255, 255, 235), TextAlign::Left, pad + swatch + px(5.0f), pad - 1);
    row += line;
  }
  paint::text(ctx, font, {x, row, w, line}, text, rgba(255, 255, 255, name.empty() ? 210 : 165), TextAlign::Left, pad, pad - 1);
}

bool StereoPane::onPointer(const PointerEvent& e) {
  if (e.type == PointerType::Move && (!pointer_ || pointer_->x != e.pos.x || pointer_->y != e.pos.y)) {
    pointer_ = e.pos;
    markDirty();
  }
  return false;
}

void StereoPane::onHoverChanged(bool hovered) {
  if (!hovered && std::exchange(pointer_, std::nullopt)) markDirty();
}

}  // namespace pq::views::visualizer
