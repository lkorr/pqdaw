#include "eq_marks.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "eq_brush_gain.h"
#include "eq_shape.h"
#include "pq/core/fast_math.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/eq_eraser.h"
#include "pq/dsp/svf_design.h"

namespace pq::views::visualizer {

namespace {

constexpr uint32_t kReadCells = 30, kColumnCells = 60;  // a group's rows at a tick; a column's texels
constexpr uint32_t kErasedColumnCells = 40, kErasedReadCells = 90;  // what an eraser leaves at a tick; of a band
constexpr double kFlatDb = 0.05;                        // (EqShape's)
constexpr double kCutDb = doc::kCutStrokeDb;            // what a kind without a gain counts as: a low cut, a notch
constexpr float kLeast = 0.02f;                         // of its dB: less leaves no mark
constexpr uint32_t kMoments = 4;                        // of a coarse column in which a dynamic band is looked at
// What a mark does to the sound under it, as much of it as there is (0 … 1). The colour there says whose the sound is, and has to go on
// saying it: so a cut makes it darker, a boost brighter (and paler where it cannot get brighter), with no more than a hint of blue or amber. Where there is
// (next to) nothing, nothing is hidden: there the colour itself is seen, up to a sound this bright. (Blue alone, as much of it as leaves
// every track its hue, is not seen on a blue one. And no more than this: the colours of eight tracks lie close, one that is much paler or
// has more of another hue is nearer to its neighbour's.) Measured: tests/views/test_visualizer_land.cpp "… every track keeps its colour".
constexpr float kDarker = 0.45f, kBrighter = 0.60f, kPaler = 0.25f, kHintCut = 0.11f, kHintBoost = 0.10f, kOverNothing = 0.34f, kNothing = 0.28f;
constexpr float kAllDark = 0.5f;  // (a faint sound gets less dark, or it would be less to see than none)
// Outline: that much of it has the tint of 0 and of 24 dB.
constexpr float kTint0 = 0.20f, kTint1 = 0.55f;
constexpr double kLooks = 32.0, kGrowingLooks = 192.0;  // an outline is looked at this often at least (a growing stroke has no points to go by),
constexpr size_t kMostLooks = 1024;                     // … and this often at most
constexpr float kHollow = 0.22f;                        // of a dynamic one's tint, where it did nothing
constexpr float kFilled = 1.7f;                         // … and where it is filled: more, since the picture need not show what it did otherwise
constexpr float kFillEdge = 0.08f;                      // … and how soft the edge of what is filled is, in shares of its dB

// Cloud: by how many dB it is on the way to all there is of it: 1 − 2^−(dB / kCloudDb)^kCloudPower. Half a dB is just seen, the first dBs are
// well apart (a pass of the brush is one or less), then it grows slowly. A line runs through all of the song: that much of it.
constexpr float kCloudDb = 2.5f, kCloudPower = 0.7f, kLine0 = 0.5f;
constexpr float kOnLand = 4.0f;                         // … how much more there is of it on the land, where it is neither little nor much
// Flat, a stroke's: there it is as blue or amber as this, over all that is said above. It is painted in passes of half a dB or one, and has to be
// seen at a glance, over what is loud too; whose the sound is one click on Marks says, and the land. Of itself at most this much, a sixth
// of it at half a dB, 0.46 at 3; and how bright it is over nothing (over a sound: brighter by less, over the brightest as bright as that).
constexpr float kInkMost = 0.55f, kInkDb = 1.02f, kInkPower = 0.89f, kInkGround = 0.6f;
// The ink alone is not seen on a track that has its colour: from half a dB on the sound under it is this much darker or brighter as well. And
// as long as there is little of it, a cut's makes no sound brighter that is over this: that and the darker one would meet at no change.
constexpr float kInkDarker = 0.22f, kInkBrighter = 0.17f, kInkFull = 0.17f, kInkFaint = 0.3f, kInkLittle = 0.28f, kInkMuch = 0.46f;
// Over a sound of nearly its own colour (a cut over a blue track, a boost over a gold one) all that would show nothing, however many dB
// there are: there the ink is a pale one, and a cut makes the sound darker by this much more and brightens only what is fainter still.
// How near they are: the parts of the two colours, each as bright as it can be, are this far from each other in sum (from … on; all of it).
constexpr ui::Rgba kInkOnBlue = ui::rgba(217, 230, 255), kInkOnGold = ui::rgba(255, 255, 255);
constexpr float kInkOwnDarker = 0.32f, kInkOwnFaint = 0.15f, kInkUnlike = 0.60f, kInkAlike = 0.25f;
// VS.42: a drawn filter takes away more the further in one looks, of half the picture often. Its colour is along its cutoff: all of it at the dB
// it counts as (kCutDb), and from kGone times that on, where the sound is gone, only so much that one sees whose doing that is.
constexpr float kGone = 3.0f, kGoneLeft = 0.25f;
// A dynamic one that did nothing there (yet) has it in stripes too, but between them there is some as well: it has to be seen where it was painted.
constexpr float kInkGap = 0.45f;
// … Outline: at 0 and at 24 dB (it has its line).
constexpr float kInk0 = 0.14f, kInk1 = 0.30f;
constexpr float kOverdone = 4.0f;                       // a stroke that grows may be over its brush's dB: how far that is followed
constexpr float kGrain = 0.85f, kGrainGap = 0.1f;       // of a dynamic one's cloud, where it did nothing: soft stripes, in their middles and between them,
constexpr uint32_t kGrainEvery = 28, kGrainSlope = 2;   // … this many rows apart, rising by so many a column
// Contours: a line every dB up to 6; around a higher hill one every 3 dB, and the one at 1. Those at 6, 12 … are stronger. Each a tenth
// of a dB lower: a stroke of just 6 dB has the line of its 6 dB around its top. A low hill has a faint one at half a dB besides.
constexpr uint8_t kLine = 150, kIndexLine = 235, kFaintLine = 90;
constexpr float kLineWidth = 1.0f, kIndexWidth = 1.6f, kFaintLevel = 0.5f, kLeastLevel = 0.25f, kLowest = 0.75f, kLowHill = 2.0f, kHighHill = 7.0f;
// (A pass of the brush may be half a dB: that has a line as well, or nothing would be seen of it.)
void faintLevel(float most, std::vector<float>& out) {
  if (most < kLowHill && most > kLeastLevel) out.push_back(most < kLowest ? kLeastLevel : kFaintLevel);
}
void contourLevels(float most, std::vector<float>& out) {
  faintLevel(most, out);
  for (float l = 1.0f; l - 0.1f < most; l += most < kHighHill ? 1.0f : l < 2.0f ? 2.0f : 3.0f) out.push_back(l - 0.1f);
}
// The EQ lines', which run through all of the song and under every stroke: at 1 and 3 dB, then every 6.
void lineLevels(float most, std::vector<float>& out) {
  faintLevel(most, out);
  for (float l = 1.0f; l - 0.1f < most; l = l < 2.0f ? 3.0f : l < 4.0f ? 6.0f : l + 6.0f) out.push_back(l - 0.1f);
}
bool faintLine(float level) noexcept { return std::fabs(level) < 0.6f; }
bool indexLine(float level) noexcept { return !faintLine(level) && std::fmod(std::fabs(level) + 0.15f, 6.0f) < 0.1f; }

// How far a dynamic one is filled: from its middle outwards, to its outline (where half of its dB are left) when it did all it can.
struct Fill {
  float from = 0.0f;  // the share of its dB in the middle of the edge
  explicit Fill(float worked) noexcept : from(worked > 0.0f ? 1.0f - 0.5f * worked : 2.0f) {}
  float operator()(float share) const noexcept { return kHollow + (kFilled - kHollow) * std::clamp((share - from) / kFillEdge + 0.5f, 0.0f, 1.0f); }
  __m256 operator()(__m256 share) const noexcept {
    const __m256 in = _mm256_fmadd_ps(_mm256_sub_ps(share, _mm256_set1_ps(from)), _mm256_set1_ps(1.0f / kFillEdge), _mm256_set1_ps(0.5f));
    return _mm256_fmadd_ps(_mm256_min_ps(_mm256_set1_ps(1.0f), _mm256_max_ps(_mm256_setzero_ps(), in)), _mm256_set1_ps(kFilled - kHollow), _mm256_set1_ps(kHollow));
  }
};

// The stronger of two, over the rows: below 0 it is a cut.
void put(float* to, uint32_t r, __m256 amount, __m256 sign) noexcept {
  const __m256 magnitude = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF)), was = _mm256_load_ps(to + r);
  const __m256 more = _mm256_cmp_ps(amount, _mm256_and_ps(was, magnitude), _CMP_GT_OQ);
  _mm256_store_ps(to + r, _mm256_blendv_ps(was, _mm256_or_ps(amount, sign), more));
}

