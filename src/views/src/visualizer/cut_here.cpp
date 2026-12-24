#include "cut_here.h"

#include <algorithm>
#include <cmath>
#include <variant>
#include <vector>

#include "eq_lines.h"
#include "pq/document/edit_notes.h"
#include "tool_strip.h"

namespace pq::views::visualizer {

namespace {

// Two bells that a listener would call the same place: each one's middle well inside the other, neither twice as wide. `drawn`: with the same edges.
bool alike(double hz, double octaves, double atHz, double atOctaves, bool drawn) noexcept {
  const double off = drawn ? 0.1 : 0.5, wider = drawn ? 1.15 : 2.0;
  return std::fabs(std::log2(hz / atHz)) <= off * std::min(octaves, atOctaves) && octaves <= wider * atOctaves && atOctaves <= wider * octaves;
}

double widthIn(double octaves) noexcept { return std::clamp(octaves, PaintSettings::kMinWidth, PaintSettings::kMaxWidth); }

double deeper(double db) noexcept { return std::max(db - kCutStepDb, -kMostCutDb); }

double valueOf(const doc::PaintParam& p, double tick, double otherwise) noexcept { return p.block.valid() ? p.at(tick) : otherwise; }

// What is there already, a line or a stroke: its Gain, and of a dynamic one the rest of what it takes by.
struct Is {
  double db = 0.0, threshold = doc::kBandThresholdDb, ratio = doc::kBandRatio;
};
Is isOf(const doc::PaintBand& line) noexcept { return {line.gain.at(0.0), valueOf(line.threshold, 0.0, doc::kBandThresholdDb), valueOf(line.ratio, 0.0, doc::kBandRatio)}; }
Is isOf(const doc::PaintEq& eq, const doc::PaintedStroke& s) noexcept {
  Is out{s.db(), s.threshold().value_or(doc::kBandThresholdDb), doc::kBandRatio};
  for (const doc::PaintBand& b : eq.bands)
    if (b.id == s.parts[0].band) out.ratio = valueOf(b.ratio, 0.5 * static_cast<double>(s.from + s.to), doc::kBandRatio);
  return out;
}

// Where the Threshold of a dynamic one goes when it is to take `db`: as much lower as a new one's would be (what somebody set by hand
// stays as far from that as it was).
double thresholdOf(const Is& is, const Loudness& loud, double db) noexcept {
  return std::clamp(is.threshold + std::min(0.0, thresholdFor(loud, db, is.ratio) - thresholdFor(loud, is.db, is.ratio)), doc::kBandThresholdMinDb, 0.0);
}

// What it takes of the loud moments (pq/dsp/band_dynamics.h).
double takes(const Is& is, const Loudness& loud, double db, double threshold) noexcept {
  return std::min(-db, std::max(0.0, loud.loud - threshold) * (1.0 - 1.0 / std::max(1.0, is.ratio)));
}

CutSize sizeOf(const std::optional<Is>& is, const Loudness* loud) {
  if (!is) return {};
  if (!(is->db > -kMostCutDb + 0.05)) return {deeper(is->db), CutSize::More::End};
  const double db = deeper(is->db);
  if (loud != nullptr && is->db < 0.0 && takes(*is, *loud, db, thresholdOf(*is, *loud, db)) < takes(*is, *loud, is->db, is->threshold) + 0.1) return {is->db, CutSize::More::Steady};
  return {db};
}

const Loudness* loudOf(const CutLoudness& loud, size_t i) noexcept {
  if (i < loud.size() && loud[i]) return &*loud[i];
  for (const std::optional<Loudness>& l : loud)
    if (l) return &*l;
  return nullptr;
}

// How long it takes to get there before part `i`, and to go after it.
double fadeBefore(std::span<const CutPart> parts, size_t i) noexcept {
  const auto fade = static_cast<double>(kCutFade);
  return i == 0 ? fade : std::min(fade, std::floor(0.5 * (parts[i].from - parts[i - 1].to)));
}
double fadeAfter(std::span<const CutPart> parts, size_t i) noexcept { return i + 1 < parts.size() ? fadeBefore(parts, i + 1) : static_cast<double>(kCutFade); }

double hzIn(double hz) noexcept { return std::clamp(hz, doc::BrushMask::kLowHz, doc::BrushMask::kHighHz); }

doc::ops::Edit nothing() {
  doc::ops::Edit out;
  out.command = doc::Batch{"Cut Here", {}};
  return out;
}

// Part `i`: more of the stroke that is there, or a new one.
doc::ops::EditResult cutPart(const doc::Project& p, doc::IdSource& ids, const doc::PaintTarget& target, const CutPlace& at, size_t i, bool dynamic, const Loudness* loud) {
  if (const std::optional<doc::PaintEq> eq = doc::paintEq(p, target); eq && eq->active) {
    const std::vector<doc::PaintedStroke> strokes = doc::paintedStrokes(*eq);
    if (const doc::PaintedStroke* s = strokeThere(*eq, strokes, at, i, dynamic)) {
      const Is is = isOf(*eq, *s);
      const CutSize size = sizeOf(is, dynamic ? loud : nullptr);
      if (size.more != CutSize::More::Yes) return nothing();
      const double threshold = dynamic && loud != nullptr ? thresholdOf(is, *loud, size.db) : is.threshold;
      const bool lower = threshold < is.threshold - 0.005 && std::fabs(size.db) >= doc::kBrushLeastDb;
      return doc::ops::chainEdits(p, lower ? 2 : 1, [&](size_t step, const doc::Project& q) {
        return step == 0 ? doc::ops::setStrokeDb(q, ids, target, *s, size.db) : doc::ops::setStrokeThreshold(q, ids, target, *s, std::span(&threshold, 1));
      });
    }
  }
  // One bell that stands still: nothing has to be fitted. All of it is there from the part's first tick to its last.
  const CutPart& part = at.parts[i];
  const Ticks from = std::max<Ticks>(0, std::llround(part.from)), to = std::max(from + 1, static_cast<Ticks>(std::llround(part.to)));
  const auto gain = [](double db) { return static_cast<float>(doc::paintPosition(doc::BandRole::Gain, db)); };
  doc::BrushFit fit;
  fit.from = std::max<Ticks>(0, from - static_cast<Ticks>(fadeBefore(at.parts, i))), fit.to = to + static_cast<Ticks>(fadeAfter(at.parts, i));
  doc::BrushTrack t;
  t.frequency = {{fit.from, static_cast<float>(doc::paintPosition(doc::BandRole::Frequency, hzIn(part.hz))), 0.0f, {}}};
  t.q = {{fit.from, static_cast<float>(doc::paintPosition(doc::BandRole::Q, qOfWidth(widthIn(part.octaves)))), 0.0f, {}}};
  t.gain = {{fit.from, doc::kStrokeRest, 0.0f, {}}, {from, gain(-kCutStepDb), 0.0f, {}}, {to, gain(-kCutStepDb), 0.0f, {}}, {fit.to, doc::kStrokeRest, 0.0f, {}}};
  fit.tracks.push_back(std::move(t));
  const double threshold = loud != nullptr ? thresholdFor(*loud, kCutStepDb, doc::kBandRatio) : doc::kBandThresholdDb;
  return doc::ops::paintStroke(p, ids, target, fit, dynamic ? std::span(&threshold, 1) : std::span<const double>{});
}

}  // namespace

std::vector<CutPart> sectionOf(std::vector<CutPart> parts) {
  std::erase_if(parts, [](const CutPart& p) { return !(p.to > p.from); });
  std::sort(parts.begin(), parts.end(), [](const CutPart& a, const CutPart& b) { return a.from < b.from; });
  std::vector<CutPart> out;
  for (const CutPart& p : parts) {
    if (out.empty() || p.from - out.back().to >= static_cast<double>(kCutFade / 4)) {
      out.push_back(p);
      continue;
    }
    CutPart& o = out.back();
    const double lo = std::min(std::log2(o.hz) - 0.5 * o.octaves, std::log2(p.hz) - 0.5 * p.octaves), hi = std::max(std::log2(o.hz) + 0.5 * o.octaves, std::log2(p.hz) + 0.5 * p.octaves);
    o.to = std::max(o.to, p.to), o.hz = std::exp2(0.5 * (lo + hi)), o.octaves = hi - lo;
  }
  return out;
}

const doc::PaintBand* lineThere(const std::optional<doc::PaintEq>& eq, const CutPlace& at, bool dynamic) noexcept {
  const doc::PaintBand* out = nullptr;
  double best = 0.0;
  if (eq && eq->active)
    for (const doc::PaintBand& b : eq->bands) {
      if (!b.active || !b.still() || b.type != 4 || b.dynamic != dynamic || !b.hears.empty() || b.moved) continue;  // (4: a bell; hears: another sound tells it when)
      if (std::fabs(b.gain.at(0.0)) < PaintSettings::kMinDb) continue;  // (it does nothing: no line to anybody, EqLines::shown)
      const double hz = b.frequency.at(0.0), way = std::fabs(std::log2(hz / at.hz));
      if (!alike(hz, widthOfQ(b.q.at(0.0)), hzIn(at.hz), widthIn(at.octaves), at.drawn) || (out != nullptr && way >= best)) continue;
      out = &b, best = way;
    }
  return out;
}

const doc::PaintedStroke* strokeThere(const doc::PaintEq& eq, std::span<const doc::PaintedStroke> strokes, const CutPlace& at, size_t i, bool dynamic) noexcept {
  const CutPart& part = at.parts[i];
  const double from = std::max(0.0, part.from - fadeBefore(at.parts, i)), to = part.to + fadeAfter(at.parts, i);
  const doc::PaintedStroke* out = nullptr;
  double best = at.drawn ? 0.95 : 0.5;  // of all the time of both, how much they share
  for (const doc::PaintedStroke& s : strokes) {
    if (s.endless || s.parts.size() != 1 || s.parts[0].threshold.has_value() != dynamic) continue;
    if (!alike(s.parts[0].hz, widthOfQ(s.parts[0].q), hzIn(part.hz), widthIn(part.octaves), at.drawn)) continue;
    const doc::PaintBand* b = nullptr;
    for (const doc::PaintBand& x : eq.bands)
      if (x.id == s.parts[0].band) b = &x;
    if (b == nullptr || b->type != 4 || !b->hears.empty() || b->moved) continue;
    const double a = static_cast<double>(s.from), z = static_cast<double>(s.to), both = std::min(z, to) - std::max(a, from), either = std::max(z, to) - std::min(a, from);
    if (both > best * either) out = &s, best = both / either;
  }
  return out;
}

CutSize cutSize(const std::optional<doc::PaintEq>& eq, const CutPlace& at, Cut how, const CutLoudness& loud) {
  const bool dynamic = whenLoud(how);
  if (how == Cut::Song || how == Cut::SongLoud) {
    const doc::PaintBand* b = lineThere(eq, at, dynamic);
    return sizeOf(b != nullptr ? std::optional(isOf(*b)) : std::nullopt, dynamic ? loudOf(loud, 0) : nullptr);
  }
  if (!eq || !eq->active || at.parts.empty()) return {};
  const std::vector<doc::PaintedStroke> strokes = doc::paintedStrokes(*eq);
  std::optional<CutSize> all;
  for (size_t i = 0; i < at.parts.size(); ++i) {
    const doc::PaintedStroke* s = strokeThere(*eq, strokes, at, i, dynamic);
    const CutSize one = sizeOf(s != nullptr ? std::optional(isOf(*eq, *s)) : std::nullopt, dynamic ? loudOf(loud, i) : nullptr);
    if (!all) all = one;
    else {
      all->apart = all->apart || std::fabs(all->db - one.db) > 0.05 || (all->more == CutSize::More::Yes) != (one.more == CutSize::More::Yes);
      all->db = std::min(all->db, one.db);
      if (all->more != CutSize::More::Yes && one.more != CutSize::More::End) all->more = one.more;  // (there is more while one of them has more)
    }
  }
  return *all;
}

doc::ops::EditResult cutHere(const doc::Project& p, doc::IdSource& ids, const doc::PaintTarget& target, const CutPlace& at, Cut how, const CutLoudness& loud) {
  const bool dynamic = whenLoud(how);
  if (how == Cut::Song || how == Cut::SongLoud) {
    const std::optional<doc::PaintEq> eq = doc::paintEq(p, target);
    const Loudness* l = dynamic ? loudOf(loud, 0) : nullptr;
    doc::ops::PaintBandEdit e;
    if (const doc::PaintBand* b = lineThere(eq, at, dynamic)) {
      const Is is = isOf(*b);
      e.band = b->id, e.gainDb = deeper(is.db);
      if (l != nullptr) e.thresholdDb = thresholdOf(is, *l, *e.gainDb);
      if (std::fabs(*e.gainDb) < PaintSettings::kMinDb) e = {}, e.band = b->id, e.remove = true;  // (a boost that is all taken back; a stroke's goes too, setStrokeDb)
    } else {
      e.hz = hzIn(at.hz), e.q = qOfWidth(widthIn(at.octaves)), e.gainDb = -kCutStepDb;
      if (dynamic) e.dynamic = true, e.thresholdDb = l != nullptr ? thresholdFor(*l, kCutStepDb, doc::kBandRatio) : doc::kBandThresholdDb;
    }
    return doc::ops::paintBands(p, ids, target, std::span(&e, 1), "Cut Here");
  }
  if (at.parts.empty()) return nothing();
  doc::PaintTarget to = target;  // (the first stroke may make the EQ: the others go into it)
  doc::ops::EditResult all = doc::ops::chainEdits(p, at.parts.size(), [&](size_t i, const doc::Project& q) {
    doc::ops::EditResult one = cutPart(q, ids, to, at, i, dynamic, dynamic ? loudOf(loud, i) : nullptr);
    if (one.ok() && !one->devices.empty() && one->devices.front().valid()) to = {target.track, one->devices.front()};
    return one;
  });
  if (all.ok() && !all->empty()) std::get<doc::Batch>(all->command.v).label = "Cut Here";
  return all;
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
