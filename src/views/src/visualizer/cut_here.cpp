#include "cut_here.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "eq_lines.h"
#include "tool_strip.h"

namespace pq::views::visualizer {

namespace {

// Two bells that a listener would call the same place: each one's middle well inside the other, neither twice as wide.
bool alike(double hz, double octaves, double atHz, double atOctaves) noexcept {
  return std::fabs(std::log2(hz / atHz)) <= 0.5 * std::min(octaves, atOctaves) && octaves <= 2.0 * atOctaves && atOctaves <= 2.0 * octaves;
}

double widthIn(double octaves) noexcept { return std::clamp(octaves, PaintSettings::kMinWidth, PaintSettings::kMaxWidth); }

double deeper(double db) noexcept { return std::max(db - kCutStepDb, -kMostCutDb); }

double valueOf(const doc::PaintParam& p, double otherwise) noexcept { return p.block.valid() ? p.at(0.0) : otherwise; }

// Where the Threshold of a dynamic line goes when it is to take `db`: as much lower as a new line's would be (what somebody set by hand
// stays as far from that as it was).
double thresholdOf(const doc::PaintBand& b, const Loudness& loud, double db) noexcept {
  const double ratio = valueOf(b.ratio, doc::kBandRatio), is = valueOf(b.threshold, doc::kBandThresholdDb);
  return std::clamp(is + std::min(0.0, thresholdFor(loud, db, ratio) - thresholdFor(loud, b.gain.at(0.0), ratio)), doc::kBandThresholdMinDb, 0.0);
}

// What it takes of the loud moments (pq/dsp/band_dynamics.h).
double takes(const doc::PaintBand& b, const Loudness& loud, double db, double threshold) noexcept {
  const double ratio = valueOf(b.ratio, doc::kBandRatio);
  return std::min(-db, std::max(0.0, loud.loud - threshold) * (1.0 - 1.0 / std::max(1.0, ratio)));
}

}  // namespace

const doc::PaintBand* lineThere(const std::optional<doc::PaintEq>& eq, const CutPlace& at, bool dynamic) noexcept {
  const doc::PaintBand* out = nullptr;
  double best = 0.0;
  if (eq && eq->active)
    for (const doc::PaintBand& b : eq->bands) {
      if (!b.active || !b.still() || b.type != 4 || b.dynamic != dynamic || !b.hears.empty() || b.moved) continue;  // (4: a bell; hears: another sound tells it when)
      if (std::fabs(b.gain.at(0.0)) < PaintSettings::kMinDb) continue;  // (it does nothing: no line to anybody, EqLines::shown)
      const double hz = b.frequency.at(0.0), way = std::fabs(std::log2(hz / at.hz));
      if (!alike(hz, widthOfQ(b.q.at(0.0)), at.hz, widthIn(at.octaves)) || (out != nullptr && way >= best)) continue;
      out = &b, best = way;
    }
  return out;
}

const doc::PaintedStroke* strokeThere(std::span<const doc::PaintedStroke> strokes, const CutPlace& at) noexcept {
  const doc::PaintedStroke* out = nullptr;
  double best = 0.5;  // of all the time of both, how much they share
  for (const doc::PaintedStroke& s : strokes) {
    if (s.endless || s.parts.size() != 1 || s.parts[0].threshold) continue;
    if (!alike(s.parts[0].hz, widthOfQ(s.parts[0].q), at.hz, widthIn(at.octaves))) continue;
    const double from = static_cast<double>(s.from), to = static_cast<double>(s.to), fade = static_cast<double>(kCutFade);
    const double both = std::min(to, at.to + fade) - std::max(from, at.from - fade), either = std::max(to, at.to + fade) - std::min(from, at.from - fade);
    if (both > best * either) out = &s, best = both / either;
  }
  return out;
}

CutSize cutSize(const std::optional<doc::PaintEq>& eq, const CutPlace& at, Cut how, const std::optional<Loudness>& loud) {
  std::optional<double> is;
  if (how == Cut::Moment) {
    if (!eq || !eq->active) return {};
    const std::vector<doc::PaintedStroke> strokes = doc::paintedStrokes(*eq);
    if (const doc::PaintedStroke* s = strokeThere(strokes, at)) is = s->db();
  } else if (const doc::PaintBand* b = lineThere(eq, at, how == Cut::Loud)) {
    is = b->gain.at(0.0);
    if (how == Cut::Loud && loud && *is < 0.0 && *is > -kMostCutDb + 0.05) {
      const double db = deeper(*is);
      if (takes(*b, *loud, db, thresholdOf(*b, *loud, db)) < takes(*b, *loud, *is, valueOf(b->threshold, doc::kBandThresholdDb)) + 0.1) return {*is, CutSize::More::Steady};
    }
  }
  if (!is) return {};
  return {deeper(*is), *is > -kMostCutDb + 0.05 ? CutSize::More::Yes : CutSize::More::End};
}

doc::ops::EditResult cutHere(const doc::Project& p, doc::IdSource& ids, const doc::PaintTarget& target, const CutPlace& at, Cut how, const std::optional<Loudness>& loud) {
  const std::optional<doc::PaintEq> eq = doc::paintEq(p, target);
  const double hz = std::clamp(at.hz, doc::BrushMask::kLowHz, doc::BrushMask::kHighHz), q = qOfWidth(widthIn(at.octaves));
  if (how != Cut::Moment) {
    doc::ops::PaintBandEdit e;
    if (const doc::PaintBand* b = lineThere(eq, at, how == Cut::Loud)) {
      e.band = b->id, e.gainDb = deeper(b->gain.at(0.0));
      if (how == Cut::Loud && loud) e.thresholdDb = thresholdOf(*b, *loud, *e.gainDb);
      if (std::fabs(*e.gainDb) < PaintSettings::kMinDb) e = {}, e.band = b->id, e.remove = true;  // (a boost that is all taken back; a stroke's goes too, setStrokeDb)
    } else {
      e.hz = hz, e.q = q, e.gainDb = -kCutStepDb;
      if (how == Cut::Loud) e.dynamic = true, e.thresholdDb = loud ? thresholdFor(*loud, kCutStepDb, doc::kBandRatio) : doc::kBandThresholdDb;
    }
    return doc::ops::paintBands(p, ids, target, std::span(&e, 1), "Cut Here");
  }
  if (eq && eq->active) {
    const std::vector<doc::PaintedStroke> strokes = doc::paintedStrokes(*eq);
    if (const doc::PaintedStroke* s = strokeThere(strokes, at)) return doc::ops::setStrokeDb(p, ids, target, *s, deeper(s->db()));
  }
  // One bell that stands still: nothing has to be fitted. All of it is there from the moment's first tick to its last.
  const Ticks from = std::max<Ticks>(0, std::llround(at.from)), to = std::max(from + 1, static_cast<Ticks>(std::llround(at.to)));
  const auto gain = [](double db) { return static_cast<float>(doc::paintPosition(doc::BandRole::Gain, db)); };
  doc::BrushFit fit;
  fit.from = std::max<Ticks>(0, from - kCutFade), fit.to = to + kCutFade;
  doc::BrushTrack t;
  t.frequency = {{fit.from, static_cast<float>(doc::paintPosition(doc::BandRole::Frequency, hz)), 0.0f, {}}};
  t.q = {{fit.from, static_cast<float>(doc::paintPosition(doc::BandRole::Q, q)), 0.0f, {}}};
  t.gain = {{fit.from, doc::kStrokeRest, 0.0f, {}}, {from, gain(-kCutStepDb), 0.0f, {}}, {to, gain(-kCutStepDb), 0.0f, {}}, {fit.to, doc::kStrokeRest, 0.0f, {}}};
  fit.tracks.push_back(std::move(t));
  return doc::ops::paintStroke(p, ids, target, fit);
}

std::optional<std::pair<double, double>> momentOf(dsp::PrintStore& store, uint32_t source, double tick, double row, double least, double most) {
  using Store = dsp::PrintStore;
  constexpr auto kColumn = static_cast<double>(Store::kColumnTicks);
  constexpr auto kRowsAll = static_cast<int64_t>(dsp::SourceColumn::kRows);
  const auto c0 = static_cast<int64_t>(std::max(0.0, std::floor(least / kColumn))), c1 = std::max(c0 + 1, static_cast<int64_t>(std::ceil(most / kColumn)));
  // A semitone or two around it: a voice that slides stays in, the partial beside it does not come in.
  const double hz = static_cast<double>(dsp::sourceRowHz(static_cast<float>(row)));
  const auto rowAt = [&](double f) { return std::clamp(static_cast<int64_t>(std::floor(dsp::sourceRowOf(static_cast<float>(f)))), int64_t{0}, kRowsAll - 1); };
  const int64_t r0 = rowAt(hz * std::exp2(-1.0 / 12.0)), r1 = rowAt(hz * std::exp2(1.0 / 12.0)) + 1;
  std::vector<uint8_t> levels(static_cast<size_t>(c1 - c0), uint8_t{0});
  const Store::View view = store.view(false);
  view.blocks(source, c0, c1, 0, [&](const Store::Block& b) {
    if (!b.cells) return;
    const int64_t each = Store::span(b.level);
    for (int64_t k = std::max<int64_t>(0, (c0 - b.column) / each); k < b.columns && b.column + k * each < c1; ++k) {
      uint8_t loudest = 0;
      for (int64_t r = r0; r < r1; ++r) loudest = std::max(loudest, b.levels[static_cast<size_t>(k * kRowsAll + r)]);
      for (int64_t c = std::max(c0, b.column + k * each); c < std::min(c1, b.column + (k + 1) * each); ++c) levels[static_cast<size_t>(c - c0)] = loudest;
    }
  });
  const auto n = static_cast<int64_t>(levels.size());
  int64_t here = std::clamp(static_cast<int64_t>(std::floor(tick / kColumn)) - c0, int64_t{0}, n - 1);
  constexpr int64_t kNear = 3;  // columns: the pointer is a hand's
  for (int64_t c = std::max<int64_t>(0, here - kNear), at = here; c <= std::min(n - 1, at + kNear); ++c)
    if (levels[static_cast<size_t>(c)] > levels[static_cast<size_t>(here)]) here = c;
  if (levels[static_cast<size_t>(here)] == 0) return std::nullopt;
  const float under = Store::levelDb(levels[static_cast<size_t>(here)]) - kMomentDb;
  const auto sounds = [&](int64_t c) { return c >= 0 && c < n && levels[static_cast<size_t>(c)] != 0 && Store::levelDb(levels[static_cast<size_t>(c)]) > under; };
  constexpr int64_t kHole = 3;  // so many columns without it are a flutter, no end
  const auto end = [&](int64_t step) {
    int64_t last = here;
    for (int64_t c = here + step; c >= 0 && c < n && std::abs(c - last) <= kHole; c += step)
      if (sounds(c)) last = c;
    return last;
  };
  const auto a = static_cast<double>(c0 + end(-1)) * kColumn, z = static_cast<double>(c0 + end(1) + 1) * kColumn;
  return std::pair{std::clamp(a, least, most), std::clamp(z, least, most)};
}

}  // namespace pq::views::visualizer