// By how many dB (`share` of those it has in its middle are there) a cloud is on the way to all there is of it, times that share.
__m256 wayOf(__m256 share, __m256 db, float per, float power) noexcept {
  const __m256 magnitude = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF)), tiny = _mm256_set1_ps(1e-6f);
  const __m256 whole = _mm256_div_ps(_mm256_mul_ps(_mm256_set1_ps(1.0f / per), _mm256_and_ps(db, magnitude)), _mm256_max_ps(share, tiny));
  const __m256 way = fastExp2(_mm256_mul_ps(_mm256_set1_ps(power), fastLog2(_mm256_max_ps(whole, tiny))));
  return _mm256_mul_ps(share, _mm256_sub_ps(_mm256_set1_ps(1.0f), fastExp2(_mm256_sub_ps(_mm256_setzero_ps(), way))));
}

// Marks onto the texels of eight rows.
class Ink {
public:
  // `amount`: 0 … 1; `sign`: below 0 for a cut.
  __m256i operator()(__m256i texels, __m256 amount, __m256 sign) const noexcept {
    const auto pick = [&](__m256 boost, __m256 cut) { return _mm256_blendv_ps(boost, cut, sign); };  // (its sign bit)
    __m256 c[4] = {channel(texels, 0), channel(texels, 8), channel(texels, 16), channel(texels, 24)};
    const __m256 bright = _mm256_max_ps(c[0], _mm256_max_ps(c[1], c[2]));
    // (brighter up to the most there is: beyond it the colour would be another)
    const __m256 more = _mm256_min_ps(_mm256_fmadd_ps(amount, brighter_, one_), _mm256_div_ps(byte_, _mm256_max_ps(bright, one_)));
    const __m256 less = _mm256_fnmadd_ps(_mm256_mul_ps(amount, _mm256_min_ps(one_, _mm256_mul_ps(bright, perDark_))), darker_, one_), left = pick(more, less);
    const __m256 now = _mm256_mul_ps(bright, left), pale = pick(_mm256_mul_ps(paler_, _mm256_fnmadd_ps(_mm256_sub_ps(more, one_), perBrighter_, amount)), none_), hint = _mm256_mul_ps(amount, pick(hintBoost_, hintCut_));
    const __m256 free = _mm256_mul_ps(amount, _mm256_max_ps(none_, _mm256_fnmadd_ps(bright, perNothing_, nothing_)));  // (how much of it over nothing)
    __m256i out = _mm256_setzero_si256();
    for (size_t k = 0; k < 3; ++k) {
      const __m256 ink = pick(boost_[k], cut_[k]);
      __m256 x = _mm256_mul_ps(c[k], left);
      x = _mm256_fmadd_ps(pale, _mm256_sub_ps(now, x), x);
      x = _mm256_fmadd_ps(hint, _mm256_fmsub_ps(ink, now, x), x);
      out = _mm256_or_si256(out, _mm256_slli_epi32(_mm256_cvtps_epi32(_mm256_min_ps(byte_, _mm256_fmadd_ps(ink, free, x))), static_cast<int>(8 * k)));
    }
    return _mm256_or_si256(out, _mm256_slli_epi32(_mm256_cvtps_epi32(_mm256_min_ps(byte_, _mm256_add_ps(c[3], free))), 24));
  }

  // What has to lie over `now` (the texels `was` with the marks above) for `amount` of the colour itself to be on `was`.
  __m256i over(__m256i was, __m256i now, __m256 amount, __m256 sign) const noexcept {
    const auto all = [](float x) { return _mm256_set1_ps(x); };
    const __m256 bright = _mm256_mul_ps(all(1.0f / 255.0f), _mm256_max_ps(channel(was, 0), _mm256_max_ps(channel(was, 8), channel(was, 16)))), dark = _mm256_sub_ps(one_, bright), little = _mm256_min_ps(one_, _mm256_mul_ps(amount, all(1.0f / kInkFull)));
    const __m256 full = _mm256_div_ps(all(1.0f / 255.0f), _mm256_max_ps(bright, all(1.0f / 255.0f)));
    __m256 colour[3], unlike = none_;
    for (int k = 0; k < 3; ++k) {
      colour[k] = _mm256_blendv_ps(boost_[static_cast<size_t>(k)], cut_[static_cast<size_t>(k)], sign);
      unlike = _mm256_add_ps(unlike, _mm256_andnot_ps(all(-0.0f), _mm256_fmsub_ps(channel(was, 8 * k), full, colour[k])));
    }
    const __m256 own = _mm256_min_ps(one_, _mm256_max_ps(none_, _mm256_mul_ps(_mm256_sub_ps(all(kInkUnlike), unlike), all(1.0f / (kInkUnlike - kInkAlike)))));
    const __m256 light = _mm256_blendv_ps(_mm256_min_ps(_mm256_fmadd_ps(all(kInkBrighter), little, one_), _mm256_div_ps(one_, _mm256_max_ps(bright, all(1.0f / 255.0f)))),
                                          _mm256_fnmadd_ps(_mm256_fmadd_ps(all(kInkOwnDarker), own, all(kInkDarker)), little, one_), sign);
    const __m256 much = _mm256_min_ps(one_, _mm256_max_ps(none_, _mm256_mul_ps(_mm256_sub_ps(amount, all(kInkLittle)), all(1.0f / (kInkMuch - kInkLittle)))));
    const __m256 faint = _mm256_max_ps(none_, _mm256_sub_ps(one_, _mm256_div_ps(bright, _mm256_fnmadd_ps(all(kInkFaint - kInkOwnFaint), own, all(kInkFaint))))), haze = _mm256_blendv_ps(dark, _mm256_fmadd_ps(_mm256_sub_ps(dark, faint), much, faint), sign);
    const __m256 left = _mm256_sub_ps(one_, amount), most = _mm256_mul_ps(amount, byte_), ink = _mm256_mul_ps(most, _mm256_fmadd_ps(all(kInkGround), haze, bright));
    const __m256 pale = _mm256_mul_ps(_mm256_mul_ps(most, bright), own);
    __m256i out = _mm256_slli_epi32(_mm256_cvtps_epi32(_mm256_mul_ps(byte_, amount)), 24);
    for (int k = 0; k < 3; ++k) {
      const __m256 instead = _mm256_blendv_ps(onGold_[static_cast<size_t>(k)], onBlue_[static_cast<size_t>(k)], sign);
      const __m256 of = _mm256_fmadd_ps(ink, colour[k], _mm256_mul_ps(pale, _mm256_sub_ps(instead, colour[k])));
      const __m256 more = _mm256_fmadd_ps(left, _mm256_fmsub_ps(channel(was, 8 * k), light, channel(now, 8 * k)), of);
      out = _mm256_or_si256(out, _mm256_slli_epi32(_mm256_cvtps_epi32(_mm256_min_ps(byte_, _mm256_max_ps(none_, more))), 8 * k));
    }
    return out;
  }

private:
  __m256 channel(__m256i of, int shift) const noexcept { return _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(of, shift), low_)); }
  static std::array<__m256, 3> parts(ui::Rgba c) noexcept {
    const auto part = [](uint32_t v) { return _mm256_set1_ps(static_cast<float>(v) / 255.0f); };
    return {part(ui::redOf(c)), part(ui::greenOf(c)), part(ui::blueOf(c))};
  }
  const std::array<__m256, 3> cut_ = parts(kMarkCut), boost_ = parts(kMarkBoost), onBlue_ = parts(kInkOnBlue), onGold_ = parts(kInkOnGold);
  const __m256 none_ = _mm256_setzero_ps(), one_ = _mm256_set1_ps(1.0f), byte_ = _mm256_set1_ps(255.0f);
  const __m256 darker_ = _mm256_set1_ps(kDarker), brighter_ = _mm256_set1_ps(kBrighter), paler_ = _mm256_set1_ps(kPaler), hintCut_ = _mm256_set1_ps(kHintCut), hintBoost_ = _mm256_set1_ps(kHintBoost);
  const __m256 nothing_ = _mm256_set1_ps(255.0f * kOverNothing), perNothing_ = _mm256_set1_ps(kOverNothing / kNothing), perDark_ = _mm256_set1_ps(1.0f / (255.0f * kAllDark)), perBrighter_ = _mm256_set1_ps(1.0f / kBrighter);
  const __m256i low_ = _mm256_set1_epi32(255);
};

}  // namespace

