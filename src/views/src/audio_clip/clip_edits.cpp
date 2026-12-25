// SX.2: the audio clip edits shared by the clip panel and the radial clip menu: see pq/views/audio_clip/clip_edits.h.

#include "pq/views/audio_clip/clip_edits.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <span>
#include <variant>

#include "pq/document/audio_clip.h"
#include "pq/document/pitch_resolve.h"
#include "pq/views/audio_clip/audio_clip_view.h"
#include "pq/views/sample_analysis.h"
#include "pq/document/edit_clips.h"

namespace pq::views::clip_edits {

namespace {

constexpr double kConfident = 0.6;  // a detected tempo the warp commands trust (plan: auto-warp threshold)

std::span<const doc::ClipRef> one(const doc::ClipRef& ref) { return {&ref, 1}; }

doc::AudioTranspose stepsOf(int64_t n) {
  doc::AudioTranspose t;
  t.unit = doc::TransposeUnit::Steps;
  t.steps = static_cast<int32_t>(std::clamp<int64_t>(n, -doc::kMaxTransposeSteps, doc::kMaxTransposeSteps));
  return t;
}

// Degree n of the tuning in cents above degree 0 (no tuning: 12-EDO semitones).
double stepCentsOf(const std::optional<tuning::Tuning>& tun, int64_t n) {
  if (!tun) return 100.0 * static_cast<double>(n);
  return doc::transposeCents(stepsOf(n), &*tun);
}

int64_t degreesPerEquave(const std::optional<tuning::Tuning>& tun) {
  return tun ? std::max<int64_t>(1, doc::degreesPerEquave(*tun)) : 12;
}

}  // namespace

// --- lookup ---

const doc::AudioClip* findAudioClip(const doc::Project& p, const doc::ClipRef& ref) noexcept {
  if (!ref.clip.valid()) return nullptr;
  const doc::Track* t = doc::findTrackPtr(p, ref.track);
  if (!t) return nullptr;
  const int32_t i = doc::findClipIndex(*t, ref.clip);
  return i >= 0 ? t->clips[static_cast<size_t>(i)].audio.get() : nullptr;
}

std::optional<tuning::Tuning> clipTuning(const doc::Project& p, const doc::ClipRef& ref) {
  const doc::AudioClip* c = findAudioClip(p, ref);
  if (!c) return std::nullopt;
  if (const std::optional<doc::TrackPath> tp = doc::findTrack(p, ref.track))
    if (const doc::TuningDef* def = doc::audioClipTuning(p, *tp, *c))
      if (Result<tuning::Tuning> t = doc::buildTuning(*def)) return std::move(*t);
  return std::nullopt;
}

double detectedTempo(ViewContext& ctx, const doc::AudioClip& c) {
  const SampleAnalysisResult* an = ctx.sampleAnalysis().get(c.sample);
  if (!an || !an->tempo || an->tempo->estimate.confidence < kConfident) return 0.0;
  return an->tempo->estimate.bpm;
}

// --- transpose ---

double transposeCents(const std::optional<tuning::Tuning>& tun, const doc::AudioTranspose& t) {
  if (t.unit == doc::TransposeUnit::Steps) {
    if (tun) return doc::transposeCents(t, &*tun);
    return 100.0 * static_cast<double>(t.steps);  // no tuning resolves: semitones
  }
  return doc::transposeCents(t, nullptr);
}

double meanStepCents(const std::optional<tuning::Tuning>& tun) {
  const int64_t dpe = degreesPerEquave(tun);
  const double period = stepCentsOf(tun, dpe);
  return period > 0.0 ? period / static_cast<double>(dpe) : 100.0;
}

doc::AudioTranspose nearestStep(const std::optional<tuning::Tuning>& tun, double cents) {
  const int64_t dpe = degreesPerEquave(tun);
  const auto n0 = static_cast<int64_t>(std::llround(cents / meanStepCents(tun)));
  int64_t best = n0;
  double bd = 1e300;
  const int64_t reach = std::min<int64_t>(64, dpe / 2 + 2);  // an uneven scale's degree sits within half a period
  for (int64_t n = n0 - reach; n <= n0 + reach; ++n) {
    const double d = std::abs(stepCentsOf(tun, n) - cents);
    if (d < bd - 1e-9) {
      bd = d;
      best = n;
    }
  }
  return stepsOf(best);
}

std::optional<doc::AudioTranspose> steppedTranspose(const std::optional<tuning::Tuning>& tun, const doc::AudioTranspose& cur,
                                                    int dir, bool octave, int count) {
  if (dir == 0 || count <= 0) return std::nullopt;
  const int64_t dpe = degreesPerEquave(tun);
  const int64_t sign = dir > 0 ? 1 : -1;
  const double n = static_cast<double>(sign * count);
  doc::AudioTranspose t = cur;
  if (octave) {
    // AC.fix: an octave (2/1, 12 semitones) whatever the tuning, the unit kept where it can be: Steps ± the degrees
    // per equave when the equave is the octave, else cents; a Ratio × or ÷ 2 (cents if that overflows).
    constexpr double kOctave = 1200.0;
    switch (cur.unit) {
      case doc::TransposeUnit::Steps:
        if (std::abs(stepCentsOf(tun, dpe) - kOctave) < 1e-6) t = stepsOf(static_cast<int64_t>(cur.steps) + sign * count * dpe);
        else t = doc::AudioTranspose::inCents(transposeCents(tun, cur) + n * kOctave);
        break;
      case doc::TransposeUnit::Cents: t.cents = cur.cents + n * kOctave; break;
      case doc::TransposeUnit::Ratio: {
        std::optional<tuning::Rational> r = cur.ratio;
        for (int i = 0; r && i < count; ++i) r = sign > 0 ? tuning::mul(*r, tuning::Rational(2)) : tuning::div(*r, tuning::Rational(2));
        if (r) t.ratio = *r;
        else t = doc::AudioTranspose::inCents(transposeCents(tun, cur) + n * kOctave);
        break;
      }
    }
  } else {
    switch (cur.unit) {
      case doc::TransposeUnit::Steps: t = stepsOf(static_cast<int64_t>(cur.steps) + sign * count); break;
      case doc::TransposeUnit::Cents: t.cents = cur.cents + n; break;
      case doc::TransposeUnit::Ratio: {
        const double target = transposeCents(tun, cur) + n * meanStepCents(tun);
        if (std::abs(target) > doc::kMaxTransposeCents + 1e-6) return std::nullopt;
        for (const int64_t den : {int64_t{16}, int64_t{32}, int64_t{64}, int64_t{128}}) {
          t = nearestRatio(target, den);
          const double moved = (transposeCents(tun, t) - transposeCents(tun, cur)) * static_cast<double>(sign);
          if (moved > 1e-6) break;
        }
        if ((transposeCents(tun, t) - transposeCents(tun, cur)) * static_cast<double>(sign) <= 1e-6) return std::nullopt;
        break;
      }
    }
  }
  if (std::abs(transposeCents(tun, t)) > doc::kMaxTransposeCents + 1e-6) return std::nullopt;
  if (t == cur) return std::nullopt;  // (the step count's limit)
  return t;
}

doc::AudioTranspose nearestRatio(double cents, int64_t maxDen) {
  cents = std::clamp(cents, -doc::kMaxTransposeCents, doc::kMaxTransposeCents);
  const double x = std::exp2(cents / 1200.0);
  int64_t bn = 1, bd = 1;
  double best = 1e300;
  for (int64_t d = 1; d <= std::max<int64_t>(1, maxDen); ++d) {
    for (const int64_t n : {static_cast<int64_t>(std::floor(x * static_cast<double>(d))), static_cast<int64_t>(std::ceil(x * static_cast<double>(d)))}) {
      if (n <= 0) continue;
      const double c = 1200.0 * std::log2(static_cast<double>(n) / static_cast<double>(d));
      if (std::abs(c) > doc::kMaxTransposeCents + 1e-9) continue;
      const double err = std::abs(c - cents);
      if (err < best - 1e-9) {  // ties: the smaller denominator (found first)
        best = err;
        bn = n;
        bd = d;
      }
    }
  }
  doc::AudioTranspose t;
  t.unit = doc::TransposeUnit::Ratio;
  t.ratio = tuning::Rational(bn, bd);
  return t;
}

doc::AudioTranspose inUnit(const std::optional<tuning::Tuning>& tun, const doc::AudioTranspose& t, doc::TransposeUnit unit) {
  if (t.unit == unit) return t;
  const double c = transposeCents(tun, t);
  switch (unit) {
    case doc::TransposeUnit::Cents: return doc::AudioTranspose::inCents(c);
    case doc::TransposeUnit::Steps: return nearestStep(tun, c);
    case doc::TransposeUnit::Ratio: return nearestRatio(c, 32);
  }
  return t;
}

doc::AudioTranspose movedTranspose(const std::optional<tuning::Tuning>& tun, const doc::AudioTranspose& from, const doc::AudioTranspose& to,
                                   const std::optional<tuning::Tuning>& ownTun, const doc::AudioTranspose& own) {
  using enum doc::TransposeUnit;
  auto inRange = [&](const doc::AudioTranspose& t) { return std::abs(transposeCents(ownTun, t)) <= doc::kMaxTransposeCents + 1e-6; };
  if (from.unit == Steps && to.unit == Steps && own.unit == Steps) {
    const doc::AudioTranspose t = stepsOf(static_cast<int64_t>(own.steps) + to.steps - from.steps);
    if (inRange(t)) return t;
  }
  if (from.unit == Ratio && to.unit == Ratio && own.unit == Ratio)
    if (const auto by = tuning::div(to.ratio, from.ratio))
      if (const auto r = tuning::mul(own.ratio, *by)) {
        doc::AudioTranspose t = own;
        t.ratio = *r;
        if (inRange(t)) return t;
      }
  const double cents = std::clamp(transposeCents(ownTun, own) + transposeCents(tun, to) - transposeCents(tun, from), -doc::kMaxTransposeCents,
                                  doc::kMaxTransposeCents);
  return to.unit == Steps ? nearestStep(ownTun, cents) : doc::AudioTranspose::inCents(cents);
}

// --- edits ---

doc::ops::EditResult noEdit() {
  doc::ops::Edit e;
  e.command = doc::Batch{};
  return e;
}

bool editClips(ViewContext& ctx, const Clips& clips, std::string_view what, const ClipOp& op) {
  const doc::Snapshot p = ctx.doc();
  doc::Batch all;
  std::string refused;
  for (size_t i = 0; i < clips.refs.size(); ++i) {
    const doc::ClipRef& ref = clips.refs[i];
    const doc::AudioClip* c = findAudioClip(*p, ref);
    if (c == nullptr) continue;
    doc::ops::EditResult e = op(*p, ref, *c, i);
    if (!e) {
      refused = e.error().message;
      continue;
    }
    if (e->empty()) continue;
    auto& b = std::get<doc::Batch>(e->command.v);
    if (all.label.empty()) all.label = std::move(b.label);
    // (Each clip's commands name that clip alone, so made from one snapshot they apply one after the other.)
    all.commands.insert(all.commands.end(), std::make_move_iterator(b.commands.begin()), std::make_move_iterator(b.commands.end()));
  }
  if (!refused.empty()) ctx.setStatus(std::string(what) + ": " + refused);
  if (all.commands.empty()) return false;
  if (Status s = ctx.store().dispatch(std::move(all)); !s) {
    ctx.setStatus(std::string(what) + ": " + s.error().message);
    return false;
  }
  return true;
}

doc::ops::EditResult gainEdit(const doc::Project& p, const doc::ClipRef& ref, const doc::AudioClip& c, float db) {
  if (db == c.gainDb) return noEdit();
  return doc::ops::setAudioClipGain(p, one(ref), db);
}

doc::ops::EditResult transposeEdit(const doc::Project& p, const doc::ClipRef& ref, const doc::AudioClip& c, const doc::AudioTranspose& t) {
  if (t == c.transpose) return noEdit();
  return doc::ops::setAudioClipTranspose(p, one(ref), t);
}

doc::ops::EditResult detuneEdit(const doc::Project& p, const doc::ClipRef& ref, const doc::AudioClip& c, float cents) {
  if (cents == c.detuneCents) return noEdit();
  return doc::ops::setAudioClipDetune(p, one(ref), cents);
}

doc::ops::EditResult sourceBpmEdit(const doc::Project& p, const doc::ClipRef& ref, const doc::AudioClip& c, double bpm) {
  if (!doc::isWarped(c.warp) || bpm == c.sourceBpm) return noEdit();
  return doc::ops::setAudioClipWarp(p, one(ref), c.warp, bpm);
}

doc::ops::EditResult fadesEdit(const doc::Project& p, const doc::ClipRef& ref, const doc::AudioClip& a, std::optional<double> inMs,
                               std::optional<double> outMs, std::optional<float> curveIn, std::optional<float> curveOut) {
  const TempoMap& tm = p.timeline->tempoMap;
  doc::AudioFade fi = a.fadeIn, fo = a.fadeOut;
  if (inMs) {
    const double t0 = tm.ticksToSeconds(a.start);
    fi.length = std::clamp<Ticks>(static_cast<Ticks>(std::llround(tm.secondsToTicks(t0 + std::max(0.0, *inMs) / 1000.0))) - a.start, 0, a.length);
  }
  if (outMs) {
    const double t1 = tm.ticksToSeconds(a.start + a.length);
    fo.length = std::clamp<Ticks>(
        a.start + a.length - static_cast<Ticks>(std::llround(tm.secondsToTicks(t1 - std::max(0.0, *outMs) / 1000.0))), 0, a.length);
  }
  if (curveIn) fi.curve = std::clamp(*curveIn, -1.0f, 1.0f);
  if (curveOut) fo.curve = std::clamp(*curveOut, -1.0f, 1.0f);
  if (fi == a.fadeIn && fo == a.fadeOut) return noEdit();
  return doc::ops::setAudioClipFades(p, ref, fi, fo);
}

doc::ops::EditResult warpParamsEdit(const doc::Project& p, const doc::ClipRef& ref, const doc::AudioClip& c, const doc::WarpParams& w) {
  if (w == c.warpParams) return noEdit();
  return doc::ops::setAudioClipWarpParams(p, one(ref), w);
}

bool setGain(ViewContext& ctx, const Clips& clips, float db) {
  return editClips(ctx, clips, "Clip Gain", [db](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) { return gainEdit(p, r, c, db); });
}

bool setTranspose(ViewContext& ctx, const Clips& clips, const doc::AudioTranspose& t) {
  return editClips(ctx, clips, "Transpose", [&](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) -> doc::ops::EditResult {
    if (clips.several() && !transposeApplies(c.warp)) return noEdit();
    return transposeEdit(p, r, c, t);
  });
}

bool setTransposeText(ViewContext& ctx, const Clips& clips, std::string_view text) {
  const std::optional<doc::AudioTranspose> t = parseTranspose(text);
  if (!t) {
    ctx.setStatus("Transpose: type 7 (steps), 386.3c (cents), +7st (semitones) or 5/4 (a ratio)");
    return false;
  }
  return setTranspose(ctx, clips, *t);
}

bool setDetune(ViewContext& ctx, const Clips& clips, float cents) {
  return editClips(ctx, clips, "Detune", [&](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) -> doc::ops::EditResult {
    if (clips.several() && !transposeApplies(c.warp)) return noEdit();
    return detuneEdit(p, r, c, cents);
  });
}

bool setReverse(ViewContext& ctx, const Clips& clips, bool on) {
  return editClips(ctx, clips, "Reverse", [on](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) -> doc::ops::EditResult {
    if (on == c.reverse) return noEdit();
    return doc::ops::setAudioClipsReverse(p, one(r), on);
  });
}

bool setWarp(ViewContext& ctx, const Clips& clips, doc::AudioWarp warp) {
  return editClips(ctx, clips, "Warp", [warp](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) -> doc::ops::EditResult {
    if (warp == c.warp) return noEdit();
    return doc::ops::setWarpMode(p, one(r), warp);
  });
}

bool setWarped(ViewContext& ctx, const Clips& clips, bool on) {
  const doc::AudioWarp to = on ? ctx.viewPrefs().defaultWarpMode : doc::AudioWarp::Off;
  return editClips(ctx, clips, "Warp", [on, to](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) -> doc::ops::EditResult {
    if (on == doc::isWarped(c.warp) || to == c.warp) return noEdit();
    return doc::ops::setWarpMode(p, one(r), to);
  });
}

bool setSourceBpm(ViewContext& ctx, const Clips& clips, double bpm) {
  return editClips(ctx, clips, "Clip Tempo", [bpm](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) { return sourceBpmEdit(p, r, c, bpm); });
}

bool scaleSourceBpm(ViewContext& ctx, const Clips& clips, double factor) {
  return editClips(ctx, clips, "Clip Tempo", [factor](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) -> doc::ops::EditResult {
    const double bpm = c.sourceBpm * factor;
    if (bpm < kMinBpm || bpm > kMaxBpm) return noEdit();
    return sourceBpmEdit(p, r, c, bpm);
  });
}

bool setLoopEnabled(ViewContext& ctx, const Clips& clips, bool on) {
  return editClips(ctx, clips, "Loop", [on](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) -> doc::ops::EditResult {
    if (!doc::isWarped(c.warp) || on == c.loop.enabled) return noEdit();
    doc::ClipLoop l = c.loop;
    l.enabled = on;
    if (l.end <= l.start) {  // a fresh loop: the clip's own span of content
      l.start = c.contentStart;
      l.end = c.contentStart + c.length;
    }
    return doc::ops::setAudioClipLoop(p, r, l);
  });
}

bool setFadesMs(ViewContext& ctx, const Clips& clips, std::optional<double> inMs, std::optional<double> outMs, std::optional<float> curveIn,
                std::optional<float> curveOut) {
  return editClips(ctx, clips, "Clip Fade", [&](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) {
    return fadesEdit(p, r, c, inMs, outMs, curveIn, curveOut);
  });
}

bool setWarpParams(ViewContext& ctx, const Clips& clips, const doc::WarpParams& w) {
  return editClips(ctx, clips, "Warp Settings", [&w](const doc::Project& p, const doc::ClipRef& r, const doc::AudioClip& c, size_t) { return warpParamsEdit(p, r, c, w); });
}

FadesMs fadesMs(const doc::Project& p, const doc::AudioClip& a) {
  const TempoMap& tm = p.timeline->tempoMap;
  const double t0 = tm.ticksToSeconds(a.start), t1 = tm.ticksToSeconds(a.start + a.length);
  FadesMs f;
  f.clipMs = std::max(1.0, std::floor((t1 - t0) * 1000.0));
  const Ticks fi = std::clamp<Ticks>(a.fadeIn.length, 0, a.length), fo = std::clamp<Ticks>(a.fadeOut.length, 0, a.length - fi);
  f.in = std::round((tm.ticksToSeconds(a.start + fi) - t0) * 1000.0);
  f.out = std::round((t1 - tm.ticksToSeconds(a.start + a.length - fo)) * 1000.0);
  return f;
}

// --- specs ---

ui::ValueSpec transposeSpec() {
  ui::ValueSpec s;
  s.min = -doc::kMaxTransposeCents;
  s.max = doc::kMaxTransposeCents;
  s.def = 0.0;
  s.dragPixels = 768.0;  // ~8 px per 100 c
  s.fineFactor = 0.1;
  s.decimals = 1;
  s.unit = "\xC2\xA2";
  return s;
}

ui::ValueSpec detuneSpec() {
  ui::ValueSpec s;
  s.min = -doc::kMaxDetuneCents;
  s.max = doc::kMaxDetuneCents;
  s.def = 0.0;
  s.dragPixels = 300.0;
  s.keyStep = 1.0;
  s.coarseStep = 10.0;  // BR.Q: Shift+arrow
  s.decimals = 0;
  s.unit = "\xC2\xA2";
  return s;
}

ui::ValueSpec gainSpec() {
  ui::ValueSpec s;
  s.min = doc::kMinClipGainDb;
  s.max = doc::kMaxClipGainDb;
  s.def = 0.0;
  s.dragPixels = 400.0;
  s.keyStep = 0.5;
  s.coarseStep = 6.0;  // BR.Q: Shift+arrow
  s.decimals = 1;
  s.unit = "dB";
  return s;
}

ui::ValueSpec fadeSpec(double clipMs) {
  ui::ValueSpec s;
  s.min = 0.0;
  s.max = clipMs;  // a fade cannot be longer than the clip, so a fill is the fade's share of it
  s.def = 0.0;
  s.dragPixels = 200.0;
  s.keyStep = 1.0;
  s.decimals = 0;
  s.unit = "ms";
  return s;
}

ui::ValueSpec bpmSpec() {
  ui::ValueSpec s;
  s.min = 20.0;
  s.max = 999.0;
  s.def = 120.0;
  s.dragPixels = 1000.0;
  s.keyStep = 1.0;
  s.coarseStep = 10.0;  // BR.Q: Shift+arrow
  s.decimals = 2;
  return s;
}

namespace {
ui::ValueSpec percent(double def) {
  ui::ValueSpec s;
  s.min = 0.0;
  s.max = 100.0;
  s.def = def;
  s.dragPixels = 300.0;
  s.keyStep = 1.0;
  s.decimals = 0;
  s.unit = "%";
  return s;
}
}  // namespace

ui::ValueSpec beatsEnvelopeSpec() { return percent(100.0); }
ui::ValueSpec fluxSpec() { return percent(0.0); }
ui::ValueSpec formantsSpec() { return percent(100.0); }

ui::ValueSpec grainSpec() {
  ui::ValueSpec s;
  s.min = doc::kMinGrainMs;
  s.max = doc::kMaxGrainMs;
  s.def = 30.0;
  s.dragPixels = 400.0;
  s.keyStep = 1.0;
  s.decimals = 0;
  s.unit = "ms";
  return s;
}

ui::ValueSpec envelopeOrderSpec() {
  ui::ValueSpec s;
  s.min = doc::kMinWarpEnvelope;
  s.max = doc::kMaxWarpEnvelope;
  s.def = 128.0;
  s.dragPixels = 400.0;
  s.keyStep = 1.0;
  s.decimals = 0;
  s.unit = "bins";  // M6 review L19: a count, not Beats' "Envelope" percentage
  return s;
}

std::string formatDetune(double v) {
  char b[32];
  if (std::round(v) == 0.0) std::snprintf(b, sizeof b, "0 \xC2\xA2");
  else std::snprintf(b, sizeof b, "%+.0f \xC2\xA2", v);
  return b;
}

std::string formatGain(double v) {
  if (v <= doc::kMinClipGainDb) return "-inf dB";
  char b[32];
  std::snprintf(b, sizeof b, "%.1f dB", static_cast<double>(static_cast<float>(v)));  // (as the clip holds it: a knob in the hand too)
  return b;
}

int32_t granulationIndex(Ticks g) noexcept {
  for (int32_t i = 0; i < static_cast<int32_t>(std::size(kGranulations)); ++i)
    if (kGranulations[i] == g) return i;
  return 3;
}

}  // namespace pq::views::clip_edits
