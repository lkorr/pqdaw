// The Drum Sequencer's pattern kernel (DR.2): see pq/engine/drum_pattern.h for what each stage does.
//
// Parity with lattice (packages/groove-mapper/src/engine) is by construction: every expression of `gridAt` and
// `mapBase` is written in the same order of operations and every seeded draw happens in the same order, so the role
// rows equal lattice's (tests/engine/test_drum_pattern.cpp). Where this file says "lattice order" a reordering that
// looks harmless would change which draw a choice gets.
#include "pq/engine/drum_pattern.h"

#include <algorithm>
#include <bit>
#include <cmath>

#if defined(_MSC_VER)
#pragma fp_contract(off)  // a fused multiply-add rounds differently from the JavaScript this is checked against
#endif

namespace pq::engine {
namespace {

// ---- Small math, as lattice util.ts ------------------------------------------------------------------------------------
constexpr double kTau = 6.283185307179586;
inline double frac(double x) noexcept { return x - std::floor(x); }
inline double cyc(double x) noexcept { return frac(x + 0.5) - 0.5; }  // signed distance on the circle, [−0.5, 0.5)
inline double clampd(double x, double lo, double hi) noexcept { return std::max(lo, std::min(hi, x)); }
inline double jsRound(double x) noexcept {  // Math.round: halves go up
  const double f = std::floor(x);
  return x - f >= 0.5 ? f + 1.0 : f;
}
inline int32_t roundToInt(double x) noexcept { return static_cast<int32_t>(jsRound(x)); }
// A float knob read as the 6-decimal number it shows (1.4f → 1.4), so counts round at the same knob values as lattice.
inline double knob(float v) noexcept { return std::round(static_cast<double>(v) * 1e6) / 1e6; }

// ---- Constants: the metric fields -------------------------------------------------------------------------------------
constexpr double kWeightBar = 1.0;          // W: the cosine once per bar
constexpr double kWeightGroups = 0.8;       // W: once per beat group
constexpr double kWeightBeats = 0.7;        // W: once per beat
constexpr double kWeightHalfBeats = 0.4;    // W: twice per beat
constexpr double kWeightQuarterBeats = 0.2; // W: four times per beat
constexpr int32_t kWeightScan = 1024;       // W's range is taken over this many points of the bar
constexpr double kBumpWidthBeats = 0.35;    // σ of a field bump, in beats
constexpr double kLaterGroupStart = 0.85;   // A: weight of a group start that is not the bar's 1
constexpr double kInnerCounter = 0.7;       // C: weight of a group's inner beats (its last beat is 1)
// GL.6: a later group start inside a beat (DrumFrame::subGroups, the field G) adds this to a step's …
constexpr double kKickSubStart = 0.1;       // … kick score (where an extra kick goes)
constexpr double kGhostSubStart = 0.2;      // … ghost snare score
constexpr double kLiftSubStart = 0.3;       // … open hat score
constexpr double kPercSubStart = 0.3;       // … perc 1 fit
constexpr double kKeeperSubAccent = 0.75;   // the keeper's weight on such a start (≥ W there): its accent

// ---- Constants: regimes (how swung the figure is, from its longest : shortest gap) -----------------------------------------
enum Regime { kEven, kLilt, kTempered, kShuffle, kDotted, kRegimes };
constexpr double kRegimeRatio[kRegimes] = {1.0, 1.22, 1.6, 2.0, 3.0};  // the ratio each regime is centred on
constexpr double kRegimeWidth = 0.13;       // width of a regime in log ratio
constexpr double kLiltStepShare = 0.5;      // a lilting figure reads the step-placed fields half as much as an even one

// ---- Constants: step features ---------------------------------------------------------------------------------------
constexpr double kShortBelowMedian = 0.87;  // a gap under this × the median gap is short
constexpr double kLongAboveMedian = 1.15;   // a gap over this × the median gap is long
constexpr double kLongGapMeans = 2.0;       // postN is 1 at a gap of this many mean gaps
constexpr double kShortGapMeans = 1.5;      // shortN is 0 at a gap of this many mean gaps
constexpr double kOnBeatWidth = 0.09;       // how close (in beats) counts as "on" a beat for `cons`
constexpr double kOnHalfBeat = 0.8;         // `cons` of a step on a half beat
constexpr double kTripletCells = 3.0;       // the triplet grid `amb` compares against: this many cells per group
constexpr double kAmbiguousOff = 0.3;       // `amb` weight of a step that is on neither grid
constexpr double kGoldenLam = 1.618;        // growth per level of an even figure (the golden ratio)
constexpr double kUnevenRatio = 1.05;       // longest / shortest above this: the figure has its own growth
constexpr double kLamMin = 1.1, kLamMax = 2.0;

// ---- Constants: the mapping (lattice mapBase) -------------------------------------------------------------------------
constexpr double kTieNoise = 1e-3;          // seeded noise added to scores so equal steps are told apart
constexpr double kShiftPerTau = 0.5;        // a feel's tau reads the fields this many beats off, per unit
constexpr double kMinScore = 0.12;          // a pick ends when the best score is below this
// Kick (anchor): score weights, spacing
constexpr double kKickA = 0.62, kKickLongGap = 0.14, kKickShallow = 0.12, kKickOnBeat = 0.12;
constexpr double kDepthKickShallow = 0.5, kDepthKickA = 0.5;  // the Depth feel: length class first
constexpr double kKickArrival = 0.3;        // × the feel's `arr` × the step's arrival
constexpr double kNoLockTau = 0.75;         // feels at or above this tau do not lock the kick to step 0
constexpr double kKickSpacing = 0.4;        // beats: kicks (and snares) closer than this are penalised …
constexpr double kKickSpacingPenalty = 0.3; // … by this
constexpr double kKickVel = 0.82, kKickVelA = 0.18;  // velocity = base + × A
// Pickup kicks (a short step right before a kick, shuffled / dotted figures only)
constexpr double kPickupShare = 0.7;        // pickups per beat group at a full shuffle
constexpr double kPickupBase = 0.6, kPickupShort = 0.4, kPickupMinScore = 0.3;
constexpr double kPickupVel = 0.55, kPickupVelRand = 0.15;
// Snare (counter)
constexpr double kSnareC = 0.66, kSnareOnBeat = 0.12, kSnareShallow = 0.12, kSnareLongGap = 0.1;
// (the Depth feel; lattice scores a step 0.45 × (1, or 0.25 below class depth 1) + 0.55 C — a figure here has two
// classes at most, depth ≤ 1, so the class term is the same for every step)
constexpr double kDepthSnareClass = 0.45, kDepthSnareC = 0.55;
constexpr double kSnareNearKick = 0.7;      // × the spacing: a snare this close to a kick is penalised …
constexpr double kSnareNearKickPenalty = 0.45;  // … by this
constexpr double kSnareVel = 0.8, kSnareVelC = 0.2;
// Ghost snares
constexpr double kGhostNeighbour = 0.45, kGhostNeighbourBase = 0.4, kGhostNeighbourShort = 0.6;
constexpr double kGhostWeak = 0.25, kGhostDeep = 0.2, kGhostRand = 0.1;
constexpr double kGhostShortTempered = 0.25, kGhostShortShuffle = 0.45, kGhostShortDotted = 0.55;
constexpr double kGhostShortAlone = 0.3;    // the short-step bonus of a ghost with no kick / snare neighbour
constexpr double kGhostsPerStep = 0.22;     // ghost count = Ghosts × feel × steps × this
constexpr double kGhostSpacing = 0.18, kGhostSpacingPenalty = 0.2, kGhostMinScore = 0.3;
constexpr double kGhostVel = 0.14, kGhostVelRand = 0.16;
// Open hat (lift)
constexpr double kLiftLf = 0.55, kLiftEarly = 0.25, kLiftLongGap = 0.2, kLiftOnSnare = 0.5, kLiftOnKick = 0.25;
constexpr double kLiftsPerGroup = 0.5;
constexpr double kLiftSpacing = 0.6, kLiftSpacingPenalty = 0.5, kLiftMinScore = 0.3;
constexpr double kLiftVel = 0.6, kLiftVelLf = 0.3;
// Keeper (flow) and shaker (flow2)
constexpr int32_t kDenseStepsPerBeat = 5;   // more steps per beat than this: the keeper thins by weight
constexpr double kDenseKeepWeight = 0.35;   // … keeping steps with W above this (or not of the deepest class)
constexpr int32_t kDeepStepsPerBeat = 2;    // a Deep feel thins from this many steps per beat
constexpr double kDeepKeepWeight = 0.8;     // … keeping the deep class and steps with W above this
constexpr double kShortPenLilt = 0.1, kShortPenTempered = 0.3, kShortPenShuffle = 0.55, kShortPenDotted = 0.75;
constexpr double kDottedDropsShort = 0.5;   // dotted membership above this: short steps have no keeper
constexpr double kFlowVel = 0.3, kFlowVelEnv = 0.7;
constexpr double kShakerVel = 0.2, kShakerVelWeak = 0.45, kShakerShortPen = 0.5;
// Perc 1 / 2 (color): k of n evenly spread, rotated to the best fit
constexpr double kPercShare = 0.375, kPercShareTimeline = 0.45, kPerc2Share = 0.25;  // k = steps × share × Density
constexpr double kPercOffBeat = 0.35, kPercLf = 0.3, kPercDisplaced = 0.2, kPercShallow = 0.15;
constexpr double kPercOnKick = 0.5, kPercOnSnare = 0.3, kPercShortDotted = 0.3;
constexpr double kPercVel = 0.5, kPercVelLf = 0.4, kPercVelRand = 0.1;
constexpr double kPerc2Ambiguous = 0.4, kPerc2Weak = 0.3, kPerc2OnPerc = 0.6, kPerc2OnKick = 0.4, kPerc2OnSnare = 0.3;
constexpr double kPerc2Vel = 0.45, kPerc2VelRand = 0.35;
// Tom (anchor2)
constexpr double kTomA = 0.5, kTomLastBeat = 0.3, kTomLongGap = 0.2;
constexpr double kTomsPerGroup = 0.5;
constexpr double kTomSpacing = 0.5, kTomSpacingPenalty = 0.4, kTomMinScore = 0.2;
constexpr double kTomVel = 0.55, kTomVelA = 0.3;

// ---- Constants: the bar (lattice song.ts; values that were GrooveMapper params are its defaults) ---------------------------
constexpr double kMinBarMs = 50.0;
constexpr double kMinVel = 0.05;            // no event is softer
constexpr double kRideKeeperDensity = 1.1;  // Density at or above this: the keeper is the Ride (if the kit has one)
constexpr double kRideFlowVel = 0.9;        // a Ride keeper plays this × the Hat's velocity
constexpr double kBellPerOpen = 0.35;       // bell amount = Open × this (GrooveMapper's `bell` at Open 1)
constexpr double kBellLf = 0.55;            // Ride keeper: steps with Lf above this may be a bell …
constexpr double kBellVel = 0.75;           // … at this velocity
constexpr double kLiftBellAmount = 0.5;     // Ride keeper: bell amount above this turns open hats into bells …
constexpr double kLiftBellVel = 0.7;        // … at this velocity
constexpr double kFootHatVel = 0.32;        // the foot hat on snares under a Ride keeper
constexpr double kAmpFloor = 0.4, kAmpRange = 0.6;        // a step's level scales its events: floor + range × level
constexpr double kLaneVel = 0.5, kLaneVelAmp = 0.45;      // velocity of an "L steps" / "s steps" role
constexpr uint8_t kTomLowest = 99;          // "the lowest tom there is"
// Keeper subdivisions and slow keeper notes
constexpr double kSubThreshold = 1.3;       // only steps longer than this many mean steps split
constexpr double kSubShareBase = 0.5, kSubShareVariation = 0.5;  // the share that splits: Subdivide × (base + × variation)
// The phrase variation of a bar (lattice `vf`): by its place in its part of the phrase
constexpr double kVariationPhraseStart = 0.0, kVariationPartStart = 0.35, kVariationInside = 0.65, kVariationPartEnd = 1.0;
constexpr int32_t kMaxPhraseBars = 64;      // a phrase is at most this long (sanitized)
constexpr double kSubVel = 0.5;             // a subdivision plays this × its step's keeper velocity …
constexpr double kOrnamentVelMin = 0.8, kOrnamentVelRange = 0.4;  // … × (min + range × a draw)
constexpr double kSlowTargetMs = 280.0;     // slow tempi: keeper notes at most about this far apart
constexpr double kSlowSlack = 1.15;         // a gap up to this × the target is left alone
constexpr double kSlowVel = 0.2;            // velocity of a slow keeper note
constexpr int32_t kSlowMaxNotes = 12;       // per step: stop splitting after this many
constexpr int32_t kSlowMaxDepth = 16;       // halvings per step (reached only by absurdly long bars)
constexpr double kSlowTaken = 0.004;        // a keeper note within this phase of the spot: no extra note
// Fills
constexpr double kInnerFillAbove = 1.0;     // a fill at an inner phrase boundary appears above this Fill …
constexpr double kInnerFillPerBeat = 1.2;   // … this long per beat of Fill above it (Fill 2: 1.2 = lattice's 0.6 × 2)
constexpr int32_t kInnerFillMaxLevel = 2;   // phrase halves and quarters fill; finer boundaries do not
constexpr int32_t kInnerFillMinPhrase = 4;  // … and only in phrases of at least this many bars
constexpr double kFillDensityPerDensity = 0.6;  // fill density = Density × this (≤ 1)
constexpr double kFillKeep = 0.3, kFillKeepDensity = 0.7;  // an inner fill point stays with p = keep + × density
constexpr double kFillGrow = 0.3;           // extra points grown into the fill's widest gaps: 2 × this per point
constexpr double kFillMinGap = 0.012;       // no point is grown into a gap narrower than this (phase)
constexpr double kFillMerge = 0.006;        // points closer than this to the one before are dropped
constexpr double kFillToms = 0.6;           // a tom group stays a tom with this probability, else snare
constexpr double kFillPreferred = 0.7;      // the style is one of the feel's preferred with this probability
constexpr double kFillOnBeat = 0.06;        // a point this close to a beat (in beats) may start a hand group, as may
                                            // any step of the figure (lattice: class depth ≤ 1 — every step here)
constexpr int32_t kHandMin = 2, kHandMax = 4;  // notes per hand group
constexpr double kBuildSnareShare = 0.6;    // Build: this share of the groups is snare, then toms
constexpr double kFillVel = 0.42, kFillVelRise = 0.48;     // crescendo: base + rise × progress
constexpr double kFillAccent = 0.12, kFillInGroupDrop = 0.03, kFillLastAccent = 0.1;
constexpr double kFillKickA = 0.55;         // a group start with A above this may get a kick …
constexpr double kFillKickChance = 0.7;     // … with this probability …
constexpr double kFillKickVel = 0.72;       // … at this velocity
constexpr double kCrashVel = 0.95;          // crash, and the kick under it
constexpr double kLandFrom = 0.12, kLandTo = 1.25;  // beats: where a Depth / Timeline fill may land
// Humanise
constexpr double kHumaniseMs = 10.0;        // σ of the timing jitter at Humanise 1
constexpr double kHumaniseVel = 0.08 / 0.3; // velocity jitter per Humanise (GrooveMapper's 0.08 at 0.3) …
constexpr double kHumaniseVelScale = 0.5;   // … × this × a normal draw
// Tempo thinning (minimum time between notes of a row, ms)
constexpr double kThinKeeperMs = 95.0;      // keeper rows, shaker
constexpr double kThinOtherMs = 110.0;      // perc, open hat, toms
constexpr double kThinGhostShare = 0.6;     // ghost snares: × the other-rows time
constexpr double kThinFillMs = 50.0;        // snares + fill toms together
constexpr double kThinOrnamentMs = 45.0;    // all ornaments together (ghosts, subdivisions, perc, shaker)
constexpr double kSameMoment = 1e-4;        // phase: an ornament this close to a kick / snare / crash is not thinned
// Thinning ranks (lower = kept first; lattice thinIOI's numbers). A step event: its class depth × kRankShort − its
// weight W × kRankWeight (long, strong steps stay); anything between steps ranks after every step event, slow
// keeper notes last.
constexpr double kRankShort = 10.0, kRankWeight = 5.0;
constexpr double kRankBetweenSteps = 100.0, kRankSlowNote = 10.0;
// The snare stream (snares, ghosts, fill snares / toms): a main snare first, then fill notes, then ghosts; the step
// rank only breaks ties (× kRankTie).
constexpr double kRankSnareGhost = 50.0, kRankSnareFill = 20.0, kRankTie = 0.1;
// The ornament stream: Perc 1 first, then the other rows, subdivisions, ghost snares, slow keeper notes.
constexpr double kRankOrnGhost = 30.0, kRankOrnSlowNote = 40.0, kRankOrnBetweenSteps = 20.0, kRankOrnNotPerc = 10.0;
// Linear
constexpr double kLinearMs = 12.0;          // Linear: at most one event per this time
// Linear's order (higher = wins the moment): kick, snare, crash, tom, open hat, perc 1 / bell, keeper, perc 2,
// shaker, ghost snare.
enum LinearRank : int32_t {
  kLinearGhost = 1, kLinearShaker, kLinearPerc2, kLinearKeeper, kLinearPercBell, kLinearOpenHat, kLinearTom, kLinearCrash,
  kLinearSnare, kLinearKick
};
// Flams
constexpr double kFlamCapMs = 60.0;         // flam width = min(cap, frac × the shorter neighbouring gap)
constexpr double kFlamFrac = 0.3;
constexpr double kFlamBase = 0.75, kFlamRowSpread = 0.25;  // a row's share of the width: base + spread × its hash
constexpr double kFlamVary = 0.15;         // per event: + a normal draw × this …
constexpr double kFlamVaryScale = 0.4;    // … × this
// Seeds: salts of the per-purpose generators (lattice's numbers)
constexpr uint32_t kSaltSong = 11, kSaltBar = 77, kSaltBell = 5, kSaltHumanise = 3, kSaltFlam = 71, kSaltFlamRow = 5;
constexpr uint32_t kSaltSubdivide = 13;     // ours: the per-step subdivision choice
constexpr uint32_t kMapSeedMul = 9973, kMapSeedFeel = 131, kMapSeedAdd = 7;

// ---- cos(2π k / 1024), k = 0 … 1023, at compile time (W's range scan reads it instead of 5120 cos calls per bar) -----------
constexpr double cosSeries(double x) noexcept {  // |x| ≤ π/4
  const double x2 = x * x;
  double term = 1.0, sum = 1.0;
  for (int k = 1; k <= 12; ++k) {
    term *= -x2 / static_cast<double>((2 * k - 1) * (2 * k));
    sum += term;
  }
  return sum;
}
constexpr double sinSeries(double x) noexcept {  // |x| ≤ π/4
  const double x2 = x * x;
  double term = x, sum = x;
  for (int k = 1; k <= 12; ++k) {
    term *= -x2 / static_cast<double>((2 * k) * (2 * k + 1));
    sum += term;
  }
  return sum;
}
constexpr double cosOfTurn(int32_t k) noexcept {  // cos(2π k / kWeightScan), folded into the first octant
  k &= kWeightScan - 1;
  if (k > kWeightScan / 2) k = kWeightScan - k;
  if (k > kWeightScan / 4) return -cosOfTurn(kWeightScan / 2 - k);
  const double step = kTau / kWeightScan;
  return k > kWeightScan / 8 ? sinSeries(step * (kWeightScan / 4 - k)) : cosSeries(step * k);
}
constexpr std::array<double, kWeightScan> makeCosTable() noexcept {
  std::array<double, kWeightScan> t{};
  for (int32_t k = 0; k < kWeightScan; ++k) t[static_cast<size_t>(k)] = cosOfTurn(k);
  return t;
}
constexpr std::array<double, kWeightScan> kCosTable = makeCosTable();

// ---- metricFields ------------------------------------------------------------------------------------------------------
// The bump sets of one beat layout: A on the first beat of every group, C on a group's other beats (its last beat
// strongest), Lf half way between neighbouring beats. `beatPos`: where the beats are (null: evenly, k / P). GL.6:
// DrumAccent::Starts (an additive metre) puts A on the even-numbered group starts and C on the odd-numbered ones, and
// nothing on the beats inside a group.
void bumpFields(int32_t P, const DrumGroups& groups, const double* beatPos, DrumAccent accent, DrumBumpFields& out) noexcept {
  auto beatAt = [&](int32_t k) { return beatPos != nullptr ? beatPos[k] : static_cast<double>(k) / P; };
  out.starts.count = out.counters.count = out.offbeats.count = 0;
  auto push = [](DrumFieldPoints& pts, double c, double w) {
    if (pts.count >= kDrumMaxBeats) return;
    pts.centre[static_cast<size_t>(pts.count)] = c;
    pts.weight[static_cast<size_t>(pts.count)] = w;
    ++pts.count;
  };
  int32_t b = 0;
  for (int32_t gi = 0; gi < groups.count; ++gi) {
    const int32_t g = groups.size[static_cast<size_t>(gi)];
    if (accent == DrumAccent::Starts) {
      if (gi % 2 == 0) push(out.starts, beatAt(b), b == 0 ? 1.0 : kLaterGroupStart);
      else push(out.counters, beatAt(b), 1.0);
    } else {
      push(out.starts, beatAt(b), b == 0 ? 1.0 : kLaterGroupStart);
      for (int32_t j = 1; j < g; ++j) push(out.counters, beatAt(b + j), j == g - 1 ? 1.0 : kInnerCounter);
    }
    b += g;
  }
  for (int32_t k = 0; k < P; ++k) {
    const double a = beatAt(k);
    const double z = k + 1 < P ? beatAt(k + 1) : 1.0 + beatAt(0);
    push(out.offbeats, frac((a + z) / 2.0), 1.0);
  }
}

// W before normalising: the sum of the cosines at phase t.
inline double weightRaw(const DrumFields& f, double t) noexcept {
  double s = 0.0;
  for (int32_t k = 0; k < f.terms; ++k) s = s + f.termAmp[static_cast<size_t>(k)] * std::cos(kTau * f.termFreq[static_cast<size_t>(k)] * t);
  return s;
}
inline double weightAt(const DrumFields& f, double t) noexcept {
  return f.wHi > f.wLo ? (weightRaw(f, t) - f.wLo) / (f.wHi - f.wLo) : 1.0;
}
// A field of bumps at phase t: Σ weight · exp(κ (cos 2π(t − centre) − 1)), at most 1.
inline double bumpsAt(const DrumFieldPoints& pts, double kappa, double t) noexcept {
  double s = 0.0;
  for (int32_t k = 0; k < pts.count; ++k)
    s = s + pts.weight[static_cast<size_t>(k)] * std::exp(kappa * (std::cos(kTau * (t - pts.centre[static_cast<size_t>(k)])) - 1.0));
  return std::min(1.0, s);
}
// One of A / C / Lf at phase t: the on-beat field, blended with the on-step field for odd figures.
inline double fieldAt(const DrumFields& f, DrumFieldPoints DrumBumpFields::* which, double t) noexcept {
  const double onBeat = bumpsAt(f.onBeats.*which, f.kappa, t);
  if (f.stepBlend == 0.0) return onBeat;
  return (1.0 - f.stepBlend) * onBeat + f.stepBlend * bumpsAt(f.onSteps.*which, f.kappa, t);
}

// The four curves of the bar. W = cosines once per bar / group / beat / half beat / quarter beat (a frequency that
// repeats counts once), normalised to 0 … 1. A, C, Lf = bumps (bumpFields). When the steps do not divide into the
// beats (7 steps in 4 beats) and the figure is even or lilting, the bumps move toward the steps nearest each beat.
void metricFields(const DrumFigure& fig, int32_t n, const DrumFrame& frame, const std::array<double, kRegimes>& regime,
                  DrumFields& f) noexcept {
  const int32_t P = frame.beats;
  const double freq[5] = {1.0, static_cast<double>(frame.groups.count), static_cast<double>(P), 2.0 * P, 4.0 * P};
  const double amp[5] = {kWeightBar, kWeightGroups, kWeightBeats, kWeightHalfBeats, kWeightQuarterBeats};
  f.terms = 0;
  for (int32_t k = 0; k < 5; ++k) {
    bool seen = false;
    for (int32_t j = 0; j < f.terms; ++j) seen = seen || f.termFreq[static_cast<size_t>(j)] == freq[k];
    if (seen) continue;
    f.termFreq[static_cast<size_t>(f.terms)] = freq[k];
    f.termAmp[static_cast<size_t>(f.terms)] = amp[k];
    ++f.terms;
  }
  // W's range over the bar. Every frequency is a whole number of cycles, so W(1 − t) = W(t): half the bar is enough.
  double lo = 1e9, hi = -1e9;
  for (int32_t i = 0; i <= kWeightScan / 2; ++i) {
    double v = 0.0;
    for (int32_t k = 0; k < f.terms; ++k) {
      const int32_t turn = static_cast<int32_t>(f.termFreq[static_cast<size_t>(k)]) * i & (kWeightScan - 1);
      v = v + f.termAmp[static_cast<size_t>(k)] * kCosTable[static_cast<size_t>(turn)];
    }
    lo = std::min(lo, v);
    hi = std::max(hi, v);
  }
  f.wLo = lo;
  f.wHi = hi;
  const double sigma = kBumpWidthBeats / P;
  f.kappa = 1.0 / ((kTau * sigma) * (kTau * sigma));
  bumpFields(P, frame.groups, nullptr, frame.accent, f.onBeats);
  f.strongCounters = 0;
  for (int32_t k = 0; k < f.onBeats.counters.count; ++k) f.strongCounters += f.onBeats.counters.weight[static_cast<size_t>(k)] == 1.0 ? 1 : 0;
  f.stepBlend = 0.0;
  if (n % P != 0 && n > P) {
    double beatPos[kDrumMaxBeats];
    for (int32_t k = 0; k < P; ++k)
      beatPos[k] = fig.phase[static_cast<size_t>(roundToInt(static_cast<double>(k * n) / P) % n)];
    bumpFields(P, frame.groups, beatPos, frame.accent, f.onSteps);
    f.stepBlend = regime[kEven] + kLiltStepShare * regime[kLilt];
  }
}

// Soft membership of the longest : shortest gap ratio in each regime (sums to 1).
void regimeWeights(double ratio, std::array<double, kRegimes>& w) noexcept {
  const double lr = std::log(std::max(1.0, ratio));
  double s[kRegimes];
  double mx = -1e300;
  for (int32_t k = 0; k < kRegimes; ++k) {
    const double d = (lr - std::log(kRegimeRatio[k])) / kRegimeWidth;
    s[k] = -(d * d);
    mx = std::max(mx, s[k]);
  }
  double sum = 0.0;
  for (int32_t k = 0; k < kRegimes; ++k) {
    s[k] = std::exp(s[k] - mx);
    sum = sum + s[k];
  }
  for (int32_t k = 0; k < kRegimes; ++k) w[static_cast<size_t>(k)] = s[k] / sum;
}

// ---- stepFeatures ------------------------------------------------------------------------------------------------------
// Per step: its gaps (after / before, as fractions of the bar), how long / short that is against the mean and the
// median, its class depth, how far it sits from the even grid, and the four curves at its phase. `cons` says how
// well it sits on a beat or half beat, `amb` whether it could as well be heard on the triplet grid.
void stepFeatures(const DrumFigure& fig, const DrumFrame& frame, DrumGrid& g) noexcept {
  const int32_t n = g.n;
  const int32_t P = frame.beats;
  bool hasLong = false, hasShort = false;
  for (int32_t i = 0; i < n; ++i) (fig.cls[static_cast<size_t>(i)] == 0 ? hasLong : hasShort) = true;
  double sorted[kDrumMaxSteps];
  for (int32_t i = 0; i < n; ++i) {
    const size_t s = static_cast<size_t>(i);
    g.t[s] = fig.phase[s];
    const double gap = frac(fig.phase[static_cast<size_t>((i + 1) % n)] - fig.phase[s]);
    g.post[s] = gap != 0.0 ? gap : 1.0;
    sorted[i] = g.post[s];
    // depth: 0 for the long class, 1 for the short one; a figure with one class is all depth 0
    g.depth[s] = static_cast<uint8_t>(hasLong && hasShort && fig.cls[s] != 0 ? 1 : 0);
    g.amp[s] = static_cast<double>(fig.amp[s]);
  }
  std::sort(sorted, sorted + n);
  const double med = sorted[n >> 1];
  const double shortest = sorted[0], longest = sorted[n - 1];
  g.ratio = n < 2 ? 1.0 : longest / shortest;
  const int32_t classes = hasLong && hasShort ? 2 : 1;
  g.lam = longest / shortest > kUnevenRatio
              ? clampd(std::pow(longest / shortest, 1.0 / std::max(1, classes - 1)), kLamMin, kLamMax)
              : kGoldenLam;
  regimeWeights(g.ratio, g.regime);
  metricFields(fig, n, frame, g.regime, g.fields);
  // GL.6: the later group starts inside each beat (an unequal grouping of the beat's sub steps), by step index.
  g.G.fill(0.0);
  g.subAccents = false;
  if (frame.sub > 1 && n == frame.beats * frame.sub && frame.subGroups.count >= 2) {
    bool equal = true;
    for (int32_t k = 1; k < frame.subGroups.count; ++k) equal = equal && frame.subGroups.size[static_cast<size_t>(k)] == frame.subGroups.size[0];
    if (!equal)
      for (int32_t beat = 0; beat < frame.beats; ++beat) {
        int32_t j = 0;
        for (int32_t k = 0; k + 1 < frame.subGroups.count; ++k) {
          j += frame.subGroups.size[static_cast<size_t>(k)];
          g.G[static_cast<size_t>(beat * frame.sub + j)] = 1.0;
        }
        g.subAccents = true;
      }
  }
  const double maxDepth = 1.0;  // lattice: max(deepest depth, 1); with two classes at most that is 1
  const double meanDur = 1.0 / n;
  g.deepest = 0;
  for (int32_t i = 0; i < n; ++i) {
    const size_t s = static_cast<size_t>(i);
    const double ti = g.t[s];
    const double post = g.post[s];
    const double pre = g.post[static_cast<size_t>((i - 1 + n) % n)];
    g.pre[s] = pre;
    g.postN[s] = clampd(post / meanDur / kLongGapMeans, 0.0, 1.0);
    g.shortN[s] = clampd(1.0 - post / meanDur / kShortGapMeans, 0.0, 1.0);
    g.isS[s] = post < med * kShortBelowMedian ? 1 : 0;
    g.isL[s] = post > med * kLongAboveMedian ? 1 : 0;
    g.arrival[s] = (post - pre) / (post + pre);
    g.dN[s] = g.depth[s] / maxDepth;
    g.deepest = std::max(g.deepest, static_cast<int32_t>(g.depth[s]));
    g.dev[s] = cyc(ti - static_cast<double>(i) / n) * n;
    g.W[s] = weightAt(g.fields, ti);
    g.A[s] = fieldAt(g.fields, &DrumBumpFields::starts, ti);
    g.C[s] = fieldAt(g.fields, &DrumBumpFields::counters, ti);
    g.Lf[s] = fieldAt(g.fields, &DrumBumpFields::offbeats, ti);
    const double onBeat = std::abs(cyc(ti * P)) / kOnBeatWidth;
    const double onHalf = std::abs(cyc(ti * (2 * P))) / kOnBeatWidth;
    const double cons = std::max(std::exp(-(onBeat * onBeat)), kOnHalfBeat * std::exp(-(onHalf * onHalf)));
    const double onTriplet = std::abs(cyc(ti * kTripletCells * g.groups)) / kOnBeatWidth;
    const double consT = std::exp(-(onTriplet * onTriplet));
    g.cons[s] = cons;
    g.amb[s] = cons * consT + (1.0 - cons) * (1.0 - consT) * kAmbiguousOff;
  }
}

// ---- The greedy pick every role uses ----------------------------------------------------------------------------------
struct PickRules {
  int32_t lock = -1;                 // a step chosen first, whatever its score (−1: none)
  const uint8_t* blocked = nullptr;  // steps that may not be chosen
  double spacing = 0.0;              // phase: a step closer than this to a chosen one loses `spacingPenalty` per such
  double spacingPenalty = 0.0;
  const int32_t* near = nullptr;     // other steps (kicks, for the snare): closer than kSnareNearKick × spacing …
  int32_t nearCount = 0;
  double nearPenalty = 0.0;          // … loses this per such
  double minScore = kMinScore;
};
// Up to k steps by score, best first; each choice penalises its neighbours. Returns how many (`chosen`, in pick
// order). Lattice `pick`, with the penalties counted when a step is chosen instead of re-scanned (the same values).
int32_t pickSteps(const double* score, int32_t n, const double* t, int32_t k, const PickRules& r, int32_t* chosen) noexcept {
  uint8_t taken[kDrumMaxSteps] = {};
  uint8_t spacingHits[kDrumMaxSteps] = {};
  uint8_t nearHits[kDrumMaxSteps] = {};
  if (r.near != nullptr)
    for (int32_t i = 0; i < n; ++i)
      for (int32_t c = 0; c < r.nearCount; ++c)
        if (std::abs(cyc(t[i] - t[r.near[c]])) < r.spacing * kSnareNearKick) ++nearHits[i];
  int32_t count = 0;
  auto choose = [&](int32_t c) {
    chosen[count++] = c;
    taken[c] = 1;
    if (r.spacing > 0.0)
      for (int32_t i = 0; i < n; ++i)
        if (std::abs(cyc(t[i] - t[c])) < r.spacing) ++spacingHits[i];
  };
  if (r.lock >= 0 && r.lock < n && !(r.blocked != nullptr && r.blocked[r.lock] != 0)) choose(r.lock);
  while (count < k) {
    int32_t best = -1;
    double bestScore = -1e9;
    for (int32_t i = 0; i < n; ++i) {
      if (taken[i] != 0 || (r.blocked != nullptr && r.blocked[i] != 0)) continue;
      double v = score[i];
      for (int32_t h = 0; h < spacingHits[i]; ++h) v -= r.spacingPenalty;
      for (int32_t h = 0; h < nearHits[i]; ++h) v -= r.nearPenalty;
      if (v > bestScore) {
        bestScore = v;
        best = i;
      }
    }
    if (best < 0 || bestScore < r.minScore) break;
    choose(best);
  }
  return count;
}

// ---- The mapping: one function per role, sharing this ----------------------------------------------------------------------
struct Mapping {
  const DrumGrid& g;
  const DrumFeelRow& feel;
  bool even;                 // the Even feel (no pickups)
  double density, ghost, open;
  DrumRng rng;
  DrumRoles& roles;
  const float* mix;  // DS.2: per DrumRole weights (null: all 1)
  double A[kDrumMaxSteps], C[kDrumMaxSteps], Lf[kDrumMaxSteps];  // the fields read at the feel's shift
  uint8_t isKick[kDrumMaxSteps] = {};
  uint8_t isSnare[kDrumMaxSteps] = {};
  int32_t kicks[kDrumMaxSteps];  // the picked kicks (not the pickups): the snare keeps away from them
  int32_t kickCount = 0;
  double tieNoise() noexcept { return rng.next() * kTieNoise; }
  // DS.2: a role's weight (exactly 1 when neutral: the counts are then what they were).
  double w(DrumRole r) const noexcept { return mix != nullptr ? static_cast<double>(mix[static_cast<size_t>(r)]) : 1.0; }
};

// Kick: the steps with the best A (the Depth feel: the long class first), a long gap after, on a beat. One per beat
// group × Density (+1 for Push / Tension; Timeline: one). Step 0 is locked unless the feel is very late. Shuffled
// and dotted figures add soft pickups: a short step right before a kick.
void pickAnchors(Mapping& m) noexcept {
  const DrumGrid& g = m.g;
  const int32_t n = g.n;
  double score[kDrumMaxSteps];
  for (int32_t i = 0; i < n; ++i) {
    const double base = m.feel.fractal ? kDepthKickShallow * (1.0 - g.dN[i]) + kDepthKickA * m.A[i]
                                       : kKickA * m.A[i] + kKickLongGap * g.postN[i] + kKickShallow * (1.0 - g.dN[i]) +
                                             kKickOnBeat * g.cons[i];
    score[i] = base + kKickArrival * m.feel.arr * g.arrival[i] + m.tieNoise();
    if (g.subAccents) score[i] += kKickSubStart * g.G[i];  // GL.6
  }
  const double kickW = m.w(DrumRole::Kick);
  if (!(kickW > 0.0)) return;  // DS.2: the kick mixed out
  // One per A start (lattice: one per group; GL.6 Starts: the even-numbered group starts) × Density.
  const int32_t anchors = g.fields.onBeats.starts.count;
  const int32_t want = m.feel.timeline ? 1 : std::max(1, roundToInt(anchors * m.density * kickW + (m.feel.extraKick ? 1 : 0)));
  PickRules rules;
  rules.lock = m.feel.tau < kNoLockTau ? 0 : -1;
  rules.spacing = kKickSpacing / g.beats;
  rules.spacingPenalty = kKickSpacingPenalty;
  m.kickCount = pickSteps(score, n, g.t.data(), want, rules, m.kicks);
  for (int32_t k = 0; k < m.kickCount; ++k) {
    const int32_t i = m.kicks[k];
    m.isKick[i] = 1;
    m.roles.anchor[static_cast<size_t>(i)] = static_cast<float>(kKickVel + kKickVelA * g.A[i]);
  }
  const int32_t pickups =
      roundToInt((g.regime[kShuffle] + g.regime[kDotted]) * kPickupShare * anchors * m.density * kickW * (m.even ? 0 : 1));
  if (pickups == 0) return;
  for (int32_t i = 0; i < n; ++i)
    score[i] = m.isKick[i] == 0 && g.isS[i] != 0 && m.isKick[(i + 1) % n] != 0
                   ? kPickupBase + kPickupShort * g.shortN[i] + m.tieNoise()
                   : -1.0;
  PickRules pickupRules;
  pickupRules.minScore = kPickupMinScore;
  int32_t chosen[kDrumMaxSteps];
  const int32_t got = pickSteps(score, n, g.t.data(), pickups, pickupRules, chosen);
  for (int32_t k = 0; k < got; ++k) {
    m.isKick[chosen[k]] = 1;
    m.roles.anchor[static_cast<size_t>(chosen[k])] = static_cast<float>(kPickupVel + kPickupVelRand * m.rng.next());
  }
}

// Snare: the steps with the best C, never on a kick and pushed away from the picked kicks. One per beat group that
// has a back beat × Density (Timeline: one).
void pickCounters(Mapping& m) noexcept {
  const DrumGrid& g = m.g;
  const int32_t n = g.n;
  double score[kDrumMaxSteps];
  for (int32_t i = 0; i < n; ++i) {
    const double base = m.feel.fractal ? kDepthSnareClass + kDepthSnareC * m.C[i]
                                       : kSnareC * m.C[i] + kSnareOnBeat * g.cons[i] + kSnareShallow * (1.0 - g.dN[i]) +
                                             kSnareLongGap * g.postN[i];
    score[i] = base + m.tieNoise();
  }
  const double snareW = m.w(DrumRole::Snare);
  if (!(snareW > 0.0)) return;  // DS.2
  const int32_t want = m.feel.timeline ? 1 : std::max(1, roundToInt(std::max(1, g.fields.strongCounters) * m.density * snareW));
  PickRules rules;
  rules.blocked = m.isKick;
  rules.spacing = kKickSpacing / g.beats;
  rules.spacingPenalty = kKickSpacingPenalty;
  rules.near = m.kicks;
  rules.nearCount = m.kickCount;
  rules.nearPenalty = kSnareNearKickPenalty;
  int32_t chosen[kDrumMaxSteps];
  const int32_t got = pickSteps(score, n, g.t.data(), want, rules, chosen);
  for (int32_t k = 0; k < got; ++k) {
    m.isSnare[chosen[k]] = 1;
    m.roles.counter[static_cast<size_t>(chosen[k])] = static_cast<float>(kSnareVel + kSnareVelC * g.C[chosen[k]]);
  }
}

// Ghost snares: steps that are neither kick nor snare, best when short, weak (low W) and right before a kick / snare
// (Laid back: right after). Count = Ghosts × the feel's amount × steps × kGhostsPerStep.
void pickGhosts(Mapping& m) noexcept {
  const DrumGrid& g = m.g;
  const int32_t n = g.n;
  auto structural = [&](int32_t i) { return m.isKick[i] != 0 || m.isSnare[i] != 0; };
  const double shortBonus = kGhostShortTempered * g.regime[kTempered] + kGhostShortShuffle * g.regime[kShuffle] +
                            kGhostShortDotted * g.regime[kDotted];
  double score[kDrumMaxSteps];
  for (int32_t i = 0; i < n; ++i) {
    if (structural(i)) {
      score[i] = -1.0;
      continue;
    }
    const bool neighbour = m.feel.ghostAfter ? structural((i - 1 + n) % n) : structural((i + 1) % n);
    score[i] = kGhostNeighbour * (neighbour ? 1.0 : 0.0) * (kGhostNeighbourBase + kGhostNeighbourShort * g.shortN[i]) +
               kGhostWeak * (1.0 - g.W[i]) + kGhostDeep * g.dN[i] + kGhostRand * m.rng.next() +
               g.isS[i] * shortBonus * (neighbour ? 1.0 : kGhostShortAlone);
    if (g.subAccents) score[i] += kGhostSubStart * g.G[i];  // GL.6
  }
  const int32_t want = roundToInt(m.ghost * m.w(DrumRole::Snare) * m.feel.ghost * n * kGhostsPerStep);
  PickRules rules;
  rules.spacing = kGhostSpacing / g.beats;
  rules.spacingPenalty = kGhostSpacingPenalty;
  rules.minScore = kGhostMinScore;
  int32_t chosen[kDrumMaxSteps];
  const int32_t got = pickSteps(score, n, g.t.data(), want, rules, chosen);
  for (int32_t k = 0; k < got; ++k)
    m.roles.ghost[static_cast<size_t>(chosen[k])] = static_cast<float>(kGhostVel + kGhostVelRand * m.rng.next());
}

// Open hat: the steps with the best Lf (between beats), early against the even grid, with a long gap after, not on
// a snare (or kick). One per two beat groups × Density × the feel's amount × Open.
void pickLifts(Mapping& m) noexcept {
  const DrumGrid& g = m.g;
  const int32_t n = g.n;
  double score[kDrumMaxSteps];
  for (int32_t i = 0; i < n; ++i)
    score[i] = kLiftLf * m.Lf[i] + kLiftEarly * clampd(-g.dev[i], 0.0, 1.0) + kLiftLongGap * g.postN[i] -
               (m.isSnare[i] != 0 ? kLiftOnSnare : 0.0) - (m.isKick[i] != 0 ? kLiftOnKick : 0.0) + m.tieNoise() +
               (g.subAccents ? kLiftSubStart * g.G[i] : 0.0);  // GL.6
  const int32_t want = std::max(0, roundToInt(g.groups * kLiftsPerGroup * m.density * m.w(DrumRole::OpenHat) * m.feel.lift * m.open));
  PickRules rules;
  rules.spacing = kLiftSpacing / g.beats;
  rules.spacingPenalty = kLiftSpacingPenalty;
  rules.minScore = kLiftMinScore;
  int32_t chosen[kDrumMaxSteps];
  const int32_t got = pickSteps(score, n, g.t.data(), want, rules, chosen);
  for (int32_t k = 0; k < got; ++k)
    m.roles.lift[static_cast<size_t>(chosen[k])] = static_cast<float>(kLiftVel + kLiftVelLf * m.Lf[chosen[k]]);
}

// Keeper (hat / ride) and shaker: every step, except open-hat steps; dense figures keep only weighty steps, Deep
// feels only the short class and the strongest beats, dotted figures drop their short steps. The keeper's velocity
// follows W (Push / Tension: Lf, the off-beats), the shaker's is loud where W is weak; short steps are softer the
// more swung the figure is.
void keeperFlow(Mapping& m) noexcept {
  const DrumGrid& g = m.g;
  const int32_t n = g.n;
  const int32_t P = g.beats;
  const double shortPen = kShortPenLilt * g.regime[kLilt] + kShortPenTempered * g.regime[kTempered] +
                          kShortPenShuffle * g.regime[kShuffle] + kShortPenDotted * g.regime[kDotted];
  for (int32_t i = 0; i < n; ++i) {
    const size_t s = static_cast<size_t>(i);
    bool on = n <= kDenseStepsPerBeat * P ? true : g.W[s] > kDenseKeepWeight || g.depth[s] < g.deepest || g.G[s] > 0.0;
    if (m.feel.flow == DrumFlow::Deep && n > kDeepStepsPerBeat * P)
      on = g.depth[s] >= std::max(1, g.deepest - 1) || g.W[s] > kDeepKeepWeight;
    if (m.roles.lift[s] > 0.0f) on = false;
    const double pen = g.isS[s] * shortPen;
    if (g.isS[s] != 0 && g.regime[kDotted] > kDottedDropsShort) on = false;
    if (!on) continue;
    // GL.6: a later group start inside the beat is accented (as strong as kKeeperSubAccent, or W where that is more)
    const double weight = g.subAccents ? std::max(g.W[s], kKeeperSubAccent * g.G[s]) : g.W[s];
    const double env = 0.5 * g.amp[s] + 0.5 * weight;
    m.roles.flow[s] = static_cast<float>(
        (m.feel.flow == DrumFlow::Off ? kFlowVel + kFlowVelEnv * g.Lf[s] : kFlowVel + kFlowVelEnv * env) * (1.0 - pen));
    m.roles.flow2[s] = static_cast<float>((kShakerVel + kShakerVelWeak * (1.0 - g.W[s])) * (1.0 - kShakerShortPen * pen));
  }
}

// k of n evenly spread, written twice in a row (so a rotation is a plain offset): 1 where the pattern plays.
struct EvenPattern {
  uint8_t on[2 * kDrumMaxSteps];
  EvenPattern(int32_t k, int32_t n) noexcept {
    for (int32_t i = 0; i < n; ++i) on[i] = on[i + n] = static_cast<uint8_t>((i + 1) * k / n - i * k / n != 0 ? 1 : 0);
  }
  // step i of the pattern rotated by r (0 ≤ r < n)
  bool at(int32_t i, int32_t r, int32_t n) const noexcept { return on[i - r + n] != 0; }
};

// Perc 1 and Perc 2: an even pattern of k hits in n steps (k from Density and the feel), tried at every rotation;
// the best rotation wins. Perc 1 likes off-beat, displaced steps and avoids kicks / snares; Perc 2 likes ambiguous
// and weak steps and avoids Perc 1.
void rotateColor(Mapping& m) noexcept {
  const DrumGrid& g = m.g;
  const int32_t n = g.n;
  auto bestRotation = [&](const EvenPattern& pattern, const double* fit) {
    int32_t best = 0;
    double bestFit = -1e9;
    for (int32_t r = 0; r < n; ++r) {
      double v = 0.0;
      for (int32_t i = 0; i < n; ++i)
        if (pattern.at(i, r, n)) v += fit[i];
      v += m.tieNoise();
      if (v > bestFit) {
        bestFit = v;
        best = r;
      }
    }
    return best;
  };
  double fit[kDrumMaxSteps];
  for (int32_t i = 0; i < n; ++i)
    fit[i] = kPercOffBeat * (1.0 - g.cons[i]) + kPercLf * g.Lf[i] + kPercDisplaced * std::min(1.0, std::abs(g.dev[i])) +
             kPercShallow * (1.0 - g.dN[i]) - kPercOnKick * m.isKick[i] - kPercOnSnare * m.isSnare[i] -
             kPercShortDotted * g.isS[i] * g.regime[kDotted] + (g.subAccents ? kPercSubStart * g.G[i] : 0.0);  // GL.6
  const double percW = m.w(DrumRole::Perc), perc2W = m.w(DrumRole::Perc2);
  const int32_t k1 = static_cast<int32_t>(clampd(
      jsRound(n * (m.feel.timeline ? kPercShareTimeline : kPercShare) * m.density * percW * m.feel.color), 1.0, std::max(1, n - 1)));
  const EvenPattern perc(k1, n);
  const int32_t r1 = bestRotation(perc, fit);
  for (int32_t i = 0; i < n; ++i)
    if (percW > 0.0 && perc.at(i, r1, n))
      m.roles.color[static_cast<size_t>(i)] = static_cast<float>(kPercVel + kPercVelLf * g.Lf[i] + kPercVelRand * m.rng.next());
  for (int32_t i = 0; i < n; ++i)
    fit[i] = kPerc2Ambiguous * g.amb[i] + kPerc2Weak * (1.0 - g.W[i]) -
             kPerc2OnPerc * (m.roles.color[static_cast<size_t>(i)] > 0.0f ? 1.0 : 0.0) - kPerc2OnKick * m.isKick[i] -
             kPerc2OnSnare * m.isSnare[i];
  const int32_t k2 = static_cast<int32_t>(clampd(jsRound(n * kPerc2Share * m.density * perc2W), 1.0, std::max(1, n - 1)));
  const EvenPattern perc2(k2, n);
  const int32_t r2 = bestRotation(perc2, fit);
  for (int32_t i = 0; i < n; ++i)
    if (perc2W > 0.0 && perc2.at(i, r2, n))
      m.roles.color2[static_cast<size_t>(i)] = static_cast<float>(kPerc2Vel + kPerc2VelRand * m.rng.next());
}

// Tom: the best remaining A steps (second anchors), off kick and snare, favouring the bar's last beat. One per two
// beat groups × Density.
void pickToms(Mapping& m) noexcept {
  const DrumGrid& g = m.g;
  const int32_t n = g.n;
  double score[kDrumMaxSteps];
  for (int32_t i = 0; i < n; ++i)
    score[i] = m.isKick[i] != 0 || m.isSnare[i] != 0
                   ? -1.0
                   : kTomA * m.A[i] + kTomLastBeat * (g.t[i] > 1.0 - 1.0 / g.beats ? 1.0 : 0.0) + kTomLongGap * g.postN[i] +
                         m.tieNoise();
  PickRules rules;
  rules.spacing = kTomSpacing / g.beats;
  rules.spacingPenalty = kTomSpacingPenalty;
  rules.minScore = kTomMinScore;
  int32_t chosen[kDrumMaxSteps];
  const double tomW = m.w(DrumRole::Tom);
  if (!(tomW > 0.0)) return;  // DS.2 (the fills keep their toms)
  const int32_t got = pickSteps(score, n, g.t.data(), std::max(1, roundToInt(g.groups * kTomsPerGroup * m.density * tomW)), rules, chosen);
  for (int32_t k = 0; k < got; ++k)
    m.roles.anchor2[static_cast<size_t>(chosen[k])] = static_cast<float>(kTomVel + kTomVelA * g.A[chosen[k]]);
}

// ---- The bar's events ----------------------------------------------------------------------------------------------------
enum class Kind : uint8_t { Step, Fill, Ornament };
// An Event's flags are DrumEvent's own bits (kDrumEventGhost / Foot / KeeperGhost); the Fill and Ornament bits are
// its `kind` until finishBar writes them.
constexpr uint8_t kGhost = kDrumEventGhost, kFoot = kDrumEventFoot, kKeeperGhost = kDrumEventKeeperGhost;
struct Event {  // no default values: Events holds 512 of them, filled by add()
  double t;           // phase
  double vel;
  double jitMs;       // humanise
  double flamMs;
  double parentFrac;
  int16_t step;       // −1: between steps
  int16_t parent;     // an ornament's step, −1: none
  DrumRole row;
  Kind kind;
  uint8_t flags;
  uint8_t tom;
};
struct Events {
  Event e[kDrumMaxEvents];  // only e[0 … n) is meaningful
  int32_t n = 0;
  bool truncated = false;
  Event* add(double t, DrumRole row, double vel, int32_t step, Kind kind) noexcept {
    if (n >= kDrumMaxEvents) {
      truncated = true;
      return nullptr;
    }
    Event& ev = e[n++];
    ev = Event{t, vel, 0.0, 0.0, 0.0, static_cast<int16_t>(step), -1, row, kind, 0, 0};
    return &ev;
  }
  Event* addClamped(double t, DrumRole row, double vel, int32_t step, Kind kind) noexcept {
    return add(t, row, clampd(vel, kMinVel, 1.0), step, kind);
  }
  template <class Pred>
  int32_t removeIf(Pred drop) noexcept {  // keeps the order of the rest
    int32_t w = 0;
    for (int32_t r = 0; r < n; ++r) {
      if (drop(e[r])) continue;
      if (w != r) e[w] = e[r];
      ++w;
    }
    const int32_t removed = n - w;
    n = w;
    return removed;
  }
};

// Stable merge sort of indices (JavaScript's sort is stable; the order of equal events decides later draws).
template <class Less>
void stableSort(uint16_t* a, int32_t n, Less less) noexcept {
  uint16_t buffer[kDrumMaxEvents];
  uint16_t* src = a;
  uint16_t* dst = buffer;
  for (int32_t width = 1; width < n; width *= 2) {
    for (int32_t lo = 0; lo < n; lo += 2 * width) {
      const int32_t mid = std::min(lo + width, n), hi = std::min(lo + 2 * width, n);
      int32_t i = lo, j = mid, k = lo;
      while (i < mid && j < hi) dst[k++] = less(src[j], src[i]) ? src[j++] : src[i++];
      while (i < mid) dst[k++] = src[i++];
      while (j < hi) dst[k++] = src[j++];
    }
    std::swap(src, dst);
  }
  if (src != a) std::copy(src, src + n, a);
}
// Reorders the events so that new[i] = old[order[i]] (in place, cycle by cycle; `order` is used up).
void applyOrder(Events& ev, uint16_t* order) noexcept {
  for (int32_t s = 0; s < ev.n; ++s) {
    if (order[s] == s) continue;
    const Event first = ev.e[s];
    int32_t j = s;
    while (order[j] != s) {
      const int32_t from = order[j];
      ev.e[j] = ev.e[from];
      order[j] = static_cast<uint16_t>(j);
      j = from;
    }
    ev.e[j] = first;
    order[j] = static_cast<uint16_t>(j);
  }
}
template <class Less>
void sortEvents(Events& ev, Less less) noexcept {
  uint16_t order[kDrumMaxEvents];
  for (int32_t k = 0; k < ev.n; ++k) order[k] = static_cast<uint16_t>(k);
  stableSort(order, ev.n, [&](uint16_t a, uint16_t b) { return less(ev.e[a], ev.e[b]); });
  applyOrder(ev, order);
}

constexpr bool isKeeperRow(DrumRole r) noexcept { return r == DrumRole::Hat || r == DrumRole::Ride || r == DrumRole::Bell; }
constexpr bool isCymbal(DrumRole r) noexcept { return isKeeperRow(r) || r == DrumRole::OpenHat; }

// Lattice's row names: their hash seeds a row's flam share, their alphabetical order is the order of events at one
// phase. Indexed by DrumRole.
constexpr std::string_view kRowName[kDrumRoleCount] = {"kick", "snare", "hat",  "openhat", "ride",  "bell",
                                                       "tom",  "perc",  "perc2", "shaker",  "crash"};
constexpr uint32_t rowHash(std::string_view name) noexcept {
  uint32_t h = 7;
  for (const char c : name) h = drumHash(h, static_cast<uint32_t>(c));
  return h;
}
constexpr std::array<uint32_t, kDrumRoleCount> makeRowHashes() noexcept {
  std::array<uint32_t, kDrumRoleCount> h{};
  for (int32_t r = 0; r < kDrumRoleCount; ++r) h[static_cast<size_t>(r)] = rowHash(kRowName[r]);
  return h;
}
constexpr std::array<uint32_t, kDrumRoleCount> kRowHash = makeRowHashes();
constexpr uint8_t kRowOrder[kDrumRoleCount] = {3, 9, 2, 4, 7, 0, 10, 5, 6, 8, 1};  // rank of kRowName, alphabetical

// Everything the bar stages share.
struct Bar {
  const DrumGrid& g;
  const DrumFeelRow& feel;
  DrumKitShape kit;
  DrumRole keeper;
  double barMs;
  double density, open, subdivide, fillBeats, flam, humanise;
  double variation;   // drumPhraseVariation of the bar
  DrumLane lane[2];
  bool linear;
  uint32_t songSeed;  // one per Seed
  uint32_t barSeed;   // one per Seed and bar of the phrase
  Events& ev;
  DrumBar& out;
};

// The role rows become events, step by step (lattice order: kick, snare, ghost, keeper, open hat, foot hat, shaker,
// perc 1, perc 2, tom). A Ride keeper plays a bell on some off-beat steps (seeded per Seed, the same every bar) and
// a foot hat under each snare; with enough Open its open hats become bells.
void layRoles(Bar& b, const DrumRoles& r) noexcept {
  const DrumGrid& g = b.g;
  const bool ride = b.keeper == DrumRole::Ride;
  const double bell = kBellPerOpen * b.open;
  DrumRng bellRng(drumHash(b.songSeed, kSaltBell));
  for (int32_t i = 0; i < g.n; ++i) {
    const size_t s = static_cast<size_t>(i);
    const double t = g.t[s];
    if (r.anchor[s] != 0.0f) b.ev.addClamped(t, DrumRole::Kick, r.anchor[s], i, Kind::Step);
    if (r.counter[s] != 0.0f) b.ev.addClamped(t, DrumRole::Snare, r.counter[s], i, Kind::Step);
    if (r.ghost[s] != 0.0f)
      if (Event* e = b.ev.addClamped(t, DrumRole::Snare, r.ghost[s], i, Kind::Step)) e->flags = kGhost;
    const bool bellHere = ride && g.Lf[s] > kBellLf && bellRng.next() < bell;
    if (r.flow[s] != 0.0f)
      b.ev.addClamped(t, bellHere ? DrumRole::Bell : b.keeper,
                      bellHere ? kBellVel : static_cast<double>(r.flow[s]) * (ride ? kRideFlowVel : 1.0), i, Kind::Step);
    if (r.lift[s] != 0.0f) {
      if (ride) {
        if (bell > kLiftBellAmount) b.ev.addClamped(t, DrumRole::Bell, kLiftBellVel, i, Kind::Step);
      } else {
        b.ev.addClamped(t, DrumRole::OpenHat, r.lift[s], i, Kind::Step);
      }
    }
    if (ride && r.counter[s] != 0.0f && b.kit.has(DrumRole::Hat))
      if (Event* e = b.ev.addClamped(t, DrumRole::Hat, kFootHatVel, i, Kind::Step)) e->flags = kFoot;
    if (r.flow2[s] != 0.0f) b.ev.addClamped(t, DrumRole::Shaker, r.flow2[s], i, Kind::Step);
    if (r.color[s] != 0.0f) b.ev.addClamped(t, DrumRole::Perc, r.color[s], i, Kind::Step);
    if (r.color2[s] != 0.0f) b.ev.addClamped(t, DrumRole::Perc2, r.color2[s], i, Kind::Step);
    if (r.anchor2[s] != 0.0f)
      if (Event* e = b.ev.addClamped(t, DrumRole::Tom, r.anchor2[s], i, Kind::Step)) e->tom = kTomLowest;
  }
}

// "L steps" / "s steps": a length class set to a role (or Off) loses what the mapping put on its steps and plays
// that role alone. Steps left on Auto are scaled by the figure's own level.
void applyLanes(Bar& b) noexcept {
  const DrumGrid& g = b.g;
  auto laneOf = [&](int32_t step) { return b.lane[g.depth[static_cast<size_t>(step)]]; };
  b.ev.removeIf([&](Event& e) {
    if (laneOf(e.step) != DrumLane::Auto) return true;
    e.vel = clampd(e.vel * (kAmpFloor + kAmpRange * g.amp[static_cast<size_t>(e.step)]), kMinVel, 1.0);
    return false;
  });
  for (int32_t i = 0; i < g.n; ++i) {
    const DrumLane lane = laneOf(i);
    if (lane == DrumLane::Auto || lane == DrumLane::Off) continue;
    const DrumRole role = static_cast<DrumRole>(static_cast<uint8_t>(lane) - static_cast<uint8_t>(DrumLane::FirstRole));
    if (Event* e = b.ev.addClamped(g.t[static_cast<size_t>(i)], role, kLaneVel + kLaneVelAmp * g.amp[static_cast<size_t>(i)], i, Kind::Step))
      if (role == DrumRole::Tom) e->tom = kTomLowest;
  }
}

inline bool isKeeperStepEvent(const Bar& b, const Event& e) noexcept {
  return e.kind == Kind::Step && (e.row == b.keeper || e.row == DrumRole::Bell) && (e.flags & kFoot) == 0;
}

// The keeper splits long steps: a step longer than kSubThreshold mean steps gets one extra, softer keeper note at
// its golden point (the figure's own long : short ratio; GrooveMapper's "split position" at its default). Each long
// step has one seeded number (per Seed and step, the same in every bar); it splits when that is below Subdivide ×
// (0.5 + 0.5 × the bar's phrase variation): the steps that split on a phrase's first bar split in every bar, and
// more join toward the end of each part of the phrase (lattice's `vf`, without its dice).
void subdivideKeeper(Bar& b) noexcept {
  if (!(b.subdivide > 0.0)) return;
  const DrumGrid& g = b.g;
  const double where = 1.0 / g.lam > 0.5 ? 1.0 / g.lam : 1.0 - 1.0 / g.lam;  // the longer part first
  const double share = b.subdivide * (kSubShareBase + kSubShareVariation * b.variation);
  const int32_t stepEvents = b.ev.n;
  for (int32_t k = 0; k < stepEvents; ++k) {
    const Event e = b.ev.e[k];
    if (!isKeeperStepEvent(b, e)) continue;
    const size_t s = static_cast<size_t>(e.step);
    if (g.post[s] <= kSubThreshold / g.n) continue;
    DrumRng rng(drumHash(b.songSeed, kSaltSubdivide, e.step));
    if (rng.next() >= share) continue;
    const double vel = e.vel * kSubVel * (kOrnamentVelMin + kOrnamentVelRange * rng.next());
    if (Event* o = b.ev.addClamped(g.t[s] + where * g.post[s], b.keeper, vel, -1, Kind::Ornament)) {
      o->parent = e.step;
      o->parentFrac = where;
    }
  }
}

// The halving points of [start, start + dur) that leave no piece longer than the slow target, in time order.
void slowSplit(double start, double dur, double barMs, int32_t depth, double* points, int32_t& count) noexcept {
  if (dur * barMs <= kSlowTargetMs * kSlowSlack || count > kSlowMaxNotes || depth >= kSlowMaxDepth) return;
  const double half = dur / 2.0;
  slowSplit(start, half, barMs, depth + 1, points, count);
  points[count++] = start + half;
  slowSplit(start + half, half, barMs, depth + 1, points, count);
}
// Slow tempi: a step the keeper plays that lasts longer than the slow target gets soft keeper notes at its halves
// (quarters, …), unless the keeper already plays there. They are subdivisions too: none at Subdivide 0.
void slowKeeperNotes(Bar& b, DrumRng& barRng) noexcept {
  if (!(b.subdivide > 0.0)) return;
  const DrumGrid& g = b.g;
  const int32_t before = b.ev.n;
  for (int32_t k = 0; k < before; ++k) {
    const Event e = b.ev.e[k];
    if (!isKeeperStepEvent(b, e)) continue;
    const size_t s = static_cast<size_t>(e.step);
    double points[kSlowMaxNotes + kSlowMaxDepth + 2];
    int32_t count = 0;
    slowSplit(g.t[s], g.post[s], b.barMs, 0, points, count);
    for (int32_t q = 0; q < count; ++q) {
      const double x = points[q];
      bool taken = false;
      for (int32_t o = 0; o < b.ev.n && !taken; ++o)
        taken = b.ev.e[o].row == b.keeper && std::abs(b.ev.e[o].t - x) < kSlowTaken;
      if (taken) continue;
      const double vel = kSlowVel * (kOrnamentVelMin + kOrnamentVelRange * barRng.next());
      if (Event* o = b.ev.addClamped(x, b.keeper, vel, -1, Kind::Ornament)) {
        o->parent = e.step;
        o->parentFrac = (x - g.t[s]) / g.post[s];
        o->flags = kKeeperGhost;
      }
    }
  }
}

// The fill's points: the figure's steps from t0 on, plus points grown into the widest gaps (each at the gap's
// golden point, from either end), then points almost on top of the one before dropped. Returns how many.
struct FillPoint {
  double t;
  int32_t step;  // −1: grown
};
constexpr int32_t kMaxFillPoints = 2 * kDrumMaxSteps;
int32_t fillPoints(const DrumGrid& g, double t0, double t1, DrumRng& rng, FillPoint* pts) noexcept {
  int32_t count = 0;
  for (int32_t i = 0; i < g.n; ++i)
    if (g.t[static_cast<size_t>(i)] >= t0 - 1e-9 && g.t[static_cast<size_t>(i)] < t1) pts[count++] = {g.t[static_cast<size_t>(i)], i};
  const int32_t grow = roundToInt(std::min(kFillGrow, 0.5) * 2.0 * std::max(1, count));
  for (int32_t k = 0; k < grow && count < kMaxFillPoints; ++k) {
    // the widest gap between neighbours of: t0, the points after t0, t1 (the first of equals)
    double from = t0, widest = 0.0, prev = t0;
    for (int32_t q = 0; q <= count; ++q) {
      double x = t1;
      if (q < count) {
        if (!(pts[q].t > t0 + 1e-9)) continue;
        x = pts[q].t;
      }
      if (x - prev > widest) {
        widest = x - prev;
        from = prev;
      }
      prev = x;
    }
    if (widest < kFillMinGap) break;
    const double t = from + widest * (rng.next() < 0.5 ? 1.0 / g.lam : 1.0 - 1.0 / g.lam);
    int32_t at = count;  // sorted insert, after equals
    while (at > 0 && pts[at - 1].t > t) {
      pts[at] = pts[at - 1];
      --at;
    }
    pts[at] = {t, -1};
    ++count;
  }
  int32_t kept = 0;
  double before = 0.0;
  for (int32_t q = 0; q < count; ++q) {
    const double t = pts[q].t;
    if (q == 0 || t - before > kFillMerge) pts[kept++] = pts[q];
    before = t;
  }
  return kept;
}

// The fill over [t0, t1): the kit's drums and cymbals there are cleared (shaker and perc play on). Its points are
// thinned by the fill density, then played in hand groups of 2 – 4 notes: the drum changes only between groups
// (snare → toms high to low, by the fill style), group starts are accented, the velocity rises to the end, and some
// group starts get a kick. Lattice order of draws throughout. The caller makes sure the kit has a Snare or a Tom
// (what is cleared is replaced by something that sounds): without a Snare pad the snare groups play Toms too.
void makeFill(Bar& b, double t0, double t1, DrumRng& rng) noexcept {
  const DrumGrid& g = b.g;
  const int32_t P = g.beats;
  const int32_t toms = b.kit.toms;
  const bool snarePad = b.kit.has(DrumRole::Snare) || toms == 0;
  b.ev.removeIf([&](const Event& e) {
    return e.t >= t0 - 1e-9 && e.t < t1 && e.row != DrumRole::Shaker && e.row != DrumRole::Perc && e.row != DrumRole::Perc2;
  });
  FillPoint pts[kMaxFillPoints];
  const int32_t all = fillPoints(g, t0, t1, rng, pts);
  const double fillDensity = clampd(kFillDensityPerDensity * b.density, 0.0, 1.0);
  int32_t count = 0;
  for (int32_t q = 0; q < all; ++q)
    if (q == 0 || q == all - 1 || rng.next() < kFillKeep + kFillKeepDensity * fillDensity) pts[count++] = pts[q];
  if (count == 0) return;
  DrumFillStyle style;
  if (rng.next() < kFillPreferred) {
    style = b.feel.fillPref[static_cast<size_t>(std::floor(rng.next() * b.feel.fillPrefs))];
  } else {
    style = static_cast<DrumFillStyle>(static_cast<int32_t>(std::floor(rng.next() * static_cast<int32_t>(DrumFillStyle::Count))));
  }
  b.out.fillStyle = style;
  // hand groups: a new group starts when the hand is full, or on a beat / shallow step once it has two notes
  int32_t groupStart[kMaxFillPoints + 1];
  int32_t groups = 0;
  int32_t inGroup = 0;
  for (int32_t q = 0; q < count; ++q) {
    const bool onBeat = std::abs(cyc(pts[q].t * P)) < kFillOnBeat;
    const bool onStep = pts[q].step >= 0;
    if (inGroup == 0 || inGroup >= kHandMax || ((onBeat || onStep) && inGroup >= kHandMin)) {
      groupStart[groups++] = q;
      inGroup = 0;
    }
    ++inGroup;
  }
  groupStart[groups] = count;
  const double span = t1 - t0 != 0.0 ? t1 - t0 : 1.0;
  // which drum each group plays
  bool isTom[kMaxFillPoints];
  int32_t tomGroups = 0;
  for (int32_t gi = 0; gi < groups; ++gi) {
    bool tom;
    if (style == DrumFillStyle::Build) {
      tom = !(gi < static_cast<int32_t>(std::ceil(groups * kBuildSnareShare)));
    } else if (style == DrumFillStyle::Call) {
      tom = gi % 2 != 0;
    } else {
      tom = !(style == DrumFillStyle::Down && gi == 0 && groups >= 3);
    }
    if (tom && (toms == 0 || rng.next() > kFillToms)) tom = false;
    if (!snarePad) tom = true;  // (after the draw: the other choices stay what they are with a Snare)
    isTom[gi] = tom;
    tomGroups += tom ? 1 : 0;
  }
  int32_t tomGroup = 0;
  for (int32_t gi = 0; gi < groups; ++gi) {
    uint8_t tomIndex = 0;
    if (isTom[gi]) {  // high → low over the tom groups
      const double pos = tomGroups > 1 ? static_cast<double>(tomGroup * (toms - 1)) / (tomGroups - 1) : static_cast<double>(toms - 1);
      tomIndex = static_cast<uint8_t>(std::min(toms - 1, roundToInt(pos)));
      ++tomGroup;
    }
    const int32_t size = groupStart[gi + 1] - groupStart[gi];
    for (int32_t k = 0; k < size; ++k) {
      const FillPoint& q = pts[groupStart[gi] + k];
      const bool last = gi == groups - 1 && k == size - 1;
      const double progress = (q.t - t0) / span;
      const double vel = kFillVel + kFillVelRise * progress + (k == 0 ? kFillAccent : -kFillInGroupDrop * k) +
                         (last ? kFillLastAccent : 0.0);
      if (Event* e = b.ev.addClamped(q.t, isTom[gi] ? DrumRole::Tom : DrumRole::Snare, vel, q.step, Kind::Fill)) e->tom = tomIndex;
      bool kick;
      if (style == DrumFillStyle::Unison) {
        kick = k == 0 || last;
      } else {
        kick = k == 0 &&
               (q.step >= 0 ? g.A[static_cast<size_t>(q.step)] : fieldAt(g.fields, &DrumBumpFields::starts, q.t)) > kFillKickA &&
               rng.next() < kFillKickChance;
      }
      if (kick) b.ev.add(q.t, DrumRole::Kick, kFillKickVel, q.step, Kind::Fill);
    }
  }
}

// Crash on step i with a kick under it; the step's hats / ride (and, when the crash ends a fill, the fill's own
// notes there) make way.
void placeCrash(Bar& b, int32_t i, bool endsFill) noexcept {
  b.ev.removeIf([&](const Event& e) {
    return e.step == i && ((isCymbal(e.row) && (e.flags & kFoot) == 0) || (endsFill && e.kind == Kind::Fill));
  });
  const double t = b.g.t[static_cast<size_t>(i)];
  b.ev.add(t, DrumRole::Crash, kCrashVel, i, Kind::Step);
  bool kick = false;
  for (int32_t k = 0; k < b.ev.n && !kick; ++k) kick = b.ev.e[k].row == DrumRole::Kick && b.ev.e[k].step == i;
  if (!kick) b.ev.add(t, DrumRole::Kick, kCrashVel, i, Kind::Step);
  b.out.crashStep = static_cast<int16_t>(i);
}

// Where the previous bar's fill resolves in this bar: on the 1 (Even, Backbeat, and the anticipating feels when
// they could not anticipate), on step 1 (Laid back), on the longest-class step near the 1 (Depth), on the first
// perc after the 1 (Timeline); failing those, on the step near the 1 with the most A + C.
int32_t landingStep(const Bar& b) noexcept {
  const DrumGrid& g = b.g;
  const double from = kLandFrom / g.beats, to = kLandTo / g.beats;
  auto inWindow = [&](int32_t i) { return g.t[static_cast<size_t>(i)] > from && g.t[static_cast<size_t>(i)] <= to; };
  const DrumLanding land = b.feel.land;
  if (land == DrumLanding::Depth) {
    int32_t best = -1;
    for (int32_t i = 0; i < g.n; ++i)
      if (inWindow(i) && (best < 0 || g.depth[static_cast<size_t>(i)] < g.depth[static_cast<size_t>(best)])) best = i;
    if (best >= 0) return best;
  }
  if (land == DrumLanding::Timeline) {
    const Event* first = nullptr;
    for (int32_t k = 0; k < b.ev.n; ++k) {
      const Event& e = b.ev.e[k];
      if (e.row == DrumRole::Perc && e.step > 0 && e.kind == Kind::Step && (first == nullptr || e.t < first->t)) first = &e;
    }
    if (first != nullptr) return first->step;
  }
  if (land == DrumLanding::Late) return std::min(1, g.n - 1);
  if (land == DrumLanding::One || land == DrumLanding::Anticipate) return 0;
  int32_t best = -1;
  for (int32_t i = 0; i < g.n; ++i) {
    const size_t s = static_cast<size_t>(i);
    if (inWindow(i) && (best < 0 || g.A[s] + g.C[s] > g.A[static_cast<size_t>(best)] + g.C[static_cast<size_t>(best)])) best = i;
  }
  return best >= 0 ? best : std::min(1, g.n - 1);
}

// Timing and velocity jitter, per event in the order the events were made (seeded per bar of the phrase).
void humanise(Bar& b) noexcept {
  DrumRng rng(drumHash(b.barSeed, kSaltHumanise));
  const double timeMs = kHumaniseMs * b.humanise;
  const double velAmount = kHumaniseVel * b.humanise;
  for (int32_t k = 0; k < b.ev.n; ++k) {
    Event& e = b.ev.e[k];
    e.jitMs = rng.gauss() * timeMs;
    e.vel = clampd(e.vel * (1.0 + rng.gauss() * velAmount * kHumaniseVelScale), kMinVel, 1.0);
  }
}

// The previous bar's crash anticipated this bar's 1 and is held through it: the 1's kick, crash and cymbals rest.
void tieThroughOne(Bar& b) noexcept {
  b.ev.removeIf([](const Event& e) {
    return e.step == 0 && (e.row == DrumRole::Kick || e.row == DrumRole::Crash || isCymbal(e.row)) && (e.flags & kFoot) == 0;
  });
  b.out.tied = true;
}

// Of the events `select` picks, those closer than minMs to a more important one (lower `priority`; ties: earlier in
// the bar) are dropped.
template <class Select, class Priority>
void thinRow(Bar& b, double minMs, Select select, Priority priority) noexcept {
  uint16_t cand[kDrumMaxEvents];
  double prio[kDrumMaxEvents];
  int32_t m = 0;
  for (int32_t k = 0; k < b.ev.n; ++k)
    if (select(b.ev.e[k])) {
      prio[k] = priority(b.ev.e[k]);
      cand[m++] = static_cast<uint16_t>(k);
    }
  if (m < 2) return;
  stableSort(cand, m, [&](uint16_t x, uint16_t y) { return prio[x] < prio[y]; });
  const double minT = minMs / b.barMs;
  uint16_t kept[kDrumMaxEvents];
  bool drop[kDrumMaxEvents] = {};
  int32_t nKept = 0;
  for (int32_t c = 0; c < m; ++c) {
    const double t = b.ev.e[cand[c]].t;
    bool clear = true;
    for (int32_t k = 0; k < nKept && clear; ++k) clear = std::abs(cyc(b.ev.e[kept[k]].t - t)) >= minT - 1e-9;
    if (clear) {
      kept[nKept++] = cand[c];
    } else {
      drop[cand[c]] = true;
    }
  }
  if (nKept == m) return;
  int32_t index = 0;
  b.out.thinned += b.ev.removeIf([&](const Event&) { return drop[index++]; });
}

// Tempo thinning: each row has a minimum time between its notes (keeper 95 ms, perc / open hat / toms 110, ghosts
// 66, snares + fill toms 50, all ornaments together 45). What is too close is dropped, the long class and strong
// steps last, ornaments first.
void thinByTempo(Bar& b) noexcept {
  const DrumGrid& g = b.g;
  auto stepRank = [&](const Event& e) {  // lower = kept first: the long class, then the strong steps; ornaments last
    return e.kind == Kind::Step && e.step >= 0
               ? g.depth[static_cast<size_t>(e.step)] * kRankShort - g.W[static_cast<size_t>(e.step)] * kRankWeight
               : kRankBetweenSteps + ((e.flags & kKeeperGhost) != 0 ? kRankSlowNote : 0.0);
  };
  auto ghost = [](const Event& e) { return (e.flags & kGhost) != 0; };
  thinRow(b, kThinKeeperMs, [](const Event& e) { return isKeeperRow(e.row) && (e.flags & kFoot) == 0; }, stepRank);
  thinRow(b, kThinKeeperMs, [](const Event& e) { return e.row == DrumRole::Shaker; }, stepRank);
  thinRow(b, kThinOtherMs, [](const Event& e) { return e.row == DrumRole::Perc; }, stepRank);
  thinRow(b, kThinOtherMs, [](const Event& e) { return e.row == DrumRole::Perc2; }, stepRank);
  thinRow(b, kThinOtherMs, [](const Event& e) { return e.row == DrumRole::OpenHat; }, stepRank);
  thinRow(b, kThinOtherMs, [](const Event& e) { return e.row == DrumRole::Tom && e.kind != Kind::Fill; }, stepRank);
  thinRow(b, kThinOtherMs * kThinGhostShare, [&](const Event& e) { return e.row == DrumRole::Snare && ghost(e); }, stepRank);
  thinRow(
      b, kThinFillMs, [](const Event& e) { return e.row == DrumRole::Snare || (e.row == DrumRole::Tom && e.kind == Kind::Fill); },
      [&](const Event& e) {
        return (ghost(e) ? kRankSnareGhost : 0.0) + (e.kind == Kind::Fill ? kRankSnareFill : 0.0) + stepRank(e) * kRankTie;
      });
  // the ornaments as one stream: everything decorative that does not sound together with a kick / snare / crash
  double structural[kDrumMaxEvents];
  int32_t nStructural = 0;
  for (int32_t k = 0; k < b.ev.n; ++k) {
    const Event& e = b.ev.e[k];
    if (e.row == DrumRole::Kick || e.row == DrumRole::Crash || (e.row == DrumRole::Snare && !ghost(e))) structural[nStructural++] = e.t;
  }
  auto ornament = [&](const Event& e) {
    if (!(ghost(e) || e.kind == Kind::Ornament || e.row == DrumRole::Perc || e.row == DrumRole::Perc2 || e.row == DrumRole::Shaker))
      return false;
    for (int32_t k = 0; k < nStructural; ++k)
      if (std::abs(structural[k] - e.t) < kSameMoment) return false;
    return true;
  };
  thinRow(b, kThinOrnamentMs, ornament, [&](const Event& e) {
    return (ghost(e) ? kRankOrnGhost : 0.0) + ((e.flags & kKeeperGhost) != 0 ? kRankOrnSlowNote : 0.0) +
           (e.kind == Kind::Ornament ? kRankOrnBetweenSteps : 0.0) + (e.row == DrumRole::Perc ? 0.0 : kRankOrnNotPerc) +
           stepRank(e) * kRankTie;
  });
}

// Linear: one drum at a time. Events closer than 12 ms to a more important one are dropped; importance: kick,
// snare, crash, tom, open hat, perc 1 / bell, keeper, perc 2, shaker, ghost.
void applyLinear(Bar& b) noexcept {
  auto importance = [](const Event& e) {
    if (e.row == DrumRole::Kick) return static_cast<int32_t>(kLinearKick);
    if (e.row == DrumRole::Snare && (e.flags & kGhost) == 0) return static_cast<int32_t>(kLinearSnare);
    if (e.row == DrumRole::Crash) return static_cast<int32_t>(kLinearCrash);
    if (e.row == DrumRole::Tom) return static_cast<int32_t>(kLinearTom);
    if (e.row == DrumRole::OpenHat) return static_cast<int32_t>(kLinearOpenHat);
    if (e.row == DrumRole::Perc || e.row == DrumRole::Bell) return static_cast<int32_t>(kLinearPercBell);
    if (isKeeperRow(e.row)) return static_cast<int32_t>(kLinearKeeper);
    if (e.row == DrumRole::Perc2) return static_cast<int32_t>(kLinearPerc2);
    if (e.row == DrumRole::Shaker) return static_cast<int32_t>(kLinearShaker);
    return static_cast<int32_t>(kLinearGhost);  // (what is left: a ghost snare)
  };
  sortEvents(b.ev, [&](const Event& x, const Event& y) { return importance(x) > importance(y); });
  const double tol = kLinearMs / b.barMs;
  int32_t kept = 0;
  for (int32_t k = 0; k < b.ev.n; ++k) {
    const double t = b.ev.e[k].t;
    bool clash = false;
    for (int32_t j = 0; j < kept && !clash; ++j) clash = std::abs(cyc(b.ev.e[j].t - t)) < tol;
    if (clash) continue;
    if (kept != k) b.ev.e[kept] = b.ev.e[k];
    ++kept;
  }
  b.ev.n = kept;
}

inline double coupleOf(const DrumCouple& c, DrumRole r) noexcept {
  switch (r) {
    case DrumRole::Kick: return c.kick;
    case DrumRole::Snare: return c.snare;
    case DrumRole::Hat:
    case DrumRole::Ride:
    case DrumRole::Bell: return c.keeper;
    case DrumRole::OpenHat: return c.open;
    case DrumRole::Tom: return c.tom;
    case DrumRole::Perc: return c.perc;
    case DrumRole::Perc2: return c.perc2;
    case DrumRole::Shaker: return c.shaker;
    case DrumRole::Crash: return c.crash;
    case DrumRole::Count: break;
  }
  return 0.0;
}

// Flams: where two or more different drums share a step, each is moved off the step by its feel's direction
// (− early, + late) × the flam width (at most 60 ms or 0.3 of the shorter neighbouring gap) × Flam × the row's own
// fixed share (so a row always flams the same way on a step) with a little seeded variation.
void coupleFlams(Bar& b) noexcept {
  if (!(b.flam > 0.0)) return;
  const DrumGrid& g = b.g;
  // the step events, grouped by step (in their current order within a step)
  uint16_t rows[kDrumMaxSteps] = {};
  uint16_t start[kDrumMaxSteps + 1] = {};
  for (int32_t k = 0; k < b.ev.n; ++k) {
    const Event& e = b.ev.e[k];
    if (e.step < 0 || e.kind != Kind::Step) continue;
    rows[e.step] = static_cast<uint16_t>(rows[e.step] | 1u << static_cast<uint32_t>(e.row));
    ++start[e.step + 1];
  }
  for (int32_t i = 0; i < g.n; ++i) start[i + 1] = static_cast<uint16_t>(start[i + 1] + start[i]);
  uint16_t members[kDrumMaxEvents];
  uint16_t fillAt[kDrumMaxSteps];
  for (int32_t i = 0; i < g.n; ++i) fillAt[i] = start[i];
  for (int32_t k = 0; k < b.ev.n; ++k) {
    const Event& e = b.ev.e[k];
    if (e.step < 0 || e.kind != Kind::Step) continue;
    members[fillAt[e.step]++] = static_cast<uint16_t>(k);
  }
  DrumRng rng(drumHash(b.barSeed, kSaltFlam));
  for (int32_t i = 0; i < g.n; ++i) {
    if (std::popcount(rows[i]) < 2) continue;
    const size_t s = static_cast<size_t>(i);
    const double width = std::min(kFlamCapMs, kFlamFrac * std::min(g.pre[s], g.post[s]) * b.barMs);
    for (int32_t q = start[i]; q < start[i + 1]; ++q) {
      Event& e = b.ev.e[members[q]];
      const double dir = coupleOf(b.feel.couple, e.row);
      const double share = kFlamBase + kFlamRowSpread * (drumHash(kRowHash[static_cast<size_t>(e.row)], i, kSaltFlamRow) / 4294967296.0);
      e.flamMs = dir * width * b.flam * (share + rng.gauss() * kFlamVary * kFlamVaryScale);
    }
  }
}

// The bar as the caller reads it: by phase, then in the fixed row order; every between-step event knows the step it
// sits in.
// DS.2: the per-drum pages that act on the made bar, in this order — (0) Density 0: none of the drum's notes (its fill
// and ornament notes too; the pick stages already made none of its own); (1) Density of a row every step fills (the keeper:
// Hat, Ride, Bell; the Shaker; the Crash) below 1: of its notes only the round(count × weight) loudest stay (ties: the
// earlier); (2) Bars: a drum outside its bars of the phrase plays nothing there; (3) Chance below 1: each note stays
// when a draw seeded by (Seed, bar of the phrase, drum, its index in its row) is under it — the same notes every
// time. Nothing here when every page is neutral (the bar is exactly what it was). Bounded: a pass per drum over the
// bar's events.
void applyPages(Bar& b, const DrumParams& p, int32_t barInPhrase) noexcept {
  constexpr uint32_t kSaltChance = 29;
  const uint32_t bit = 1u << static_cast<uint32_t>(barInPhrase % kDrumRegionBars);
  for (int32_t r = 0; r < kDrumRoleCount; ++r) {
    const auto role = static_cast<DrumRole>(r);
    const float w = p.mix[static_cast<size_t>(r)];
    const bool filled = isKeeperRow(role) || role == DrumRole::Shaker || role == DrumRole::Crash;
    const bool inBars = (p.bars[static_cast<size_t>(r)] & bit) != 0;
    const float chance = p.chance[static_cast<size_t>(r)];
    const bool off = !(w > 0.0f);  // mixed out: none of its notes (the fills' and the ornaments' too)
    if ((!filled || w >= 1.0f) && !off && inBars && chance >= 1.0f) continue;
    // (1) the loudest round(count × w) of a filled row
    bool drop[kDrumMaxEvents] = {};
    if (filled && w < 1.0f) {
      uint16_t idx[kDrumMaxEvents];
      int32_t m = 0;
      for (int32_t k = 0; k < b.ev.n; ++k)
        if (b.ev.e[k].row == role) idx[m++] = static_cast<uint16_t>(k);
      stableSort(idx, m, [&](uint16_t x, uint16_t y) { return b.ev.e[x].vel > b.ev.e[y].vel; });
      const int32_t keep = roundToInt(static_cast<double>(m) * static_cast<double>(w));
      for (int32_t k = keep; k < m; ++k) drop[idx[k]] = true;
    }
    // (2) the bars, (3) the chance
    int32_t nth = 0;
    for (int32_t k = 0; k < b.ev.n; ++k) {
      if (b.ev.e[k].row != role) continue;
      const int32_t i = nth++;
      if (off || !inBars) drop[k] = true;
      else if (chance < 1.0f && drumHash(p.seed, barInPhrase, r, i, kSaltChance) / 4294967296.0 >= static_cast<double>(chance)) drop[k] = true;
    }
    int32_t index = 0;
    (void)b.ev.removeIf([&](const Event&) { return drop[index++]; });
  }
}

void finishBar(Bar& b) noexcept {
  const DrumGrid& g = b.g;
  sortEvents(b.ev, [](const Event& x, const Event& y) {
    return x.t < y.t || (x.t == y.t && kRowOrder[static_cast<size_t>(x.row)] < kRowOrder[static_cast<size_t>(y.row)]);
  });
  DrumBar& out = b.out;
  out.count = b.ev.n;
  out.truncated = b.ev.truncated;
  const int32_t lowestTom = std::max(0, static_cast<int32_t>(b.kit.toms) - 1);
  int32_t under = 0;  // the last step at or before the event (events are in time order)
  for (int32_t k = 0; k < b.ev.n; ++k) {
    const Event& e = b.ev.e[k];
    DrumEvent& o = out.events[static_cast<size_t>(k)];
    o.phase = e.t < 1.0 ? std::max(0.0, e.t) : frac(e.t);
    o.velocity = static_cast<float>(e.vel);
    o.offsetMs = static_cast<float>(e.jitMs + e.flamMs);
    o.step = e.step;
    o.role = e.row;
    o.tomIndex = static_cast<uint8_t>(std::min<int32_t>(e.tom, lowestTom));
    o.flags = static_cast<uint8_t>(e.flags | (e.kind == Kind::Fill ? kDrumEventFill : 0) | (e.kind == Kind::Ornament ? kDrumEventOrnament : 0));
    if (e.step >= 0) {
      o.parentStep = e.step;
      o.parentFrac = 0.0f;
    } else if (e.parent >= 0) {
      o.parentStep = e.parent;
      o.parentFrac = static_cast<float>(e.parentFrac);
    } else {  // a grown fill point: the step it falls in
      while (under + 1 < g.n && g.t[static_cast<size_t>(under + 1)] <= e.t) ++under;
      o.parentStep = static_cast<int16_t>(under);
      o.parentFrac = static_cast<float>(clampd((e.t - g.t[static_cast<size_t>(under)]) / g.post[static_cast<size_t>(under)], 0.0, 1.0));
    }
  }
}

// The level of the phrase boundary before bar k of a phrase of `bars` (lattice `phraseBounds`): 1 = the phrase's
// half, 2 = its quarters, 3 = eighths; 0: none. A piece of 3 bars or fewer is not divided.
int32_t boundaryLevel(int32_t k, int32_t bars) noexcept {
  int32_t from = 0, len = bars;
  for (int32_t level = 1; level <= 3 && len > 3; ++level) {
    const int32_t half = len / 2;
    if (k == from + half) return level;
    if (k < from + half) {
      len = half;
    } else {
      from += half;
      len -= half;
    }
  }
  return 0;
}

DrumFrame sanitizedFrame(const DrumFrame& in) noexcept {
  DrumFrame f = in;
  f.beats = std::clamp(f.beats, 1, kDrumMaxBeats);
  int32_t sum = 0;
  const int32_t count = std::clamp(f.groups.count, 0, kDrumMaxBeats);
  bool ok = count > 0;
  for (int32_t k = 0; k < count; ++k) {
    ok = ok && f.groups.size[static_cast<size_t>(k)] > 0;
    sum += f.groups.size[static_cast<size_t>(k)];
  }
  if (!ok || sum != f.beats) f.groups = autoDrumGroups(f.beats);
  // GL.6: a grouping inside the beats counts only when its sizes add up to `sub`
  int32_t subSum = 0;
  bool subOk = f.sub > 1 && f.subGroups.count > 0 && f.subGroups.count <= kDrumMaxBeats;
  for (int32_t k = 0; subOk && k < f.subGroups.count; ++k) {
    subOk = f.subGroups.size[static_cast<size_t>(k)] > 0;
    subSum += f.subGroups.size[static_cast<size_t>(k)];
  }
  if (!subOk || subSum != f.sub) f.subGroups = DrumGroups{0, {}};
  if (static_cast<uint32_t>(f.accent) > static_cast<uint32_t>(DrumAccent::Starts)) f.accent = DrumAccent::Lattice;
  f.barMs = std::isfinite(f.barMs) ? std::max(kMinBarMs, f.barMs) : 2000.0;
  return f;
}

}  // namespace

// ---- Setup helpers ---------------------------------------------------------------------------------------------------------
DrumFigure drumStraightFigure(int32_t n) noexcept {
  DrumFigure f;
  f.n = std::clamp(n, 1, kDrumMaxSteps);
  for (int32_t i = 0; i < f.n; ++i) {
    f.phase[static_cast<size_t>(i)] = static_cast<double>(i) / f.n;
    f.amp[static_cast<size_t>(i)] = 1.0f;
  }
  return f;
}

DrumGroups autoDrumGroups(int32_t beats, bool compound) noexcept {
  const int32_t P = std::clamp(beats, 1, kDrumMaxBeats);
  DrumGroups g;
  g.size.fill(0);
  g.count = 0;
  auto push = [&](int32_t size) { g.size[static_cast<size_t>(g.count++)] = static_cast<uint8_t>(size); };
  if (compound && P % 3 == 0) {  // 6/8, 9/8, 12/8: dotted beats
    for (int32_t k = 0; k < P / 3; ++k) push(3);
  } else if (P <= 1) {
    push(1);
  } else if (P % 2 == 0) {
    for (int32_t k = 0; k < P / 2; ++k) push(2);
  } else {
    push(3);
    for (int32_t k = 0; k < (P - 3) / 2; ++k) push(2);
  }
  return g;
}

DrumGroups parseDrumGroups(std::string_view text, int32_t beats, bool compound) noexcept {
  const int32_t P = std::clamp(beats, 1, kDrumMaxBeats);
  auto isSeparator = [](char c) { return c == '+' || c == ',' || c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
  DrumGroups g;
  g.size.fill(0);
  g.count = 0;
  int32_t sum = 0;
  bool valid = true;
  size_t i = 0;
  while (i < text.size() && valid) {
    while (i < text.size() && isSeparator(text[i])) ++i;
    if (i >= text.size()) break;
    // one token: a whole number counts, a number with a fraction spoils the text, anything else is skipped
    int32_t value = 0;
    bool digits = true, fraction = false;
    const size_t tokenStart = i;
    for (; i < text.size() && !isSeparator(text[i]); ++i) {
      const char c = text[i];
      if (c >= '0' && c <= '9') {
        value = std::min(value * 10 + (c - '0'), 1000);
      } else {
        digits = false;
        fraction = fraction || c == '.';
      }
    }
    if (!digits) {
      const char first = text[tokenStart];
      if (fraction && ((first >= '0' && first <= '9') || first == '.')) valid = false;
      continue;
    }
    if (value <= 0) continue;
    if (g.count >= kDrumMaxBeats || value > P) {
      valid = false;
      break;
    }
    g.size[static_cast<size_t>(g.count++)] = static_cast<uint8_t>(value);
    sum += value;
  }
  if (valid && g.count > 0 && sum == P) return g;
  return autoDrumGroups(P, compound);
}

DrumParams sanitized(const DrumParams& in) noexcept {
  DrumParams p = in;
  auto unit = [](float v, float lo, float hi, float def) { return std::isfinite(v) ? std::clamp(v, lo, hi) : def; };
  auto range = [&](float v, DrumSeqParamId id) {
    const DrumSeqParamInfo& info = drumSeqParamInfo(id);
    return unit(v, info.min, info.max, info.def);
  };
  if (static_cast<uint32_t>(p.feel) >= static_cast<uint32_t>(DrumFeel::Count)) p.feel = DrumFeel::Backbeat;
  p.density = range(p.density, DrumSeqParamId::Density);
  p.ghosts = range(p.ghosts, DrumSeqParamId::Ghosts);
  p.open = range(p.open, DrumSeqParamId::Open);
  p.subdivide = range(p.subdivide, DrumSeqParamId::Subdivide);
  p.fill = range(p.fill, DrumSeqParamId::Fill);
  p.flam = range(p.flam, DrumSeqParamId::Flam);
  p.humanise = range(p.humanise, DrumSeqParamId::Humanise);
  p.gate = unit(p.gate, 0.0f, 4.0f, 1.0f);
  p.phrase = std::clamp(p.phrase, 1, kMaxPhraseBars);
  if (static_cast<uint32_t>(p.laneL) >= static_cast<uint32_t>(DrumLane::Count)) p.laneL = DrumLane::Auto;
  if (static_cast<uint32_t>(p.laneS) >= static_cast<uint32_t>(DrumLane::Count)) p.laneS = DrumLane::Auto;
  for (float& v : p.mix) v = unit(v, 0.0f, kDrumMixMax, 1.0f);  // DS.2
  for (float& v : p.chance) v = unit(v, 0.0f, 1.0f, 1.0f);
  return p;
}

void setDrumSeqParam(DrumParams& p, DrumSeqParamId id, float v) noexcept {  // RT-safe
  auto index = [&](int32_t count) {
    return std::isfinite(v) ? std::clamp(static_cast<int32_t>(std::lround(v)), 0, count - 1) : 0;
  };
  switch (id) {
    case DrumSeqParamId::Feel: p.feel = static_cast<DrumFeel>(index(kDrumFeelCount)); break;
    case DrumSeqParamId::Density: p.density = v; break;
    case DrumSeqParamId::Ghosts: p.ghosts = v; break;
    case DrumSeqParamId::Open: p.open = v; break;
    case DrumSeqParamId::Subdivide: p.subdivide = v; break;
    case DrumSeqParamId::Fill: p.fill = v; break;
    case DrumSeqParamId::Flam: p.flam = v; break;
    case DrumSeqParamId::Humanise: p.humanise = v; break;
    case DrumSeqParamId::Phrase: p.phrase = kDrumPhraseBars[index(static_cast<int32_t>(std::size(kDrumPhraseBars)))]; break;
    case DrumSeqParamId::LaneL: p.laneL = static_cast<DrumLane>(index(static_cast<int32_t>(DrumLane::Count))); break;
    case DrumSeqParamId::LaneS: p.laneS = static_cast<DrumLane>(index(static_cast<int32_t>(DrumLane::Count))); break;
    case DrumSeqParamId::Linear: p.linear = v > 0.5f; break;
    case DrumSeqParamId::Seed: p.seed = std::isfinite(v) ? static_cast<int32_t>(std::lround(std::clamp(v, 0.0f, 9999.0f))) : 0; break;
    case DrumSeqParamId::Grouping:  // (the stage's: drum_seq.h, as the Follows, Levels and Nudges)
    case DrumSeqParamId::FollowKick:
    case DrumSeqParamId::FollowLast:
    case DrumSeqParamId::Count:
    default:
      if (const int32_t r = drumRoleOf(id, DrumSeqParamId::MixKick); r >= 0) p.mix[static_cast<size_t>(r)] = v;  // DS.2
      if (const int32_t r = drumRoleOf(id, DrumSeqParamId::ChanceKick); r >= 0) p.chance[static_cast<size_t>(r)] = v;
      if (const int32_t r = drumRoleOf(id, DrumSeqParamId::RegionKick); r >= 0)
        p.bars[static_cast<size_t>(r)] = std::isfinite(v) ? static_cast<uint16_t>(std::clamp(std::lround(v), 0L, 65535L)) : kDrumAllBars;
      break;
  }
}

// ---- The mapping stages ------------------------------------------------------------------------------------------------------
void drumGrid(const DrumFigure& figure, const DrumFrame& frameIn, DrumGrid& g) noexcept {  // RT-safe
  const DrumFrame frame = sanitizedFrame(frameIn);
  g.n = std::clamp(figure.n, 1, kDrumMaxSteps);
  g.beats = frame.beats;
  g.groups = frame.groups.count;
  stepFeatures(figure, frame, g);
}

void drumRoles(const DrumGrid& g, DrumFeel feelId, double density, double ghost, double open, uint32_t mapSeed,
               DrumRoles& out, const float* mix) noexcept {  // RT-safe
  const int32_t feelIndex = std::clamp(static_cast<int32_t>(feelId), 0, kDrumFeelCount - 1);
  const DrumFeelRow& feel = kDrumFeels[feelIndex];
  out = DrumRoles{};
  Mapping m{g, feel, feelIndex == static_cast<int32_t>(DrumFeel::Even), density, ghost, open,
            DrumRng(mapSeed * kMapSeedMul + static_cast<uint32_t>(feelIndex) * kMapSeedFeel + kMapSeedAdd), out, mix, {}, {}, {}};
  // the feel reads A / C / Lf a little after (or before) each step
  const double shift = (feel.tau * feel.sign * kShiftPerTau) / g.beats;
  for (int32_t i = 0; i < g.n; ++i) {
    const size_t s = static_cast<size_t>(i);
    if (shift == 0.0) {
      m.A[i] = g.A[s];
      m.C[i] = g.C[s];
      m.Lf[i] = g.Lf[s];
    } else {
      m.A[i] = fieldAt(g.fields, &DrumBumpFields::starts, g.t[s] + shift);
      m.C[i] = fieldAt(g.fields, &DrumBumpFields::counters, g.t[s] + shift);
      m.Lf[i] = fieldAt(g.fields, &DrumBumpFields::offbeats, g.t[s] + shift);
    }
  }
  // lattice order: each stage draws from the one generator
  pickAnchors(m);
  pickCounters(m);
  pickGhosts(m);
  pickLifts(m);
  keeperFlow(m);
  rotateColor(m);
  pickToms(m);
}

// ---- The bar -----------------------------------------------------------------------------------------------------------------
double drumFillBeats(const DrumParams& params, int32_t barInPhrase) noexcept {  // RT-safe
  const DrumParams p = sanitized(params);
  const double fill = knob(p.fill);
  if (!(fill > 0.0)) return 0.0;
  const int32_t bar = ((barInPhrase % p.phrase) + p.phrase) % p.phrase;
  if (bar == p.phrase - 1) return fill;  // the phrase's last bar
  const int32_t level = boundaryLevel(bar + 1, p.phrase);
  const bool inner = level >= 1 && level <= kInnerFillMaxLevel && p.phrase >= kInnerFillMinPhrase && fill > kInnerFillAbove;
  return inner ? kInnerFillPerBeat * (fill - kInnerFillAbove) : 0.0;
}

double drumPhraseVariation(const DrumParams& params, int32_t barInPhrase) noexcept {  // RT-safe
  const int32_t bars = std::clamp(params.phrase, 1, kMaxPhraseBars);
  const int32_t bar = ((barInPhrase % bars) + bars) % bars;
  // the bar's part of the phrase: from the last boundary at or before it to the bar before the next one
  int32_t first = bar, last = bar;
  while (first > 0 && boundaryLevel(first, bars) == 0) --first;
  while (last + 1 < bars && boundaryLevel(last + 1, bars) == 0) ++last;
  if (bar == first) return bar == 0 ? kVariationPhraseStart : kVariationPartStart;
  return bar == last ? kVariationPartEnd : kVariationInside;
}

void drumBar(const DrumFigure& figure, const DrumFrame& frameIn, const DrumParams& params, DrumKitShape kit,
             int32_t barInPhrase, DrumCarry& carry, DrumBar& out) noexcept {  // RT-safe
  const DrumParams p = sanitized(params);
  const DrumFrame frame = sanitizedFrame(frameIn);
  const DrumFeelRow& feel = drumFeel(p.feel);
  const int32_t bar = ((barInPhrase % p.phrase) + p.phrase) % p.phrase;
  // The counts follow the knob × how hard the gate is held; which cymbal keeps time is the knob's alone (a harder
  // note must not swap the Hat for the Ride).
  const double densityKnob = knob(p.density);
  const double density = clampd(densityKnob * static_cast<double>(p.gate), 0.0, static_cast<double>(drumSeqParamInfo(DrumSeqParamId::Density).max));
  const uint32_t songSeed = drumHash(p.seed, 0, kSaltSong);
  const uint32_t barSeed = drumHash(p.seed, 0, bar, kSaltBar);

  out.count = 0;
  out.fill = out.anticipated = out.tied = out.truncated = false;
  out.fillStyle = DrumFillStyle::Down;
  out.crashStep = -1;
  out.thinned = 0;

  DrumGrid grid;
  drumGrid(figure, frame, grid);
  DrumRoles roles;
  drumRoles(grid, p.feel, density, knob(p.ghosts) * density, knob(p.open), songSeed, roles, p.mix.data());

  Events events;
  const DrumRole keeper = densityKnob >= kRideKeeperDensity && kit.has(DrumRole::Ride) ? DrumRole::Ride : DrumRole::Hat;
  // A fill needs a drum to play it: a Snare, else the Toms. A kit with neither has no fills (and nothing is cleared).
  const bool fillVoice = kit.has(DrumRole::Snare) || kit.toms > 0;
  Bar b{grid,      feel,           kit,          keeper,          frame.barMs,       density,  knob(p.open),
        knob(p.subdivide), fillVoice ? drumFillBeats(p, bar) : 0.0, knob(p.flam), knob(p.humanise),
        drumPhraseVariation(p, bar), {p.laneL, p.laneS}, p.linear,
        songSeed,  barSeed,        events,       out};

  layRoles(b, roles);
  applyLanes(b);
  subdivideKeeper(b);
  // One generator per bar of the phrase, used in lattice's order: slow keeper velocities, then the fill.
  DrumRng barRng(barSeed);
  slowKeeperNotes(b, barRng);
  const bool crashPad = kit.has(DrumRole::Crash);
  if (b.fillBeats > 0.0) {
    (void)barRng.next();  // where GrooveMapper rolled "fill or not": drawn so the fill's own draws stay the same
    makeFill(b, std::max(0.0, 1.0 - b.fillBeats / grid.beats), 1.0, barRng);
    out.fill = true;
    if (feel.land == DrumLanding::Anticipate && crashPad) {  // Push / Tension: the crash comes a step early
      placeCrash(b, grid.n - 1, true);
      out.anticipated = true;
    }
  }
  // the crash: where the previous bar's fill lands, else on the 1 of a phrase; none after an anticipated crash
  if (crashPad && !carry.anticipated) {
    if (carry.fill) {
      placeCrash(b, landingStep(b), false);
    } else if (bar == 0) {
      placeCrash(b, 0, false);
    }
  }
  humanise(b);
  sortEvents(events, [](const Event& x, const Event& y) { return x.t < y.t; });
  if (carry.anticipated) tieThroughOne(b);
  applyPages(b, p, bar);  // DS.2: the per-drum density of the rows every step fills, the bars, the chance
  thinByTempo(b);
  if (b.linear) applyLinear(b);
  coupleFlams(b);
  finishBar(b);

  carry.fill = out.fill;
  carry.anticipated = out.anticipated;
}

}  // namespace pq::engine