float cloudOf(double share, double db) noexcept {
  return static_cast<float>(share) * (1.0f - std::exp2(-std::pow(static_cast<float>(db) / kCloudDb, kCloudPower)));
}

// ---- which there are -------------------------------------------------------------------------------------------------------

bool EqMarks::same(const Group& a, const Group& b) noexcept { return a.erased == b.erased && a.steps == b.steps && sameBands(a, b); }
bool EqMarks::sameBands(const Group& a, const Group& b) noexcept {
  if (a.span.from != b.span.from || a.span.to != b.span.to || a.db != b.db || a.source != b.source || a.still != b.still || a.dynamic != b.dynamic || a.most != b.most ||
      a.growing != b.growing || !(a.time == b.time))
    return false;
  if (a.eq == b.eq) return a.bands == b.bands;
  if (a.eq == nullptr || b.eq == nullptr || a.eq->sampleRate() != b.eq->sampleRate()) return false;
  for (size_t i = 0; i < a.bands.size(); ++i)
    if (bandDiffers(a.eq->eq().bands[a.bands[i]], b.eq->eq().bands[b.bands[i]]).overlaps(a.span.from, a.span.to)) return false;
  return true;
}

TickSpan EqMarks::heard(const Group& g, const TickSpan& s) noexcept { return s.empty() ? s : TickSpan{g.time.heard(s.from), g.time.heard(s.to)}; }

void EqMarks::add(const RowGainPtr& gain, const Layer& of, const What& what, const ErasedGain* erased, std::vector<Group>& out) const {
  if (const auto* brush = dynamic_cast<const BrushGain*>(gain.get()); brush != nullptr) {
    if (!what.growing) return;
    for (const BrushGain::Paint& p : brush->strokes()) {
      if (p.stroke->mask.empty()) continue;
      Group g;
      g.growing = p.stroke, g.steps = p.steps, g.span = p.acts(), g.source = of.source, g.time = of.time;
      g.db = static_cast<float>(p.stroke->measure), g.dynamic = p.stroke->dynamic;
      out.push_back(std::move(g));
    }
    return;
  }
  const auto* shape = dynamic_cast<const EqShape*>(gain.get());
  if (shape == nullptr || what.look == MarkLook::Off || !shape->eq().active) return;
  const doc::PaintEq& eq = shape->eq();
  const auto begin = [&] {
    Group g;
    g.keep = gain, g.eq = shape, g.source = of.source, g.time = of.time;
    return g;
  };
  for (const doc::PaintedStroke& s : doc::paintedStrokes(eq)) {
    Group g = begin();
    for (const doc::PaintedStroke::Part& part : s.parts)
      for (uint32_t i = 0; i < eq.bands.size(); ++i)
        if (eq.bands[i].id == part.band) g.bands.push_back(i), g.most.push_back(static_cast<float>(part.db)), g.dynamic = eq.bands[i].dynamic;
    g.span = {static_cast<double>(s.from), s.endless ? TickSpan::all().to : static_cast<double>(s.to)};
    g.db = static_cast<float>(s.db());
    // (A pass has no gain to take from: the eraser leaves it as it is.)
    if (erased != nullptr && erased->acts().overlaps(g.span.from, g.span.to) && std::any_of(g.bands.begin(), g.bands.end(), [&](uint32_t i) { return doc::bandTypeHasGain(eq.bands[i].type); })) g.erased = erased->eraser().stroke, g.steps = erased->eraser().steps;
    if (std::fabs(g.db) >= kFlatDb) out.push_back(std::move(g));
  }
  if (!what.lines.valid() || eq.id != what.lines) return;
  for (uint32_t i = 0; i < eq.bands.size(); ++i) {
    const doc::PaintBand& b = eq.bands[i];
    if (b.strokes || !b.active || b.moved || b.type == static_cast<uint32_t>(dsp::SvfMode::Allpass)) continue;
    Group g = begin();
    g.span = bandActs(b);
    if (g.span.empty()) continue;
    double db = kCutDb;
    if (doc::bandTypeHasGain(b.type)) {  // (automated by hand: the most of its points)
      db = b.gain.at(0.0);
      if (b.gain.lane)
        for (const doc::Breakpoint& p : b.gain.lane->points)
          if (const double v = dsp::evalCurveUnits(b.gain.curve, p.value); std::fabs(v) > std::fabs(db)) db = v;
      if (std::fabs(db) < kFlatDb) continue;
    }
    g.bands = {i}, g.most = {static_cast<float>(db)}, g.db = static_cast<float>(db);
    g.still = b.still(), g.dynamic = b.dynamic;
    out.push_back(std::move(g));
  }
}

TickSpan EqMarks::set(std::vector<Layer> layers, const What& what) {
  if (what.look == MarkLook::Off && !what.growing) layers.clear();
  if (layers == layers_ && what == what_) return {};
  std::vector<Group> now;
  for (const Layer& l : layers) {
    if (l.gain == nullptr) continue;
    const std::span<const RowGainPtr> parts = l.gain->parts().empty() ? std::span<const RowGainPtr>(&l.gain, 1) : l.gain->parts();
    // A stroke that is being moved: the EQ as it will be stands for the one that is there.
    const GainInstead* instead = nullptr;
    const ErasedGain* erased = nullptr;
    for (const RowGainPtr& p : parts)
      if (const auto* i = dynamic_cast<const GainInstead*>(p.get()); i != nullptr) instead = i;
      else if (const auto* e = dynamic_cast<const ErasedGain*>(p.get()); e != nullptr && e->is() != nullptr) erased = e;
    for (const RowGainPtr& p : parts)
      if (instead == nullptr || instead->is() == nullptr || !p->pairs(*instead->is())) add(p, l, what, erased != nullptr && p->pairs(*erased->is()) ? erased : nullptr, now);
    if (instead != nullptr && instead->will() != nullptr) add(instead->will(), l, what, nullptr, now);
  }
  // What is in both is not made again; of a stroke that grew only what was painted since.
  TickSpan out;
  std::vector<ErasedAt> looks;  // the eraser all along what it painted since, for reached()
  const GrowingStroke* looksOf = nullptr;
  size_t looksFrom = 0;
  std::vector<bool> kept(groups_.size(), false);
  std::vector<int> as(now.size(), -1);
  for (Group& g : now) {
    size_t i = 0;
    while (i < groups_.size() && (kept[i] || !same(groups_[i], g))) ++i;
    if (i < groups_.size()) {
      kept[i] = true, as[static_cast<size_t>(&g - now.data())] = static_cast<int>(i);
      std::swap(g.rows, groups_[i].rows), g.edge = groups_[i].edge, g.edgeSteps = groups_[i].edgeSteps, g.edgeMost = groups_[i].edgeMost;
      std::swap(g.outline, groups_[i].outline), g.traced = groups_[i].traced;
      continue;
    }
    if (g.growing != nullptr) {
      const auto was = std::find_if(groups_.begin(), groups_.end(), [&](const Group& o) { return o.growing == g.growing; });
      if (const auto k = static_cast<size_t>(was - groups_.begin()); was != groups_.end() && !kept[k]) {
        kept[k] = true;
        for (size_t s = std::min(was->steps, g.steps); s < std::max(was->steps, g.steps); ++s) out = out | heard(g, g.growing->painted[s]);
        continue;
      }
    }
    // One that is being erased, more of it or no more: where the eraser was in between.
    const auto was = std::find_if(groups_.begin(), groups_.end(), [&](const Group& o) { return (o.erased != nullptr || g.erased != nullptr) && !kept[static_cast<size_t>(&o - groups_.data())] && sameBands(o, g); });
    if (was != groups_.end() && (was->erased == nullptr || g.erased == nullptr || was->erased == g.erased)) {
      kept[static_cast<size_t>(was - groups_.begin())] = true;
      const Group& e = g.erased != nullptr ? g : *was;
      const size_t a = was->erased != nullptr ? was->steps : 0, b = g.erased != nullptr ? g.steps : 0;
      TickSpan there;
      for (size_t s = std::min(a, b); s < std::max(a, b); ++s) there = there | (e.erased->painted[s] & g.span);
      if (!there.empty()) out = out | heard(g, there);
      if (was->traced && !there.empty() && g.erased != nullptr && (looksOf != g.erased.get() || looksFrom != a)) {
        looks.clear(), looksOf = g.erased.get(), looksFrom = a;
        TickSpan all;
        for (size_t s = std::min(a, b); s < std::max(a, b); ++s) all = all | g.erased->painted[s];
        const double step = std::max(2.0 * g.erased->mask.step(), (all.to - all.from) / 64.0);
        for (double t = all.from; t < all.to + step; t += step) looks.emplace_back(*g.erased, t);
      }
      if (was->traced && (there.empty() || (g.erased != nullptr && !reached(g, looks)))) std::swap(g.outline, was->outline), g.traced = true;
      continue;
    }
    out = out | heard(g, g.span);
  }
  const auto level = [](const Group& g) { return g.still && !g.dynamic; };
  bool stillAsWas = true;
  for (size_t i = 0; i < now.size(); ++i) stillAsWas = stillAsWas && (as[i] >= 0 || !level(now[i]));
  for (size_t i = 0; i < groups_.size(); ++i)
    if (!kept[i]) out = out | heard(groups_[i], groups_[i].span), stillAsWas = stillAsWas && !level(groups_[i]);
  const bool sameLook = what.look == what_.look;
  if (!sameLook)
    for (const Group& g : now) out = out | heard(g, g.span);
  groups_ = std::move(now);
  for (std::optional<ErasedAt>& at : erasedAt_) at.reset();  // (the stroke it is of may be gone with them)
  layers_ = std::move(layers);
  what_ = what;
  dynamic_ = std::any_of(groups_.begin(), groups_.end(), [](const Group& g) { return g.dynamic; });
  stillRead_ = stillRead_ && stillAsWas && sameLook;
  gather(as);
  return out;
}

void EqMarks::gather(const std::vector<int>& was) {
  std::vector<Hills> old = std::move(hills_);
  hills_.clear();
  if (what_.look != MarkLook::Contours) return;
  std::vector<uint32_t> order;
  for (uint32_t i = 0; i < groups_.size(); ++i)
    if (!groups_[i].still) order.push_back(i);
  std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
    const Group &x = groups_[a], &y = groups_[b];
    return x.dynamic != y.dynamic ? y.dynamic : heard(x, x.span).from < heard(y, y.span).from;
  });
  for (const uint32_t i : order) {
    const Group& g = groups_[i];
    const TickSpan s = heard(g, g.span);
    if (g.dynamic || hills_.empty() || hills_.back().dynamic || s.from > hills_.back().span.to) hills_.push_back({s, {}, {}, g.dynamic, false});
    hills_.back().span.to = std::max(hills_.back().span.to, s.to);
    hills_.back().of.push_back(i);
  }
  for (Hills& h : hills_)
    for (Hills& o : old) {
      if (!o.traced || o.dynamic != h.dynamic || o.of.size() != h.of.size() ) continue;
      if (!std::equal(h.of.begin(), h.of.end(), o.of.begin(), [&](uint32_t a, uint32_t b) { return was[a] == static_cast<int>(b); })) continue;
      h.lines = std::move(o.lines), h.traced = true, o.traced = false;
      break;
    }
}

// ---- what the dynamic ones did -----------------------------------------------------------------------------------------------

// f(move) for what BandMotion knows of `source`'s bands at some moments of the stretch.
template <class F>
void EqMarks::moves(uint32_t source, double tick0, double tick1, F&& f) const {
  std::array<BandMove, doc::kMaxBandsPerChain> all;
  const double grid = (tick1 - tick0) / static_cast<double>(dsp::PrintStore::kColumnTicks);
  const uint32_t n = grid <= 1.5 ? 1u : kMoments;
  for (uint32_t i = 0; i < n; ++i) {
    const size_t count = motion_->heard(source, tick0 + (i + 0.5) * (tick1 - tick0) / n, all);
    for (size_t k = 0; k < count; ++k) f(all[k]);
  }
}

uint32_t EqMarks::did(double tick0, double tick1) const {
  if (!answers()) return 0;
  uint32_t out = 0;
  std::array<uint32_t, 4> seen;  // (the EQs of a picture have one or two sources between them)
  size_t sources = 0;
  for (const Group& g : groups_) {
    if (!g.dynamic) continue;
    const double from = g.time.lane(tick0), to = g.time.lane(tick1);
    if (!g.span.overlaps(from, to) || std::find(seen.begin(), seen.begin() + static_cast<std::ptrdiff_t>(sources), g.source) != seen.begin() + static_cast<std::ptrdiff_t>(sources)) continue;
    if (sources < seen.size()) seen[sources++] = g.source;
    moves(g.source, from, to, [&](const BandMove& m) {
      const auto steps = static_cast<uint32_t>(std::lround(2.0f * std::fabs(m.db)));  // (half a dB is not seen)
      if (steps != 0) out = out * 16777619u + (m.band.value * 131u ^ steps);
    });
  }
  return out;
}

float EqMarks::worked(const Group& g, double tick0, double tick1) const {
  float out = 0.0f;
  if (motion_ == nullptr || g.eq == nullptr) return out;
  moves(g.source, tick0, tick1, [&](const BandMove& m) {
    for (size_t i = 0; i < g.bands.size(); ++i)
      if (g.eq->eq().bands[g.bands[i]].id == m.band && std::fabs(g.most[i]) >= kFlatDb) out = std::max(out, m.db / g.most[i]);
  });
  return std::clamp(out, 0.0f, 1.0f);
}

// ---- a column ------------------------------------------------------------------------------------------------------------------

// How much of its dB is left at every row, 0 … 1.
uint32_t EqMarks::read(const Group& g, double tick, float* rows, float most) const {
  if (!g.still && (tick < g.span.from || tick > g.span.to)) {
    std::fill_n(rows, kRows, 0.0f);
    return 1;
  }
  const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(most);
  uint32_t cells = 0;
  if (g.erased != nullptr)
    if (const ErasedAt& at = erasedAt(*g.erased, tick, cells); std::any_of(g.bands.begin(), g.bands.end(), [&](uint32_t b) { return at.touches(g.eq->eq().bands[b]); })) {
      alignas(32) std::array<float, kRows> is, left;
      std::fill_n(rows, kRows, 0.0f);
      const __m256 share = _mm256_set1_ps(1.0f / g.db);
      for (const uint32_t b : g.bands) {
        at.of(g.eq->eq().bands[b], g.eq->sampleRate(), is.data(), left.data());
        for (uint32_t r = 0; r < kRows; r += 8) _mm256_store_ps(rows + r, _mm256_fmadd_ps(share, _mm256_load_ps(left.data() + r), _mm256_load_ps(rows + r)));
      }
      for (uint32_t r = 0; r < kRows; r += 8) _mm256_store_ps(rows + r, _mm256_min_ps(one, _mm256_max_ps(zero, _mm256_load_ps(rows + r))));
      return cells + kErasedReadCells * static_cast<uint32_t>(g.bands.size());
    }
  if (g.growing != nullptr) powerOf(g.growing->mask, tick, rows);
  else {
    std::fill_n(rows, kRows, 1.0f);
    for (const uint32_t b : g.bands) timesBand(g.eq->eq().bands[b], tick, g.eq->sampleRate(), rows);
  }
  // (A mask is a boost, whatever its sign.)
  const __m256 per = _mm256_set1_ps(3.01029996f / (g.growing != nullptr ? std::fabs(g.db) : g.db)), least = _mm256_set1_ps(1e-12f);
  for (uint32_t r = 0; r < kRows; r += 8)
    _mm256_store_ps(rows + r, _mm256_min_ps(one, _mm256_max_ps(zero, _mm256_mul_ps(per, fastLog2(_mm256_max_ps(least, _mm256_load_ps(rows + r)))))));
  return cells + kReadCells * std::max(1u, static_cast<uint32_t>(g.bands.size()));
}

const ErasedAt& EqMarks::erasedAt(const GrowingStroke& eraser, double tick, uint32_t& cells) const {
  for (const std::optional<ErasedAt>& at : erasedAt_)
    if (at && at->is(eraser, tick)) return *at;
  cells += kErasedColumnCells;
  erasedLast_ ^= 1;
  return erasedAt_[erasedLast_].emplace(eraser, tick);
}

bool EqMarks::between(Group& g, double from, double to, Between& out, uint32_t& cells) const {
  if (g.erased == nullptr || from < g.span.from || to > g.span.to || g.span.to - g.span.from < 3.0 * (to - from)) return false;
  const double grid = erasedGrid(*g.erased, to - from);
  if (grid == 0.0) return false;
  if (g.looks.empty()) g.looks = AlignedBuffer<float>(2 * size_t{kRows});
  if (g.looksSteps != g.erased->painted.size()) g.looksAt = {-1.0, -1.0}, g.looksSteps = g.erased->painted.size();
  const double at = 0.5 * (from + to) / grid, first = std::floor(at) * grid;
  const auto rowsAt = [&](double t, double other) {
    size_t i = g.looksAt[0] == t ? 0 : 1;
    if (g.looksAt[i] != t) {
      i = g.looksAt[0] == other ? 1 : 0;
      cells += read(g, std::clamp(t, g.span.from, g.span.to), g.looks.data() + i * kRows, std::numeric_limits<float>::max());
      g.looksAt[i] = t;
    }
    return g.looks.data() + i * kRows;
  };
  out.a = rowsAt(first, first + grid), out.b = rowsAt(first + grid, first), out.share = static_cast<float>(at - std::floor(at));
  return true;
}

// (An outline is where half of its dB are left: what is taken off a bell's skirts does not move it, doc::eraseBell.)
bool EqMarks::reached(const Group& g, const std::vector<ErasedAt>& looks) noexcept {
  if (looks.empty()) return true;
  const double apart = looks.size() > 1 ? looks[1].tick() - looks[0].tick() : 0.0;
  return std::any_of(looks.begin(), looks.end(), [&](const ErasedAt& at) {
    return at.any() && at.tick() > g.span.from - apart && at.tick() < g.span.to + apart && std::any_of(g.bands.begin(), g.bands.end(), [&](uint32_t b) {
      const doc::PaintBand& band = g.eq->eq().bands[b];
      return at.touches(band, 0.5 * doc::kErasedCore * std::fabs(band.gain.at(at.tick())));
    });
  });
}

// g.rows: as they are at `tick`, where a column begins. The one before it ended there, most often.
uint32_t EqMarks::edgeAt(Group& g, double tick, float most) const {
  if (g.rows.empty()) g.rows = AlignedBuffer<float>(kRows), g.edge = -1.0;
  if (g.edge == tick && g.edgeMost == most && g.edgeSteps == paintedOf(g)) return 0;
  return read(g, tick, g.rows.data(), most);
}
void EqMarks::leaveEdge(Group& g, double tick, float most, const float* rows) const {
  std::copy_n(rows, kRows, g.rows.data());
  g.edge = tick, g.edgeMost = most, g.edgeSteps = paintedOf(g);
}
size_t EqMarks::paintedOf(const Group& g) noexcept { return g.growing != nullptr ? g.growing->painted.size() : g.erased != nullptr ? g.erased->painted.size() : 0; }

uint32_t EqMarks::readStill() {
  if (stillRead_) return 0;
  uint32_t cells = 0;
  stillRead_ = true;
  if (stillDb_.empty()) stillDb_ = AlignedBuffer<float>(kRows), stillShare_ = AlignedBuffer<float>(kRows);
  std::fill_n(stillDb_.data(), kRows, 0.0f), std::fill_n(stillShare_.data(), kRows, 0.0f);
  alignas(32) std::array<float, kRows> rows;
  for (const Group& g : groups_) {
    if (!g.still || g.dynamic) continue;
    cells += read(g, 0.0, rows.data());
    for (uint32_t r = 0; r < kRows; ++r) stillDb_[r] += g.db * rows[r], stillShare_[r] = std::max(stillShare_[r], rows[r]);
  }
  return cells;
}

// No edge and no line of its own: as much of its colour as the band does there, of its own most and of all there could be. All that act
// at a place count together: twice 3 dB look like 6 dB, a cut and a boost that cancel each other like nothing.
uint32_t EqMarks::cloud(double tick0, double tick1, uint32_t* texels, uint32_t* layer, bool& laid) {
  if (sheet_.size() < 11 * size_t{kRows}) sheet_ = AlignedBuffer<float>(11 * size_t{kRows});
  uint32_t cells = readStill();
  float *const db = sheet_.data(), *const share = db + kRows, *const may = share + kRows, *const mayShare = may + kRows;
  float *const a = mayShare + kRows, *const b = a + kRows, *const mid = b + kRows;
  float *const lines = mid + kRows, *const mayLines = lines + kRows;  // (what of `db` and `may` is of lines)
  float *const own = mayLines + kRows, *const mayOwn = own + kRows;   // (`share` and `mayShare` of the strokes)
  std::copy_n(stillDb_.data(), kRows, db), std::copy_n(stillShare_.data(), kRows, share), std::copy_n(stillDb_.data(), kRows, lines);
  std::fill_n(may, 2 * size_t{kRows}, 0.0f), std::fill_n(mayLines, 3 * size_t{kRows}, 0.0f);
  bool any = std::any_of(groups_.begin(), groups_.end(), [](const Group& g) { return g.still && !g.dynamic; }), grain = false;
  for (Group& g : groups_) {
    if (g.still && !g.dynamic) continue;
    const double from = g.time.lane(tick0), to = g.time.lane(tick1);
    if (!g.span.overlaps(from, to)) continue;
    any = true, laid = laid || !g.still;
    const float did = g.dynamic ? worked(g, from, to) : 1.0f;
    const float* first = a;
    Between looks;
    const bool two = between(g, from, to, looks, cells);
    if (two) first = looks.a;
    else if (g.still) cells += read(g, from, a, kOverdone);
    else cells += edgeAt(g, from, kOverdone), cells += read(g, to, b, kOverdone), first = g.rows.data();
    const bool brief = !g.still && g.span.to - g.span.from < 3.0 * (to - from);
    if (brief) cells += read(g, 0.5 * (std::max(g.span.from, from) + std::min(g.span.to, to)), mid, kOverdone);
    const __m256 way = _mm256_set1_ps(looks.share), top = _mm256_set1_ps(kOverdone);
    const __m256 half = _mm256_set1_ps(0.5f), most = _mm256_set1_ps(g.db), one = _mm256_set1_ps(1.0f), is = _mm256_set1_ps(did), isNot = _mm256_set1_ps(1.0f - did);
    const bool pass = !g.still && g.growing == nullptr && !g.bands.empty() && !doc::bandTypeHasGain(g.eq->eq().bands[g.bands.front()].type);
    const __m256 gone = _mm256_set1_ps(kGone), perGone = _mm256_set1_ps(1.0f / (kGone - 1.0f)), goneLeft = _mm256_set1_ps(kGoneLeft);
    for (uint32_t r = 0; r < kRows; r += 8) {
      __m256 s = _mm256_load_ps(first + r);
      if (two) s = _mm256_min_ps(top, _mm256_fmadd_ps(_mm256_sub_ps(_mm256_load_ps(looks.b + r), s), way, s));
      else if (!g.still) s = _mm256_mul_ps(half, _mm256_add_ps(s, _mm256_load_ps(b + r)));
      if (brief) s = _mm256_max_ps(s, _mm256_load_ps(mid + r));
      const __m256 full = _mm256_mul_ps(s, most);
      __m256 part = _mm256_min_ps(s, one);
      if (pass) part = _mm256_mul_ps(part, _mm256_max_ps(goneLeft, _mm256_min_ps(one, _mm256_mul_ps(perGone, _mm256_sub_ps(gone, s)))));
      if (did > 0.0f) {
        _mm256_store_ps(db + r, _mm256_fmadd_ps(full, is, _mm256_load_ps(db + r)));
        if (g.still) _mm256_store_ps(lines + r, _mm256_fmadd_ps(full, is, _mm256_load_ps(lines + r)));
        _mm256_store_ps(share + r, _mm256_max_ps(part, _mm256_load_ps(share + r)));
        if (!g.still) _mm256_store_ps(own + r, _mm256_max_ps(part, _mm256_load_ps(own + r)));
      }
      if (did < 1.0f) {
        _mm256_store_ps(may + r, _mm256_fmadd_ps(full, isNot, _mm256_load_ps(may + r)));
        if (g.still) _mm256_store_ps(mayLines + r, _mm256_fmadd_ps(full, isNot, _mm256_load_ps(mayLines + r)));
        _mm256_store_ps(mayShare + r, _mm256_max_ps(part, _mm256_load_ps(mayShare + r)));
        if (!g.still) _mm256_store_ps(mayOwn + r, _mm256_max_ps(part, _mm256_load_ps(mayOwn + r)));
      }
    }
    grain = grain || did < 1.0f;
    if (!g.still && !two) leaveEdge(g, to, kOverdone, b);
  }
  if (!any) return cells + 1;

  const __m256 magnitude = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF)), one = _mm256_set1_ps(1.0f), ofLine = _mm256_set1_ps(kLine0), tiny = _mm256_set1_ps(1e-6f), least = _mm256_set1_ps(0.002f);
  const __m256 most = _mm256_set1_ps(kInkMost);
  const Ink ink;
  // (cloudOf(): of the dB that are there and the share they are of theirs, that is, of the dB in their middle; `line`: the lines' part of the dB)
  const auto strong = [&](__m256 share, __m256 db, __m256 line) {
    const __m256 ofLines = _mm256_and_ps(line, magnitude), ofStrokes = _mm256_and_ps(_mm256_sub_ps(db, line), magnitude);
    const __m256 weight = _mm256_div_ps(_mm256_fmadd_ps(ofLine, ofLines, ofStrokes), _mm256_max_ps(_mm256_add_ps(ofLines, ofStrokes), tiny));
    return _mm256_mul_ps(weight, wayOf(share, db, kCloudDb, kCloudPower));
  };
  const auto node = static_cast<uint32_t>(static_cast<int64_t>(std::llround(tick0 / (tick1 - tick0))));
  std::array<float, kGrainEvery> stripe;
  if (grain)
    for (uint32_t k = 0; k < kGrainEvery; ++k) stripe[k] = 0.5f + 0.5f * std::cos(6.2831853f * static_cast<float>(k) / static_cast<float>(kGrainEvery));
  for (uint32_t r = 0; r < kRows; r += 8) {
    const __m256 d = _mm256_load_ps(db + r);
    __m256 alpha = strong(_mm256_load_ps(share + r), d, _mm256_load_ps(lines + r)), sign = d;
    // (the strokes' alone: a line under them does not say how much they are)
    const __m256 of = _mm256_sub_ps(d, _mm256_load_ps(lines + r));
    __m256 inks = laid ? _mm256_mul_ps(most, wayOf(_mm256_load_ps(own + r), of, kInkDb, kInkPower)) : _mm256_setzero_ps(), inkSign = of;
    if (grain) {
      const __m256 m = _mm256_load_ps(may + r);
      alignas(32) std::array<float, 8> on;
      for (uint32_t k = 0; k < 8; ++k) on[k] = stripe[(r + k + kGrainSlope * node) % kGrainEvery];
      const auto striped = [&](float gap, float full) { return _mm256_fmadd_ps(_mm256_set1_ps(full - gap), _mm256_load_ps(on.data()), _mm256_set1_ps(gap)); };
      const __m256 h = _mm256_mul_ps(striped(kGrainGap, kGrain), strong(_mm256_load_ps(mayShare + r), m, _mm256_load_ps(mayLines + r)));
      sign = _mm256_blendv_ps(d, m, _mm256_cmp_ps(h, alpha, _CMP_GT_OQ));
      alpha = _mm256_fmadd_ps(h, _mm256_sub_ps(one, alpha), alpha);
      if (laid) {
        const __m256 mayOf = _mm256_sub_ps(m, _mm256_load_ps(mayLines + r)), x = _mm256_mul_ps(_mm256_mul_ps(striped(kInkGap, 1.0f), most), wayOf(_mm256_load_ps(mayOwn + r), mayOf, kInkDb, kInkPower));
        inkSign = _mm256_blendv_ps(of, mayOf, _mm256_cmp_ps(x, inks, _CMP_GT_OQ));
        inks = _mm256_fmadd_ps(x, _mm256_sub_ps(one, inks), inks);
      }
    }
    __m256i* const at = reinterpret_cast<__m256i*>(texels + r);
    const __m256i was = _mm256_loadu_si256(at);
    const bool some = _mm256_movemask_ps(_mm256_cmp_ps(alpha, least, _CMP_GT_OQ)) != 0;
    const __m256i now = some ? ink(was, alpha, sign) : was;
    if (some) _mm256_storeu_si256(at, now);
    if (laid) _mm256_storeu_si256(reinterpret_cast<__m256i*>(layer + r), ink.over(was, now, inks, inkSign));
  }
  return cells + kColumnCells;
}

uint32_t EqMarks::over(double tick0, double tick1, uint32_t* texels, uint32_t* layer, bool& laid) {
  laid = false;
  if (what_.look == MarkLook::Contours) return 0;
  if (what_.look != MarkLook::Outline) return cloud(tick0, tick1, texels, layer, laid);
  if (still_.empty()) still_ = AlignedBuffer<float>(kRows);
  if (sheet_.size() < 4 * size_t{kRows}) sheet_ = AlignedBuffer<float>(4 * size_t{kRows});
  uint32_t cells = 0;
  float *const tint = sheet_.data(), *const next = tint + kRows, *const mid = next + kRows, *const inks = mid + kRows;

  // A group's rows at the column's two ends (a, b) into a column of tints, a stroke's into `inks` too. `fill`: of a dynamic one.
  // `share` of the way from a to b, held to 1: they are the looks beside the column (between()).
  const auto lay = [&](const Group& g, const float* a, const float* b, const float* more, float* to, const Fill* fill, const float* share = nullptr) {
    const __m256 way = _mm256_set1_ps(share != nullptr ? *share : 0.0f), full = _mm256_set1_ps(1.0f);
    const __m256 sign = _mm256_set1_ps(g.db < 0.0f ? -0.0f : 0.0f), half = _mm256_set1_ps(0.5f), least = _mm256_set1_ps(kLeast);
    const float deep = std::sqrt(std::min(1.0f, std::fabs(g.db) / 24.0f));
    const __m256 strong = _mm256_set1_ps(kTint0 + (kTint1 - kTint0) * deep), strongInk = _mm256_set1_ps(kInk0 + (kInk1 - kInk0) * deep);
    for (uint32_t r = 0; r < kRows; r += 8) {
      const __m256 x = _mm256_load_ps(a + r), y = _mm256_load_ps(b + r);
      __m256 s = share != nullptr ? _mm256_min_ps(full, _mm256_fmadd_ps(_mm256_sub_ps(y, x), way, x)) : _mm256_mul_ps(half, _mm256_add_ps(x, y));
      if (more != nullptr) s = _mm256_max_ps(s, _mm256_load_ps(more + r));
      s = _mm256_and_ps(s, _mm256_cmp_ps(s, least, _CMP_GT_OQ));
      if (fill != nullptr) s = _mm256_mul_ps(s, (*fill)(s));
      put(to, r, _mm256_mul_ps(strong, s), sign);
      if (!g.still) put(inks, r, _mm256_mul_ps(strongInk, s), sign);
    }
  };

  if (!stillRead_) {
    stillRead_ = true, stillAny_ = false;
    std::fill_n(still_.data(), kRows, 0.0f);
    for (Group& g : groups_) {
      if (!g.still) continue;
      if (g.rows.empty()) g.rows = AlignedBuffer<float>(kRows), cells += read(g, 0.0, g.rows.data());
      if (g.dynamic) continue;
      lay(g, g.rows.data(), g.rows.data(), nullptr, still_.data(), nullptr);
      stillAny_ = true;
    }
  }
  bool any = stillAny_;
  std::copy_n(still_.data(), kRows, tint);
  for (Group& g : groups_) {
    if (g.still && !g.dynamic) continue;
    const double from = g.time.lane(tick0), to = g.time.lane(tick1);
    if (!g.span.overlaps(from, to)) continue;
    any = true;
    const Fill filled(g.dynamic ? worked(g, from, to) : 0.0f), *const fill = g.dynamic ? &filled : nullptr;
    if (g.still) {
      lay(g, g.rows.data(), g.rows.data(), nullptr, tint, fill);
      continue;
    }
    if (!std::exchange(laid, true)) std::fill_n(inks, kRows, 0.0f);
    if (Between looks; between(g, from, to, looks, cells)) {
      lay(g, looks.a, looks.b, nullptr, tint, fill, &looks.share);
      continue;
    }
    cells += edgeAt(g, from, 1.0f);
    cells += read(g, to, next);
    // Shorter than a column or two: what it does between its ends.
    const bool brief = g.span.to - g.span.from < 3.0 * (to - from);
    if (brief) cells += read(g, 0.5 * (std::max(g.span.from, from) + std::min(g.span.to, to)), mid);
    lay(g, g.rows.data(), next, brief ? mid : nullptr, tint, fill);
    leaveEdge(g, to, 1.0f, next);
  }
  if (!any) return cells + 1;

  const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f);
  const __m256 magnitude = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
  const Ink ink;
  for (uint32_t r = 0; r < kRows; r += 8) {
    const __m256 t = _mm256_load_ps(tint + r), strong = _mm256_and_ps(t, magnitude);
    if (_mm256_movemask_ps(_mm256_cmp_ps(strong, zero, _CMP_GT_OQ)) == 0) {
      if (laid) std::fill_n(layer + r, 8, 0u);
      continue;
    }
    __m256i* const at = reinterpret_cast<__m256i*>(texels + r);
    const __m256i was = _mm256_loadu_si256(at), now = ink(was, _mm256_min_ps(one, strong), t);
    _mm256_storeu_si256(at, now);
    if (!laid) continue;
    const __m256 i = _mm256_load_ps(inks + r);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(layer + r), ink.over(was, now, _mm256_min_ps(one, _mm256_and_ps(i, magnitude)), i));
  }
  return cells + kColumnCells;
}

void EqMarks::land(double tick0, double tick1, const OnLand& out) {
  std::fill(out.coat.begin(), out.coat.end(), 0.0f), std::fill(out.field.begin(), out.field.end(), 0.0f);
  std::fill(out.broken.begin(), out.broken.end(), uint8_t{0});
  const bool soft = what_.look != MarkLook::Outline;
  alignas(32) std::array<float, kRows> rows;
  const size_t cells = out.field.size(), per = kRows / cells;
  const auto middle = [&](size_t c) { return c * per + per / 2; };
  std::array<float, kRows> share, lines{};  // Cloud: the most any one has of its own there, the lines' part of the dB (`field`: those of them all, till the end)
  if (soft) {
    if (groups_.empty()) return;
    (void)readStill();
    for (size_t c = 0; c < cells; ++c) out.field[c] = lines[c] = stillDb_[middle(c)], share[c] = stillShare_[middle(c)];
  }
  for (const bool dynamic : {false, true}) {  // (whose lines a part has: what is there all the time goes before what may be)
    if (dynamic && !dynamic_) break;
    for (Group& g : groups_) {
      if (g.dynamic != dynamic || (soft && g.still && !dynamic)) continue;
      const double start = g.time.lane(tick0), end = g.time.lane(tick1);
      if (!g.span.overlaps(start, end)) continue;
      const float* from = rows.data();
      if (g.still) {
        if (g.rows.empty()) g.rows = AlignedBuffer<float>(kRows), (void)read(g, 0.0, g.rows.data());
        from = g.rows.data();
      } else {
        (void)read(g, 0.5 * (std::max(g.span.from, start) + std::min(g.span.to, end)), rows.data(), soft ? kOverdone : 1.0f);
      }
      const float did = dynamic ? worked(g, start, end) : 1.0f;
      if (soft) {  // (a dynamic one that did nothing has half its colour here: the stripes are in the picture)
        const float much = 0.5f + 0.5f * did;
        for (size_t c = 0; c < cells; ++c) {
          const float db = much * g.db * from[middle(c)];
          out.field[c] += db, lines[c] += g.still ? db : 0.0f, share[c] = std::max(share[c], std::min(1.0f, from[middle(c)]));
        }
        continue;
      }
      const Fill fill(did);
      const float sign = g.db < 0.0f ? -1.0f : 1.0f;
      for (size_t c = 0; c < cells; ++c) {
        const float level = *std::max_element(from + c * per, from + (c + 1) * per);
        if (const float most = (dynamic ? std::min(1.0f, fill(level)) : 1.0f) * std::sqrt(level); level > kLeast && most > std::fabs(out.coat[c])) out.coat[c] = sign * most;
        if (const float half = from[middle(c)]; half > std::fabs(out.field[c])) out.field[c] = sign * half, out.broken[c] = dynamic ? 1 : 0;
      }
    }
  }
  if (!soft) return;
  for (size_t c = 0; c < cells; ++c) {
    const float db = out.field[c], ofLines = std::fabs(lines[c]), ofStrokes = std::fabs(db - lines[c]);
    const float weight = (kLine0 * ofLines + ofStrokes) / std::max(1e-6f, ofLines + ofStrokes), a = share[c] > 1e-3f ? weight * cloudOf(static_cast<double>(share[c]), static_cast<double>(std::fabs(db) / share[c])) : 0.0f;
    out.field[c] = std::copysign(kOnLand * a * (1.0f - a), db);
  }
}

// ---- the outlines ------------------------------------------------------------------------------------------------------------

// Where one is looked at: at every point of its lanes and between them, all along the span; `from`, `to`: the first and the last of them.
std::vector<double> EqMarks::looks(const Group& g, double& from, double& to) const {
  std::vector<double> at;
  constexpr auto kColumn = static_cast<double>(dsp::PrintStore::kColumnTicks);
  from = g.span.from, to = g.span.to;
  if (g.growing == nullptr) {
    double first = to, last = from;
    for (const uint32_t b : g.bands) {
      const doc::PaintBand& band = g.eq->eq().bands[b];
      for (const doc::PaintParam* p : {&band.frequency, &band.q, &band.gain})
        if (p->lane)
          for (const doc::Breakpoint& k : p->lane->points) {
            const auto t = static_cast<double>(k.tick);
            first = std::min(first, t), last = std::max(last, t);
            if (t > g.span.from && t < g.span.to) at.push_back(t);
          }
    }
    if (std::isinf(from)) from = std::max(0.0, std::min(first, last));  // (before its first point it is as at that)
    if (std::isinf(to)) to = std::max(from + kColumn, last);
  }
  if (g.erased != nullptr)  // (where the eraser is, as often as its mask has something to say)
    for (double t = std::max(from, g.erased->mask.from()), n = std::max(4.0 * g.erased->mask.step(), 0.5 * kColumn), end = std::min(to, g.erased->mask.to()); t < end; t += n) at.push_back(t);
  at.push_back(from), at.push_back(to);
  std::sort(at.begin(), at.end());
  at.erase(std::unique(at.begin(), at.end(), [](double a, double b) { return b - a < 1.0; }), at.end());
  const double step = std::max(0.5 * kColumn, (to - from) / (g.growing != nullptr ? kGrowingLooks : kLooks));
  std::vector<double> all;
  for (size_t i = 0; i < at.size(); ++i) {
    if (i > 0)
      for (int k = 1, n = static_cast<int>(std::min(256.0, std::ceil((at[i] - at[i - 1]) / step))); k < n; ++k) all.push_back(at[i - 1] + (at[i] - at[i - 1]) * k / n);
    all.push_back(at[i]);
  }
  if (all.size() > kMostLooks) {
    for (size_t i = 0; i < kMostLooks; ++i) all[i] = all[i * (all.size() - 1) / (kMostLooks - 1)];
    all.resize(kMostLooks);
  }
  return all;
}

void EqMarks::trace(Group& g) const {
  g.traced = true;
  double from = 0.0, to = 0.0;
  const std::vector<double> all = looks(g, from, to);
  traceOutline(all, [&](double t, float* rows) { (void)read(g, t, rows); }, g.outline);
  // One without an end goes on as it is at its last point; so does its beginning.
  constexpr double kEver = 1e15;
  for (OutlinePath& p : g.outline) {
    if (std::isinf(g.span.to))
      for (OutlinePoint& q : p)
        if (q.tick >= to - 1.0) q.tick = kEver;
    if (std::isinf(g.span.from) && from > 0.0)
      for (OutlinePoint& q : p)
        if (q.tick <= from + 1.0) q.tick = -1.0;
  }
}

void EqMarks::trace(Hills& h) {
  h.traced = true;
  std::vector<double> at;
  bool ever = false, always = false;
  for (const uint32_t i : h.of) {
    const Group& g = groups_[i];
    double from = 0.0, to = 0.0;
    for (const double t : looks(g, from, to)) at.push_back(g.time.heard(t));
    at.push_back(g.time.heard(from) - 1.0);  // (what begins at once has a wall there)
    always = always || (std::isinf(g.span.from) && from > 0.0);
    if (std::isinf(g.span.to)) ever = true;
    else at.push_back(g.time.heard(to) + 1.0);
  }
  std::sort(at.begin(), at.end());
  at.erase(std::unique(at.begin(), at.end(), [](double a, double b) { return b - a < 0.75; }), at.end());
  if (at.size() > kMostLooks) {
    for (size_t i = 0; i < kMostLooks; ++i) at[i] = at[i * (at.size() - 1) / (kMostLooks - 1)];
    at.resize(kMostLooks);
  }
  alignas(32) std::array<float, kRows> rows;
  traceHeights(at, [&](double t, float* out) {
    std::fill_n(out, kRows, 0.0f);
    for (const uint32_t i : h.of) {
      const Group& g = groups_[i];
      const double lane = g.time.lane(t);
      if (lane < g.span.from || lane > g.span.to) continue;  // (a landscape can be the whole song: at one place there are a few of its strokes)
      (void)read(g, lane, rows.data(), kOverdone);
      for (uint32_t r = 0; r < kRows; ++r) out[r] += g.db * rows[r];
    }
  }, contourLevels, h.lines);
  // (One without an end goes on as it is at its last point; so does its beginning.)
  if (ever || always)
    for (Contour& c : h.lines)
      for (OutlinePoint& q : c.path)
        if (ever && q.tick >= at.back() - 1.0) q.tick = 1e15;
        else if (always && q.tick <= at.front() + 2.0) q.tick = -1.0;
}

void EqMarks::contours(double tick0, double tick1, const std::function<void(const Outline&)>& f) {
  const auto draw = [&](std::span<const OutlinePoint> p, float level, bool dynamic) {
    const bool index = indexLine(level);
    f({p, ui::withAlpha(level < 0.0f ? kMarkCut : kMarkBoost, index ? kIndexLine : faintLine(level) ? kFaintLine : kLine), dynamic, index ? kIndexWidth : kLineWidth});
  };
  for (Hills& h : hills_) {
    if (h.span.to < tick0 || h.span.from > tick1) continue;
    if (!h.traced) trace(h);
    for (const Contour& c : h.lines) clipPath(c.path, tick0, tick1, cut_, [&](std::span<const OutlinePoint> p) { draw(p, c.level, h.dynamic); });
  }
  // The EQ lines by themselves, straight through: one landscape of them and the strokes is a tangle.
  const auto straight = [&](const float* db, bool dynamic) {
    const auto [low, high] = std::minmax_element(db, db + kRows);
    for (const float sign : {1.0f, -1.0f}) {
      across_.clear();
      if (const float most = sign > 0.0f ? *high : -*low; most > 0.05f) lineLevels(most, across_);
      for (const float level : across_)
        for (uint32_t r = 1; r < kRows; ++r) {
          const float a = sign * db[r - 1], b = sign * db[r];
          if ((a > level) == (b > level)) continue;
          const float row = static_cast<float>(r) - 0.5f + (level - a) / (b - a);
          const OutlinePoint ends[2] = {{tick0, row}, {tick1, row}};
          draw(ends, sign * level, dynamic);
        }
    }
  };
  (void)readStill();
  straight(stillDb_.data(), false);
  alignas(32) std::array<float, kRows> rows;
  for (const Group& g : groups_) {
    if (!g.still || !g.dynamic) continue;
    (void)read(g, 0.0, rows.data());
    for (float& v : rows) v *= g.db;
    straight(rows.data(), true);
  }
}

void EqMarks::outlines(double tick0, double tick1, const std::function<void(const Outline&)>& f) {
  if (what_.look == MarkLook::Contours) return contours(tick0, tick1, f);
  if (what_.look != MarkLook::Outline) return;
  for (Group& g : groups_) {
    const double from = g.time.lane(tick0), to = g.time.lane(tick1);
    if (!g.span.overlaps(from, to)) continue;
    const ui::Rgba colour = ui::withAlpha(g.db < 0.0f ? kMarkCut : kMarkBoost, kMarkInk);
    if (g.still) {
      if (g.rows.empty()) g.rows = AlignedBuffer<float>(kRows), (void)read(g, 0.0, g.rows.data());
      crossings(g.rows.data(), across_);
      for (const float row : across_) {
        const OutlinePoint ends[2] = {{tick0, row}, {tick1, row}};
        f({ends, colour, g.dynamic});
      }
      continue;
    }
    outline(g, from, to, colour, f);
  }
}

// (from, to: its lanes')
void EqMarks::outline(Group& g, double from, double to, ui::Rgba colour, const std::function<void(const Outline&)>& f) {
  if (!g.traced) trace(g);
  for (const OutlinePath& p : g.outline)
    clipPath(p, from, to, cut_, [&](std::span<const OutlinePoint>) {  // (what it hands over is in cut_)
      if (!g.time.none())
        for (OutlinePoint& q : cut_) q.tick = g.time.heard(q.tick);
      f({cut_, colour, g.dynamic});
    });
}

void EqMarks::outlineOf(doc::DeviceId band, double from, double tick0, double tick1, const std::function<void(const Outline&)>& f) {
  for (Group& g : groups_) {
    if (g.eq == nullptr || g.still || g.span.from != from) continue;
    if (std::none_of(g.bands.begin(), g.bands.end(), [&](uint32_t b) { return g.eq->eq().bands[b].id == band; })) continue;
    const double a = g.time.lane(tick0), b = g.time.lane(tick1);
    if (g.span.overlaps(a, b)) outline(g, a, b, ui::rgba(255, 255, 255), f);
  }
}

float EqMarks::at(double tick, uint32_t row) {
  alignas(32) std::array<float, kRows> rows;
  float out = 0.0f;
  for (const Group& g : groups_) {
    const double lane = g.time.lane(tick);
    if (!g.still && !g.span.overlaps(lane, lane + 1.0)) continue;
    (void)read(g, lane, rows.data());
    out = std::max(out, rows[row]);
  }
  return out;
}

}  // namespace pq::views::visualizer
