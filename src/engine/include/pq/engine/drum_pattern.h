#pragma once

// The Drum Sequencer's pattern kernel (DR.2, docs/plans/DR.md): one bar of drums from a rhythm figure, a metric frame
// and eight knobs. A condensed, deterministic port of lattice's GrooveMapper (packages/groove-mapper/src/engine:
// fields.ts, grid.ts, mapping.ts, song.ts). The mapping (which drum plays which step) is the same function as
// lattice's `gridAt` + `mapBase`, draw for draw; the phrase layer (fills, crashes, subdivisions) no longer rolls dice
// per bar: the same inputs give the same bar, every time. tests/engine/test_drum_pattern.cpp holds both to fixtures
// written by lattice's own code (tools/fixtures/drum_pattern_fixtures.mjs).
//
// ---- How a bar is made (the stages of drumBar, each one function in drum_pattern.cpp) ---------------------------------
//   metricFields     four curves over the bar from the beats and beat groups: W (how strong a moment is), A (group
//                    starts), C (the other beats of a group, the last strongest), Lf (half way between beats)
//   stepFeatures     per step: the gap after / before it, short / long, its length class, where it sits on the curves
//   pickAnchors      Kick: the best A steps, one per beat group × Density; soft pickups before them when shuffled
//   pickCounters     Snare: the best C steps, never on a kick, pushed away from kicks
//   pickGhosts       soft Snare: short weak steps next to a kick / snare
//   pickLifts        Open Hat: the best Lf steps (between beats), not on a snare
//   keeperFlow       Hat / Ride on every step (thinned by weight in dense figures), Shaker louder where W is weak
//   rotateColor      Perc 1 / 2: k of n evenly spread, rotated to where it avoids kicks and snares
//   pickToms         Tom: the second-best A steps, off kick and snare
//   subdivideKeeper  the keeper splits long steps at the golden point (more of them toward the end of a phrase's
//                    part); with Subdivide on, slow bars get soft keeper notes in long steps
//   makeFill         (DF.3) the end of a phrase: a short phrase over beat units (GL.6 groups in additive metres) —
//                    a rhythm cell per unit from a fixed table, a grammar over the cells (motif + answer, build, space +
//                    burst), one orchestration path (snare → toms, call and answer, kick linear, cymbal stabs …),
//                    runs of one drum between voice changes, accent / ghost dynamics, flams and drags, the hat foot;
//                    the style family and every probability come from Addictive Drums 2's fills
//                    (tests/engine/fixtures/fill_stats.json). A kit without a Snare fills on its Toms; without either
//                    there is no fill
//   placeCrash       crash + kick where the fill lands (or tied over the bar line by Push / Tension)
//   thinByTempo      notes of a row closer than its minimum time are dropped, the least important first
//   applyLinear      (Linear) one drum at a time, the most important wins
//   coupleFlams      drums on the same step are pulled apart by a per-feel signed offset
//
// Not ported (plan "Constants", "Deterministic …"): foley, tempo → swing, bar-to-bar variation, fills running over
// the bar line, the borrowed-tree fill points, the click keeper.
//
// Realtime: drumBar allocates nothing, takes no lock, has only bounded loops and uses ≈ 50 KiB of stack. It runs once
// per bar (bench/dsp/bench_drum.cpp). Doubles inside, as the JavaScript it is checked against.

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string_view>

#include "pq/core/meter_grouping.h"
#include "pq/core/time_warp.h"

namespace pq::engine {

inline constexpr int32_t kDrumMaxSteps = 64;    // steps of a figure
inline constexpr int32_t kDrumMaxBeats = 16;    // beats of a bar (and so beat groups)
inline constexpr int32_t kDrumMaxEvents = 512;  // events of a bar; what does not fit is dropped (DrumBar::truncated)

// What an event plays. The Drum Sampler's pads carry role tags (DR.1); Perc / Perc2 are its first / second Perc pad.
enum class DrumRole : uint8_t { Kick, Snare, Hat, OpenHat, Ride, Bell, Tom, Perc, Perc2, Shaker, Crash, Count };
inline constexpr int32_t kDrumRoleCount = static_cast<int32_t>(DrumRole::Count);

enum class DrumFeel : uint8_t { Even, Backbeat, Depth, LaidBack, Push, Tension, Timeline, Count };
inline constexpr int32_t kDrumFeelCount = static_cast<int32_t>(DrumFeel::Count);

// "L steps" / "s steps": what every step of a length class plays. Auto: the mapping decides; Off: nothing; else that
// role alone (value = 2 + DrumRole).
enum class DrumLane : uint8_t { Auto, Off, FirstRole, Count = FirstRole + static_cast<uint8_t>(DrumRole::Count) };
constexpr DrumLane drumLane(DrumRole r) noexcept {
  return static_cast<DrumLane>(static_cast<uint8_t>(DrumLane::FirstRole) + static_cast<uint8_t>(r));
}

// DF.3: the fill's style family (AD2's fill sets: Hard Rock, Funk, the 3/4 + 6/8 Straight sets, the Swing sets). The
// feel weighs them (DrumFeelRow::fillWeights); a swung figure leans to Shuffle. The family picks the cells, the
// orchestration paths, the dynamics (drum_pattern.cpp kFillFamilies).
enum class DrumFillFamily : uint8_t { Rock, Funk, Song, Shuffle, Count };
inline constexpr int32_t kDrumFillFamilyCount = static_cast<int32_t>(DrumFillFamily::Count);

// The rhythm: n steps of one cycle (the bar), each with the phase it is PLAYED at (ascending, in [0, 1)), its length
// class (0 = the long or only class, 1 = the short one) and its level (1 = the loudest step; softer steps play
// softer). All three arrays are the caller's to fill for n steps; drumStraightFigure makes the plain grid.
struct DrumFigure {
  int32_t n = 0;
  std::array<double, kDrumMaxSteps> phase{};
  std::array<uint8_t, kDrumMaxSteps> cls{};
  std::array<float, kDrumMaxSteps> amp{};
};
DrumFigure drumStraightFigure(int32_t n) noexcept;  // n equal steps, one class, full level. RT-safe

// The bar's beat groups: `count` groups whose sizes add up to the beats ("3+2+2").
struct DrumGroups {
  int32_t count = 2;
  std::array<uint8_t, kDrumMaxBeats> size{2, 2};
};
// GL.6 (docs/plans/BR14.md "GL.6"): how the frame's beat groups place kick and snare.
//   Lattice  lattice's frame (bumpFields): A on every group start, C on a group's other beats (its last strongest) — the
//            backbeat inside each group (2+2: kick 1 and 3, snare 2 and 4).
//   Starts   an ADDITIVE metre (an unequal grouping, 2+2+3 — pq/core/meter_grouping.h): the group starts ARE the felt
//            beats, so kick and snare alternate over them — A on the even-numbered starts (the 1 first), C on the
//            odd-numbered ones (2+2+3: kick 0, snare 2, kick 4; 3+2: kick 0, snare 3); the beats inside a group carry
//            neither, the hats and ghosts fill them. The kick count follows the A starts (one per start × Density), the
//            snare count the C starts, so neither spills onto the inner beats at Density 1.
enum class DrumAccent : uint8_t { Lattice, Starts };
// The metric frame: beats per bar, their groups, and the bar's length (tempo: thinning, slow keeper notes, flams).
// GL.6: `sub` > 1 when the figure is beats × sub steps (the groove's N beats × n sub-beats); `subGroups` the grouping
// of the sub steps inside every beat (sizes adding up to `sub`). An UNEQUAL one (5 = 3+2, 7 = 3+2+2) makes the later
// starts of its groups accents: per step a weight G (1 on such a start, else 0) that the pick stages read as one more
// term — hats accent and thin to them, open hats, perc 1, ghosts and extra kicks lean to them (the general mechanism:
// per-group anchor weights, no per-step rule). An equal one (2+2, 3+3) adds nothing: W's beat cosines already say it.
struct DrumFrame {
  int32_t beats = 4;
  DrumGroups groups;
  double barMs = 2000.0;
  DrumAccent accent = DrumAccent::Lattice;
  int32_t sub = 0;
  DrumGroups subGroups{0, {}};
};
// "Auto" or text like "3+2+2" (separators + , space) → groups. Text that does not add up to `beats` (or has a
// number with a fraction) gives Auto: twos, with one three first when the beats are odd. Mirrors lattice `parseGroups`
// (words in the text are skipped, as there). Setup work: the document parses the text once, the frame carries the
// result; allocation-free.
// `compound` (ours, DR.6: a bar of x/8 with x a multiple of 3 — 6/8, 9/8, 12/8): Auto is threes (3+3, 3+3+3 …).
DrumGroups parseDrumGroups(std::string_view text, int32_t beats, bool compound = false) noexcept;
DrumGroups autoDrumGroups(int32_t beats, bool compound = false) noexcept;

constexpr std::array<float, kDrumRoleCount> drumFilled(float v) noexcept {
  std::array<float, kDrumRoleCount> a{};
  for (float& x : a) x = v;
  return a;
}

// The eight knobs and the setup params (docs/plans/DR.md "Params"). Ranges and defaults: kDrumSeqParamInfo.
struct DrumParams {
  DrumFeel feel = DrumFeel::Backbeat;
  float density = 1.0f;     // 0 … 2: kicks / snares / ghosts / perc / opens / fill density; ≥ 1.1: the keeper is the Ride
  float gate = 1.0f;        // 0 … 4: how hard the gate note is held (1: as the knob says). The counts follow
                            // Density × gate (clamped to 0 … 2); the Ride switch reads the Density knob alone
  float ghosts = 1.0f;      // 0 … 2: ghost snares
  float open = 1.0f;        // 0 … 2: open hats; with a Ride keeper: bell accents
  float subdivide = 0.25f;  // 0 … 1: the share of long steps the keeper splits (× 0.5 … 1 by the bar's place in its
                            // phrase: drumPhraseVariation); 0: no slow keeper notes either
  float fill = 1.0f;        // 0 … 4 beats: the fill at the end of each phrase; 0: none. Above 1: a fill of
                            // min(1.2 × (fill − 1), 0.6 × fill) beats also ends each half / quarter of a phrase of ≥ 4 bars
  float flam = 1.0f;        // 0 … 1.5: how far drums on one step are pulled apart
  float humanise = 0.3f;    // 0 … 1: timing jitter (σ 0 … 10 ms) and velocity jitter
  int32_t phrase = 4;       // bars: 1, 2, 4, 8, 16
  DrumLane laneL = DrumLane::Auto;  // steps of class 0 (long / only)
  DrumLane laneS = DrumLane::Auto;  // steps of class 1 (short)
  bool linear = false;
  int32_t seed = 0;
  // DS.2: per DrumRole — its weight in the pick stages (0 … 2; a row every step fills, the keeper / shaker / bell /
  // crash: its best notes by velocity kept, ≥ 1 all), the chance each of its notes plays (0 … 1), the phrase bars it
  // plays in (bit k: bar k of the phrase, mod 16). Neutral: 1, 1, every bar.
  std::array<float, kDrumRoleCount> mix = drumFilled(1.0f);
  std::array<float, kDrumRoleCount> chance = drumFilled(1.0f);
  std::array<uint16_t, kDrumRoleCount> bars = [] {
    std::array<uint16_t, kDrumRoleCount> a{};
    a.fill(0xFFFFu);
    return a;
  }();
  friend bool operator==(const DrumParams&, const DrumParams&) = default;
};
DrumParams sanitized(const DrumParams& p) noexcept;  // every field inside its range. RT-safe

// What the kit has: a bit per DrumRole, and how many Tom pads (fills run over them high → low).
struct DrumKitShape {
  uint16_t roles = 0;
  uint8_t toms = 0;
  constexpr bool has(DrumRole r) const noexcept { return (roles >> static_cast<uint32_t>(r) & 1u) != 0; }
  constexpr void set(DrumRole r) noexcept { roles = static_cast<uint16_t>(roles | 1u << static_cast<uint32_t>(r)); }
};
constexpr DrumKitShape drumFullKit(uint8_t toms = 3) noexcept {
  return {static_cast<uint16_t>((1u << kDrumRoleCount) - 1), toms};
}

inline constexpr uint8_t kDrumEventGhost = 1;        // a ghost snare
inline constexpr uint8_t kDrumEventFoot = 2;         // the foot hat under a Ride keeper
inline constexpr uint8_t kDrumEventFill = 4;         // part of a fill
inline constexpr uint8_t kDrumEventOrnament = 8;     // a keeper subdivision / slow keeper note (between steps)
inline constexpr uint8_t kDrumEventKeeperGhost = 16; // the slow-tempo kind of ornament
inline constexpr uint8_t kDrumEventGrace = 32;       // a fill's grace note (flam / drag): ahead of its note by offsetMs

struct DrumEvent {
  double phase = 0.0;        // in the cycle [0, 1), on the PLAYED figure
  float velocity = 0.0f;     // 0.05 … 1
  float offsetMs = 0.0f;     // humanise + flam, added to the event's time
  float parentFrac = 0.0f;   // where between parentStep and the next step it sits (0 for a step's own events)
  int16_t step = -1;         // the figure's step, or −1: between steps (an ornament or a grown fill note)
  int16_t parentStep = 0;    // the step it sits in (== step when step ≥ 0)
  DrumRole role = DrumRole::Kick;
  uint8_t tomIndex = 0;      // Tom: which Tom pad, 0 = highest … toms − 1
  uint8_t flags = 0;         // kDrumEvent*
};

struct DrumBar {
  int32_t count = 0;
  std::array<DrumEvent, kDrumMaxEvents> events;  // by phase, then by role name
  bool fill = false;         // the bar ends in a fill
  DrumFillFamily fillFamily = DrumFillFamily::Rock;  // the fill's style family (when `fill`)
  bool anticipated = false;  // the fill's crash sits on the last step and is held through the next bar's 1
  bool tied = false;         // this bar's 1 is held from the previous bar's anticipated crash
  bool truncated = false;    // more than kDrumMaxEvents: events were dropped
  int16_t crashStep = -1;    // the step the crash is on, −1: none
  int32_t thinned = 0;       // events thinByTempo dropped
};

// What one bar tells the next (the stage keeps one per gate; a fresh one = "nothing before": the first bar of a gate).
struct DrumCarry {
  bool fill = false;         // the previous bar ended in a fill: this bar's crash lands by the feel
  bool anticipated = false;  // the previous bar's crash anticipated this bar's 1: tie through it
};

// One bar. `barInPhrase` counts from the gate's start (taken modulo the phrase length): it decides the fill and the
// crash. `carry` is the previous bar's on entry and this bar's on return. DF.3: the phrase number (barInPhrase /
// phrase) varies the fills — two phrases in a row share a fill's rhythm, each orchestrates it its own way; the same
// barInPhrase always gives the same bar. RT-safe.
void drumBar(const DrumFigure& figure, const DrumFrame& frame, const DrumParams& params, DrumKitShape kit,
             int32_t barInPhrase, DrumCarry& carry, DrumBar& out) noexcept;
// Whether bar `barInPhrase` ends in a fill, and how many beats long (0: no fill): Fill beats on the phrase's last bar;
// above Fill 1, min(1.2 × (Fill − 1), 0.6 × Fill) beats before the phrase's half and quarters (phrases of 4 bars or
// more) — nothing at 1, lattice's 0.6 × the length at 2, no jump between. RT-safe.
double drumFillBeats(const DrumParams& params, int32_t barInPhrase) noexcept;
// Where bar `barInPhrase` sits in its part of the phrase (the phrase cut at its halves, quarters, eighths: lattice
// `phraseBounds`), as lattice's variation factor `vf`: 0 on the phrase's first bar, 0.35 on the first bar of a later
// part, 1 on the last bar of a part (of 2 bars or more), 0.65 between. The keeper's subdivisions grow with it. RT-safe.
double drumPhraseVariation(const DrumParams& params, int32_t barInPhrase) noexcept;

// ---- The two mapping stages on their own (what the fixtures of lattice's gridAt / mapBase are compared against, and
// what a pattern view may read) -------------------------------------------------------------------------------------------
struct DrumFieldPoints {  // bumps: centres (phase) and weights
  int32_t count = 0;
  std::array<double, kDrumMaxBeats> centre{};
  std::array<double, kDrumMaxBeats> weight{};
};
struct DrumBumpFields {  // the A / C / Lf point sets of one beat layout
  DrumFieldPoints starts, counters, offbeats;
};
struct DrumFields {
  int32_t terms = 0;                     // W's cosines: frequency (cycles per bar) and amplitude
  std::array<double, 5> termFreq{};
  std::array<double, 5> termAmp{};
  double wLo = 0.0, wHi = 1.0;           // W's raw range over the bar (it is read normalised to 0 … 1)
  double kappa = 1.0;                    // the bumps' sharpness
  DrumBumpFields onBeats;                // beats at k / P
  DrumBumpFields onSteps;                // beats at the figure's own steps (odd figures: n not a multiple of P)
  double stepBlend = 0.0;                // 0: onBeats alone … 1: onSteps alone
  int32_t strongCounters = 0;            // groups with a last beat that is not their first (snare count; Starts: the C starts)
};
struct DrumGrid {
  int32_t n = 0;
  int32_t beats = 4;
  int32_t groups = 2;
  DrumFields fields;
  std::array<double, 5> regime{};  // soft membership of the long:short ratio: even, lilt, tempered, shuffle, dotted
  double ratio = 1.0;              // longest gap / shortest gap
  double lam = 1.618;              // the figure's growth per level (long / short, 1.1 … 2), golden when even
  int32_t deepest = 0;             // the largest class depth present
  // per step
  std::array<double, kDrumMaxSteps> t{}, post{}, pre{}, postN{}, shortN{}, arrival{}, dN{}, dev{}, amp{};
  std::array<double, kDrumMaxSteps> W{}, A{}, C{}, Lf{}, cons{}, amb{};
  std::array<double, kDrumMaxSteps> G{};  // GL.6: 1 on a later group start inside a beat (DrumFrame::subGroups), else 0
  bool subAccents = false;               // G has a 1 somewhere (the stages read it only then)
  std::array<uint8_t, kDrumMaxSteps> isS{}, isL{}, depth{};
};
// The nine role rows of lattice `mapBase`: 0 = the step does not play the role, else its velocity.
struct DrumRoles {
  using Row = std::array<float, kDrumMaxSteps>;
  Row anchor{}, anchor2{}, counter{}, ghost{}, flow{}, flow2{}, lift{}, color{}, color2{};
};
void drumGrid(const DrumFigure& figure, const DrumFrame& frame, DrumGrid& out) noexcept;  // RT-safe
// `density`, `ghost`, `open` as lattice's MapPrm (drumBar passes Density, Ghosts × Density, Open); `mapSeed` as
// lattice's mapBase seed. RT-safe.
// DS.2: `mix` (kDrumRoleCount weights; null: all 1) scales each picked role's count (Kick: the kicks and pickups,
// Snare: the snares and ghosts, Open Hat, Tom, Perc 1, Perc 2); 0: none of it.
void drumRoles(const DrumGrid& grid, DrumFeel feel, double density, double ghost, double open, uint32_t mapSeed,
               DrumRoles& out, const float* mix = nullptr) noexcept;

// ---- The feel table: lattice MODES (mapping.ts) + COUPLE (song.ts) + DF.3's fill family weights, one row per DrumFeel ------
// (the fill weights are ours: the busy, pushing feels lean to Rock, the laid-back and timeline ones to Funk, the even
// ones to Song; AD2's sets have no feel tags to measure them from)
enum class DrumFlow : uint8_t { Weight, Deep, Off };  // keeper velocity from W / only the deep (short) steps / from Lf
enum class DrumLanding : uint8_t { One, Depth, Late, Anticipate, Timeline };  // where a fill resolves
// The flam direction per drum, in units of the flam width: − ahead of the step, + behind it.
struct DrumCouple {
  double kick, snare, keeper, open, perc, perc2, tom, crash, shaker;
};
struct DrumFeelRow {
  std::string_view name;
  double tau;          // how far the fields are read off the step, in half beats (× sign)
  double sign;         // +1: read later (the drums sit early against the curve), −1: earlier
  double ghost;        // ghost snare amount
  bool ghostAfter;     // ghosts follow a kick / snare instead of leading into it
  DrumFlow flow;
  double lift;         // open-hat amount
  double color;        // perc amount
  double arr;          // weight of "arrival" (a long gap after a short one) in the kick score
  bool extraKick;      // one kick more than the beat groups
  bool fractal;        // kicks / snares by length class first, fields second
  bool timeline;       // one kick, one snare; the perc carries the pattern
  DrumLanding land;
  DrumCouple couple;
  std::array<float, kDrumFillFamilyCount> fillWeights;  // DF.3: how likely each fill family is (Rock, Funk, Song, Shuffle)
};
inline constexpr DrumFeelRow kDrumFeels[kDrumFeelCount] = {
    //            tau   sign ghost after  flow              lift color arr   +kick  fract  timel  land
    {"Even",      0.0,  1.0, 0.0, false, DrumFlow::Weight, 0.0, 0.6, 0.0,   false, false, false, DrumLanding::One,
     {0.0, 0.15, -0.15, 0.1, 0.1, -0.1, 0.1, 0.1, -0.15},
     {0.2f, 0.2f, 0.6f, 0.0f}},
    {"Backbeat",  0.1,  1.0, 0.6, false, DrumFlow::Weight, 1.0, 1.0, 0.1,   false, false, false, DrumLanding::One,
     {0.0, 0.25, -0.35, 0.2, 0.2, -0.2, 0.2, 0.2, -0.3},
     {0.5f, 0.2f, 0.3f, 0.0f}},
    {"Depth",     0.1,  1.0, 0.5, false, DrumFlow::Deep,   1.0, 1.0, 0.0,   false, true,  false, DrumLanding::Depth,
     {0.0, 0.25, -0.35, 0.2, 0.2, -0.2, 0.2, 0.2, -0.3},
     {0.3f, 0.2f, 0.5f, 0.0f}},
    {"Laid back", 0.45, -1.0, 0.9, true, DrumFlow::Deep,   0.6, 0.8, 0.5,   false, false, false, DrumLanding::Late,
     {0.1, 0.75, 0.0, 0.3, 0.45, 0.3, 0.4, 0.3, 0.0},
     {0.1f, 0.45f, 0.35f, 0.1f}},
    {"Push",      0.5,  1.0, 1.0, false, DrumFlow::Off,    1.6, 1.0, -0.4,  true,  false, false, DrumLanding::Anticipate,
     {-0.1, -0.45, 0.45, 0.3, -0.2, 0.3, -0.2, 0.2, 0.4},
     {0.6f, 0.3f, 0.1f, 0.0f}},
    {"Tension",   0.85, 1.0, 1.4, false, DrumFlow::Off,    1.6, 1.2, -0.25, true,  false, false, DrumLanding::Anticipate,
     {-0.2, -0.6, 0.6, 0.4, -0.3, 0.4, -0.3, 0.3, 0.5},
     {0.5f, 0.4f, 0.1f, 0.0f}},
    {"Timeline",  0.15, 1.0, 0.3, false, DrumFlow::Deep,   0.5, 1.5, 0.0,   false, false, true,  DrumLanding::Timeline,
     {0.0, 0.3, -0.25, 0.2, 0.0, -0.3, 0.2, 0.2, -0.25},
     {0.0f, 0.6f, 0.4f, 0.0f}},
};
constexpr const DrumFeelRow& drumFeel(DrumFeel f) noexcept { return kDrumFeels[static_cast<size_t>(f)]; }

// ---- Params as the document sees them (as arp.h kArpParamInfo: one row per DrumSeqParamId in enum order; DR.3
// registers the device from it). GL.6: Grouping picks the beat groups from the table of the bar's beat count
// (pq/core/meter_grouping.h): 0 Auto (the conventional grouping of that count), 1 Vary (a seeded grouping from that
// count's list, changing between phrases, the grouping inside the beats too), 2 + k the list's item k (one past the
// list plays as Auto). The stage reads it (drum_seq.h "Grouping"), setDrumSeqParam ignores it; the panel names the
// items for the bar it shows (doc::drumGroupingChoices).
// Every row is read when a bar is built — a little before the bar starts — so a knob or automation changes the
// pattern from the next bar on. --------------------------------------------------------------------------------------------
// GL.1: FollowKick … FollowCrash (one per DrumRole, in role order): which layers of the track's groove that drum's
// notes follow (pq/core/time_warp.h WarpFollow: Both | Bar | Beat); Kick and Snare default to Bar (the backbeat keeps
// the bar's shape without the beat-level swing), every other drum to Both. The stage reads them (drum_seq.h).
enum class DrumSeqParamId : uint16_t {
  Feel, Density, Ghosts, Open, Subdivide, Fill, Flam, Humanise, Phrase, LaneL, LaneS, Linear, Seed, Grouping,
  FollowKick, FollowLast = FollowKick + kDrumRoleCount - 1,
  // DS.2 (docs/plans/BR13.md "DS.2"): the per-drum pages, one row per DrumRole each, in role order — Density (the
  // drum's weight in the pick stages, × the Density knob), Level (velocity scale, the stage's), Nudge (± ms, the
  // stage's), Chance (each note plays with this probability, seeded), Bars (a mask over the phrase's bars: bit k = bar
  // k + 1 of the phrase, mod 16). All neutral by default: the pattern is exactly what it was without them.
  MixKick, MixLast = MixKick + kDrumRoleCount - 1,
  LevelKick, LevelLast = LevelKick + kDrumRoleCount - 1,
  NudgeKick, NudgeLast = NudgeKick + kDrumRoleCount - 1,
  ChanceKick, ChanceLast = ChanceKick + kDrumRoleCount - 1,
  RegionKick, RegionLast = RegionKick + kDrumRoleCount - 1,
  // DS.4 (docs/plans/BR14.md "DS.4"): the per-drum PITCH, one row per DrumRole each — Pitch (cents, every note),
  // Variation (cents: each note moved by up to this, either way, seeded from the Seed, the bar and the note: repeatable),
  // Fill ramp (cents reached at the end of a fill, from 0 at its first note), Bend (cents each note glides by after its
  // start) and Bend time (ms the glide takes). The stage writes them into the notes' Hz (DrumSeqStage: hz =
  // drumKeyHz(key) · 2^(cents/1200), a bend a Pitch event); a pad follows them only while its Drum Sampler's "Pitch from
  // notes" is on (drum_kit.h). All 0 by default: the notes are exactly what they were.
  PitchKick, PitchLast = PitchKick + kDrumRoleCount - 1,
  PitchVarKick, PitchVarLast = PitchVarKick + kDrumRoleCount - 1,
  FillPitchKick, FillPitchLast = FillPitchKick + kDrumRoleCount - 1,
  BendKick, BendLast = BendKick + kDrumRoleCount - 1,
  BendMsKick, BendMsLast = BendMsKick + kDrumRoleCount - 1,
  Count
};
inline constexpr float kDrumMixMax = 2.0f, kDrumLevelMax = 2.0f, kDrumNudgeMaxMs = 50.0f;
inline constexpr float kDrumPitchMaxCents = 2400.0f, kDrumPitchVarMaxCents = 1200.0f;  // DS.4
inline constexpr float kDrumBendMinMs = 5.0f, kDrumBendMaxMs = 2000.0f, kDrumBendDefMs = 150.0f;
inline constexpr uint16_t kDrumAllBars = 0xFFFFu;
inline constexpr int32_t kDrumRegionBars = 16;  // the mask's bars (the longest Phrase)
constexpr DrumSeqParamId drumRoleParam(DrumSeqParamId first, DrumRole r) noexcept {
  return static_cast<DrumSeqParamId>(static_cast<uint16_t>(first) + static_cast<uint16_t>(r));
}
constexpr DrumSeqParamId drumMixParam(DrumRole r) noexcept { return drumRoleParam(DrumSeqParamId::MixKick, r); }
constexpr DrumSeqParamId drumLevelParam(DrumRole r) noexcept { return drumRoleParam(DrumSeqParamId::LevelKick, r); }
constexpr DrumSeqParamId drumNudgeParam(DrumRole r) noexcept { return drumRoleParam(DrumSeqParamId::NudgeKick, r); }
constexpr DrumSeqParamId drumChanceParam(DrumRole r) noexcept { return drumRoleParam(DrumSeqParamId::ChanceKick, r); }
constexpr DrumSeqParamId drumRegionParam(DrumRole r) noexcept { return drumRoleParam(DrumSeqParamId::RegionKick, r); }
constexpr DrumSeqParamId drumPitchParam(DrumRole r) noexcept { return drumRoleParam(DrumSeqParamId::PitchKick, r); }  // DS.4
constexpr DrumSeqParamId drumPitchVarParam(DrumRole r) noexcept { return drumRoleParam(DrumSeqParamId::PitchVarKick, r); }
constexpr DrumSeqParamId drumFillPitchParam(DrumRole r) noexcept { return drumRoleParam(DrumSeqParamId::FillPitchKick, r); }
constexpr DrumSeqParamId drumBendParam(DrumRole r) noexcept { return drumRoleParam(DrumSeqParamId::BendKick, r); }
constexpr DrumSeqParamId drumBendMsParam(DrumRole r) noexcept { return drumRoleParam(DrumSeqParamId::BendMsKick, r); }
// The role of a per-drum row id `id` in the run starting at `first` (−1: not in it).
constexpr int32_t drumRoleOf(DrumSeqParamId id, DrumSeqParamId first) noexcept {
  const int32_t k = static_cast<int32_t>(id) - static_cast<int32_t>(first);
  return k >= 0 && k < kDrumRoleCount ? k : -1;
}
constexpr DrumSeqParamId drumFollowParam(DrumRole r) noexcept {
  return static_cast<DrumSeqParamId>(static_cast<uint16_t>(DrumSeqParamId::FollowKick) + static_cast<uint16_t>(r));
}
constexpr WarpFollow drumDefaultFollow(DrumRole r) noexcept {
  return r == DrumRole::Kick || r == DrumRole::Snare ? WarpFollow::Bar : WarpFollow::Both;
}
struct DrumSeqParamInfo {
  DrumSeqParamId id;
  std::string_view name;     // the document's param name (an identifier)
  std::string_view label;    // shown
  float min, max, def;       // in the units setDrumSeqParam takes (an enum's index; a bool 0 / 1)
  float step;                // 0: continuous; 1: integers
  bool isBool;
  std::string_view choices;  // an enum's labels, '|'-separated, index = value
  bool runtime;              // a runtime param (read at each bar start)
  std::string_view unit = "";
  std::string_view help = "";  // what it does, in a line
};
inline constexpr int32_t kDrumPhraseBars[] = {1, 2, 4, 8, 16};  // Phrase's choices
// Grouping's values (GL.6): Auto, Vary, then the items of the beat count's list (at most kMaxGroupingChoices).
inline constexpr int32_t kDrumGroupingAuto = 0, kDrumGroupingVary = 1, kDrumGroupingFirstItem = 2;
inline constexpr int32_t kDrumGroupingValues = kDrumGroupingFirstItem + kMaxGroupingChoices;
inline constexpr DrumSeqParamInfo kDrumSeqParamInfo[] = {
    {DrumSeqParamId::Feel, "feel", "Feel", 0, kDrumFeelCount - 1, 1, 1, false,
     "Even|Backbeat|Depth|Laid back|Push|Tension|Timeline", true, "",
     "The style: where the drums sit against the beat and what each drum does. Changes from the next bar"},
    {DrumSeqParamId::Density, "density", "Density", 0, 2, 1, 0, false, "", true, "",
     "How many kicks, snares, percussion hits and open hats. From 1.1 the hi-hat pattern moves to the Ride (the knob "
     "alone decides that). A harder held note plays busier. Changes from the next bar"},
    {DrumSeqParamId::Ghosts, "ghosts", "Ghosts", 0, 2, 1, 0, false, "", true, "",
     "How many soft snare notes sit around the main hits. Does nothing in the Even feel (it has no ghost notes). "
     "Changes from the next bar"},
    {DrumSeqParamId::Open, "open", "Open", 0, 2, 1, 0, false, "", true, "",
     "How many open hats; when the Ride keeps time: how many bell accents. The Even feel has no open hats: there the "
     "knob does nothing unless the Ride keeps time. Changes from the next bar"},
    {DrumSeqParamId::Subdivide, "subdivide", "Subdivide", 0, 1, 0.25f, 0, false, "", true, "",
     "How often the hi-hat (or Ride) splits a long step in two, more often toward the end of a phrase; above 0, slow "
     "tempos also get soft in-between notes. Only steps longer than the others split: on an even grid it does nothing "
     "unless the tempo is slow. Changes from the next bar"},
    {DrumSeqParamId::Fill, "fill", "Fill", 0, 4, 1, 0, false, "", true, "beats",
     "How long the fill at the end of each phrase is, in beats (4: a whole bar of 4/4). 0: no fills. Above 1, phrases "
     "of 4 bars or more also get a shorter fill half way (and at their quarters). Needs a Snare or a Tom pad. Changes "
     "from the next bar"},
    {DrumSeqParamId::Flam, "flam", "Flam", 0, 1.5f, 1, 0, false, "", true, "",
     "How far drums that hit together are pulled apart in time. 0: exactly together. Does nothing with Linear on (no "
     "two drums hit together then). Changes from the next bar"},
    {DrumSeqParamId::Humanise, "humanise", "Humanise", 0, 1, 0.3f, 0, false, "", true, "",
     "Small random changes in timing (up to 10 ms) and loudness, like a player. Changes from the next bar"},
    {DrumSeqParamId::Phrase, "phrase", "Phrase", 0, 4, 2, 1, false, "1|2|4|8|16", true, "bars",
     "How many bars a phrase has: a fill ends it and a crash starts the next, counted from where the held note starts"},
    {DrumSeqParamId::LaneL, "laneL", "L steps", 0, static_cast<float>(DrumLane::Count) - 1, 0, 1, false,
     "Auto|Off|Kick|Snare|Hat|Open Hat|Ride|Bell|Tom|Perc 1|Perc 2|Shaker|Crash", true, "",
     "What the long steps of the groove play. Auto: the pattern decides; Off: nothing; a drum: only that drum"},
    {DrumSeqParamId::LaneS, "laneS", "s steps", 0, static_cast<float>(DrumLane::Count) - 1, 0, 1, false,
     "Auto|Off|Kick|Snare|Hat|Open Hat|Ride|Bell|Tom|Perc 1|Perc 2|Shaker|Crash", true, "",
     "What the short steps of the groove play. Auto: the pattern decides; Off: nothing; a drum: only that drum. Does "
     "nothing unless the groove has two step lengths (a MOS with hardness, or swing)"},
    {DrumSeqParamId::Linear, "linear", "Linear", 0, 1, 0, 1, true, "", true, "",
     "Only one drum plays at a time; where several would hit together the most important wins"},
    {DrumSeqParamId::Seed, "seed", "Seed", 0, 9999, 0, 1, false, "", true, "",
     "A different number gives a different pattern of the same kind (ties, ghost loudness, fill shapes)"},
    {DrumSeqParamId::Grouping, "grouping", "Grouping", 0, static_cast<float>(kDrumGroupingValues) - 1, 0, 1, false,
     "Auto|Vary|1st|2nd|3rd|4th", true, "",
     "How the beats of the bar are grouped (the groove's beats, else the time signature's): kick and snare land on the "
     "groups' starts, the hats fill them. Auto: the usual grouping of that count (7 = 2+2+3, 9 = 2+2+2+3, threes in "
     "6/8, 9/8, 12/8); Vary: a different grouping each phrase (and inside the beats), by the Seed; or one of the list"},
    {drumFollowParam(DrumRole::Kick), "followKick", "Kick follows", 0, kWarpFollowCount - 1, 1, 1, false, "Both|Bar|Beat", true, "",
     "Which layers of the track's groove the kick follows: both, the bar layer only or the beat layer only. Changes from the next bar"},
    {drumFollowParam(DrumRole::Snare), "followSnare", "Snare follows", 0, kWarpFollowCount - 1, 1, 1, false, "Both|Bar|Beat", true, "",
     "Which layers of the track's groove the snare follows: both, the bar layer only or the beat layer only. Changes from the next bar"},
    {drumFollowParam(DrumRole::Hat), "followHat", "Hat follows", 0, kWarpFollowCount - 1, 0, 1, false, "Both|Bar|Beat", true, "",
     "Which layers of the track's groove the hat follows: both, the bar layer only or the beat layer only. Changes from the next bar"},
    {drumFollowParam(DrumRole::OpenHat), "followOpenHat", "Open Hat follows", 0, kWarpFollowCount - 1, 0, 1, false, "Both|Bar|Beat", true, "",
     "Which layers of the track's groove the open hat follows: both, the bar layer only or the beat layer only. Changes from the next bar"},
    {drumFollowParam(DrumRole::Ride), "followRide", "Ride follows", 0, kWarpFollowCount - 1, 0, 1, false, "Both|Bar|Beat", true, "",
     "Which layers of the track's groove the ride follows: both, the bar layer only or the beat layer only. Changes from the next bar"},
    {drumFollowParam(DrumRole::Bell), "followBell", "Bell follows", 0, kWarpFollowCount - 1, 0, 1, false, "Both|Bar|Beat", true, "",
     "Which layers of the track's groove the bell follows: both, the bar layer only or the beat layer only. Changes from the next bar"},
    {drumFollowParam(DrumRole::Tom), "followTom", "Tom follows", 0, kWarpFollowCount - 1, 0, 1, false, "Both|Bar|Beat", true, "",
     "Which layers of the track's groove the tom follows: both, the bar layer only or the beat layer only. Changes from the next bar"},
    {drumFollowParam(DrumRole::Perc), "followPerc", "Perc 1 follows", 0, kWarpFollowCount - 1, 0, 1, false, "Both|Bar|Beat", true, "",
     "Which layers of the track's groove the perc 1 follows: both, the bar layer only or the beat layer only. Changes from the next bar"},
    {drumFollowParam(DrumRole::Perc2), "followPerc2", "Perc 2 follows", 0, kWarpFollowCount - 1, 0, 1, false, "Both|Bar|Beat", true, "",
     "Which layers of the track's groove the perc 2 follows: both, the bar layer only or the beat layer only. Changes from the next bar"},
    {drumFollowParam(DrumRole::Shaker), "followShaker", "Shaker follows", 0, kWarpFollowCount - 1, 0, 1, false, "Both|Bar|Beat", true, "",
     "Which layers of the track's groove the shaker follows: both, the bar layer only or the beat layer only. Changes from the next bar"},
    {drumFollowParam(DrumRole::Crash), "followCrash", "Crash follows", 0, kWarpFollowCount - 1, 0, 1, false, "Both|Bar|Beat", true, "",
     "Which layers of the track's groove the crash follows: both, the bar layer only or the beat layer only. Changes from the next bar"},
    {drumMixParam(DrumRole::Kick), "mixKick", "Kick density", 0, kDrumMixMax, 1, 0, false, "", true, "",
     "How much the kick plays, in the mix of the drums: 0 none, 1 as the pattern makes it, 2 twice as busy (where its part has more to give). The Density knob scales every drum on top. Changes from the next bar"},
    {drumMixParam(DrumRole::Snare), "mixSnare", "Snare density", 0, kDrumMixMax, 1, 0, false, "", true, "",
     "How much the snare plays, in the mix of the drums: 0 none, 1 as the pattern makes it, 2 twice as busy (where its part has more to give). The Density knob scales every drum on top. Changes from the next bar"},
    {drumMixParam(DrumRole::Hat), "mixHat", "Hat density", 0, kDrumMixMax, 1, 0, false, "", true, "",
     "How much the hat plays, in the mix of the drums: 0 none, 1 as the pattern makes it, 2 twice as busy (where its part has more to give). The Density knob scales every drum on top. Changes from the next bar"},
    {drumMixParam(DrumRole::OpenHat), "mixOpenHat", "Open Hat density", 0, kDrumMixMax, 1, 0, false, "", true, "",
     "How much the open hat plays, in the mix of the drums: 0 none, 1 as the pattern makes it, 2 twice as busy (where its part has more to give). The Density knob scales every drum on top. Changes from the next bar"},
    {drumMixParam(DrumRole::Ride), "mixRide", "Ride density", 0, kDrumMixMax, 1, 0, false, "", true, "",
     "How much the ride plays, in the mix of the drums: 0 none, 1 as the pattern makes it, 2 twice as busy (where its part has more to give). The Density knob scales every drum on top. Changes from the next bar"},
    {drumMixParam(DrumRole::Bell), "mixBell", "Bell density", 0, kDrumMixMax, 1, 0, false, "", true, "",
     "How much the bell plays, in the mix of the drums: 0 none, 1 as the pattern makes it, 2 twice as busy (where its part has more to give). The Density knob scales every drum on top. Changes from the next bar"},
    {drumMixParam(DrumRole::Tom), "mixTom", "Tom density", 0, kDrumMixMax, 1, 0, false, "", true, "",
     "How much the tom plays, in the mix of the drums: 0 none, 1 as the pattern makes it, 2 twice as busy (where its part has more to give). The Density knob scales every drum on top. Changes from the next bar"},
    {drumMixParam(DrumRole::Perc), "mixPerc", "Perc 1 density", 0, kDrumMixMax, 1, 0, false, "", true, "",
     "How much the perc 1 plays, in the mix of the drums: 0 none, 1 as the pattern makes it, 2 twice as busy (where its part has more to give). The Density knob scales every drum on top. Changes from the next bar"},
    {drumMixParam(DrumRole::Perc2), "mixPerc2", "Perc 2 density", 0, kDrumMixMax, 1, 0, false, "", true, "",
     "How much the perc 2 plays, in the mix of the drums: 0 none, 1 as the pattern makes it, 2 twice as busy (where its part has more to give). The Density knob scales every drum on top. Changes from the next bar"},
    {drumMixParam(DrumRole::Shaker), "mixShaker", "Shaker density", 0, kDrumMixMax, 1, 0, false, "", true, "",
     "How much the shaker plays, in the mix of the drums: 0 none, 1 as the pattern makes it, 2 twice as busy (where its part has more to give). The Density knob scales every drum on top. Changes from the next bar"},
    {drumMixParam(DrumRole::Crash), "mixCrash", "Crash density", 0, kDrumMixMax, 1, 0, false, "", true, "",
     "How much the crash plays, in the mix of the drums: 0 none, 1 as the pattern makes it, 2 twice as busy (where its part has more to give). The Density knob scales every drum on top. Changes from the next bar"},
    {drumLevelParam(DrumRole::Kick), "levelKick", "Kick level", 0, kDrumLevelMax, 1, 0, false, "", true, "",
     "The kick's loudness: its velocities scaled by this. Changes from the next bar"},
    {drumLevelParam(DrumRole::Snare), "levelSnare", "Snare level", 0, kDrumLevelMax, 1, 0, false, "", true, "",
     "The snare's loudness: its velocities scaled by this. Changes from the next bar"},
    {drumLevelParam(DrumRole::Hat), "levelHat", "Hat level", 0, kDrumLevelMax, 1, 0, false, "", true, "",
     "The hat's loudness: its velocities scaled by this. Changes from the next bar"},
    {drumLevelParam(DrumRole::OpenHat), "levelOpenHat", "Open Hat level", 0, kDrumLevelMax, 1, 0, false, "", true, "",
     "The open hat's loudness: its velocities scaled by this. Changes from the next bar"},
    {drumLevelParam(DrumRole::Ride), "levelRide", "Ride level", 0, kDrumLevelMax, 1, 0, false, "", true, "",
     "The ride's loudness: its velocities scaled by this. Changes from the next bar"},
    {drumLevelParam(DrumRole::Bell), "levelBell", "Bell level", 0, kDrumLevelMax, 1, 0, false, "", true, "",
     "The bell's loudness: its velocities scaled by this. Changes from the next bar"},
    {drumLevelParam(DrumRole::Tom), "levelTom", "Tom level", 0, kDrumLevelMax, 1, 0, false, "", true, "",
     "The tom's loudness: its velocities scaled by this. Changes from the next bar"},
    {drumLevelParam(DrumRole::Perc), "levelPerc", "Perc 1 level", 0, kDrumLevelMax, 1, 0, false, "", true, "",
     "The perc 1's loudness: its velocities scaled by this. Changes from the next bar"},
    {drumLevelParam(DrumRole::Perc2), "levelPerc2", "Perc 2 level", 0, kDrumLevelMax, 1, 0, false, "", true, "",
     "The perc 2's loudness: its velocities scaled by this. Changes from the next bar"},
    {drumLevelParam(DrumRole::Shaker), "levelShaker", "Shaker level", 0, kDrumLevelMax, 1, 0, false, "", true, "",
     "The shaker's loudness: its velocities scaled by this. Changes from the next bar"},
    {drumLevelParam(DrumRole::Crash), "levelCrash", "Crash level", 0, kDrumLevelMax, 1, 0, false, "", true, "",
     "The crash's loudness: its velocities scaled by this. Changes from the next bar"},
    {drumNudgeParam(DrumRole::Kick), "nudgeKick", "Kick nudge", -kDrumNudgeMaxMs, kDrumNudgeMaxMs, 0, 0, false, "", true, "ms",
     "Moves every kick note earlier (negative) or later in time by this many milliseconds. Changes from the next bar"},
    {drumNudgeParam(DrumRole::Snare), "nudgeSnare", "Snare nudge", -kDrumNudgeMaxMs, kDrumNudgeMaxMs, 0, 0, false, "", true, "ms",
     "Moves every snare note earlier (negative) or later in time by this many milliseconds. Changes from the next bar"},
    {drumNudgeParam(DrumRole::Hat), "nudgeHat", "Hat nudge", -kDrumNudgeMaxMs, kDrumNudgeMaxMs, 0, 0, false, "", true, "ms",
     "Moves every hat note earlier (negative) or later in time by this many milliseconds. Changes from the next bar"},
    {drumNudgeParam(DrumRole::OpenHat), "nudgeOpenHat", "Open Hat nudge", -kDrumNudgeMaxMs, kDrumNudgeMaxMs, 0, 0, false, "", true, "ms",
     "Moves every open hat note earlier (negative) or later in time by this many milliseconds. Changes from the next bar"},
    {drumNudgeParam(DrumRole::Ride), "nudgeRide", "Ride nudge", -kDrumNudgeMaxMs, kDrumNudgeMaxMs, 0, 0, false, "", true, "ms",
     "Moves every ride note earlier (negative) or later in time by this many milliseconds. Changes from the next bar"},
    {drumNudgeParam(DrumRole::Bell), "nudgeBell", "Bell nudge", -kDrumNudgeMaxMs, kDrumNudgeMaxMs, 0, 0, false, "", true, "ms",
     "Moves every bell note earlier (negative) or later in time by this many milliseconds. Changes from the next bar"},
    {drumNudgeParam(DrumRole::Tom), "nudgeTom", "Tom nudge", -kDrumNudgeMaxMs, kDrumNudgeMaxMs, 0, 0, false, "", true, "ms",
     "Moves every tom note earlier (negative) or later in time by this many milliseconds. Changes from the next bar"},
    {drumNudgeParam(DrumRole::Perc), "nudgePerc", "Perc 1 nudge", -kDrumNudgeMaxMs, kDrumNudgeMaxMs, 0, 0, false, "", true, "ms",
     "Moves every perc 1 note earlier (negative) or later in time by this many milliseconds. Changes from the next bar"},
    {drumNudgeParam(DrumRole::Perc2), "nudgePerc2", "Perc 2 nudge", -kDrumNudgeMaxMs, kDrumNudgeMaxMs, 0, 0, false, "", true, "ms",
     "Moves every perc 2 note earlier (negative) or later in time by this many milliseconds. Changes from the next bar"},
    {drumNudgeParam(DrumRole::Shaker), "nudgeShaker", "Shaker nudge", -kDrumNudgeMaxMs, kDrumNudgeMaxMs, 0, 0, false, "", true, "ms",
     "Moves every shaker note earlier (negative) or later in time by this many milliseconds. Changes from the next bar"},
    {drumNudgeParam(DrumRole::Crash), "nudgeCrash", "Crash nudge", -kDrumNudgeMaxMs, kDrumNudgeMaxMs, 0, 0, false, "", true, "ms",
     "Moves every crash note earlier (negative) or later in time by this many milliseconds. Changes from the next bar"},
    {drumChanceParam(DrumRole::Kick), "chanceKick", "Kick chance", 0, 1, 1, 0, false, "", true, "",
     "The chance each kick note plays (repeatable: the Seed decides which). 1: every one. Changes from the next bar"},
    {drumChanceParam(DrumRole::Snare), "chanceSnare", "Snare chance", 0, 1, 1, 0, false, "", true, "",
     "The chance each snare note plays (repeatable: the Seed decides which). 1: every one. Changes from the next bar"},
    {drumChanceParam(DrumRole::Hat), "chanceHat", "Hat chance", 0, 1, 1, 0, false, "", true, "",
     "The chance each hat note plays (repeatable: the Seed decides which). 1: every one. Changes from the next bar"},
    {drumChanceParam(DrumRole::OpenHat), "chanceOpenHat", "Open Hat chance", 0, 1, 1, 0, false, "", true, "",
     "The chance each open hat note plays (repeatable: the Seed decides which). 1: every one. Changes from the next bar"},
    {drumChanceParam(DrumRole::Ride), "chanceRide", "Ride chance", 0, 1, 1, 0, false, "", true, "",
     "The chance each ride note plays (repeatable: the Seed decides which). 1: every one. Changes from the next bar"},
    {drumChanceParam(DrumRole::Bell), "chanceBell", "Bell chance", 0, 1, 1, 0, false, "", true, "",
     "The chance each bell note plays (repeatable: the Seed decides which). 1: every one. Changes from the next bar"},
    {drumChanceParam(DrumRole::Tom), "chanceTom", "Tom chance", 0, 1, 1, 0, false, "", true, "",
     "The chance each tom note plays (repeatable: the Seed decides which). 1: every one. Changes from the next bar"},
    {drumChanceParam(DrumRole::Perc), "chancePerc", "Perc 1 chance", 0, 1, 1, 0, false, "", true, "",
     "The chance each perc 1 note plays (repeatable: the Seed decides which). 1: every one. Changes from the next bar"},
    {drumChanceParam(DrumRole::Perc2), "chancePerc2", "Perc 2 chance", 0, 1, 1, 0, false, "", true, "",
     "The chance each perc 2 note plays (repeatable: the Seed decides which). 1: every one. Changes from the next bar"},
    {drumChanceParam(DrumRole::Shaker), "chanceShaker", "Shaker chance", 0, 1, 1, 0, false, "", true, "",
     "The chance each shaker note plays (repeatable: the Seed decides which). 1: every one. Changes from the next bar"},
    {drumChanceParam(DrumRole::Crash), "chanceCrash", "Crash chance", 0, 1, 1, 0, false, "", true, "",
     "The chance each crash note plays (repeatable: the Seed decides which). 1: every one. Changes from the next bar"},
    {drumRegionParam(DrumRole::Kick), "barsKick", "Kick bars", 0, 65535, 65535, 1, false, "", true, "",
     "The bars of the phrase the kick plays in (a bit per bar, bar 1 the lowest). Changes from the next bar"},
    {drumRegionParam(DrumRole::Snare), "barsSnare", "Snare bars", 0, 65535, 65535, 1, false, "", true, "",
     "The bars of the phrase the snare plays in (a bit per bar, bar 1 the lowest). Changes from the next bar"},
    {drumRegionParam(DrumRole::Hat), "barsHat", "Hat bars", 0, 65535, 65535, 1, false, "", true, "",
     "The bars of the phrase the hat plays in (a bit per bar, bar 1 the lowest). Changes from the next bar"},
    {drumRegionParam(DrumRole::OpenHat), "barsOpenHat", "Open Hat bars", 0, 65535, 65535, 1, false, "", true, "",
     "The bars of the phrase the open hat plays in (a bit per bar, bar 1 the lowest). Changes from the next bar"},
    {drumRegionParam(DrumRole::Ride), "barsRide", "Ride bars", 0, 65535, 65535, 1, false, "", true, "",
     "The bars of the phrase the ride plays in (a bit per bar, bar 1 the lowest). Changes from the next bar"},
    {drumRegionParam(DrumRole::Bell), "barsBell", "Bell bars", 0, 65535, 65535, 1, false, "", true, "",
     "The bars of the phrase the bell plays in (a bit per bar, bar 1 the lowest). Changes from the next bar"},
    {drumRegionParam(DrumRole::Tom), "barsTom", "Tom bars", 0, 65535, 65535, 1, false, "", true, "",
     "The bars of the phrase the tom plays in (a bit per bar, bar 1 the lowest). Changes from the next bar"},
    {drumRegionParam(DrumRole::Perc), "barsPerc", "Perc 1 bars", 0, 65535, 65535, 1, false, "", true, "",
     "The bars of the phrase the perc 1 plays in (a bit per bar, bar 1 the lowest). Changes from the next bar"},
    {drumRegionParam(DrumRole::Perc2), "barsPerc2", "Perc 2 bars", 0, 65535, 65535, 1, false, "", true, "",
     "The bars of the phrase the perc 2 plays in (a bit per bar, bar 1 the lowest). Changes from the next bar"},
    {drumRegionParam(DrumRole::Shaker), "barsShaker", "Shaker bars", 0, 65535, 65535, 1, false, "", true, "",
     "The bars of the phrase the shaker plays in (a bit per bar, bar 1 the lowest). Changes from the next bar"},
    {drumRegionParam(DrumRole::Crash), "barsCrash", "Crash bars", 0, 65535, 65535, 1, false, "", true, "",
     "The bars of the phrase the crash plays in (a bit per bar, bar 1 the lowest). Changes from the next bar"},
    {drumPitchParam(DrumRole::Kick), "pitchKick", "Kick pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Moves every kick note up (positive) or down in pitch, in cents. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchParam(DrumRole::Snare), "pitchSnare", "Snare pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Moves every snare note up (positive) or down in pitch, in cents. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchParam(DrumRole::Hat), "pitchHat", "Hat pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Moves every hat note up (positive) or down in pitch, in cents. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchParam(DrumRole::OpenHat), "pitchOpenHat", "Open Hat pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Moves every open hat note up (positive) or down in pitch, in cents. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchParam(DrumRole::Ride), "pitchRide", "Ride pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Moves every ride note up (positive) or down in pitch, in cents. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchParam(DrumRole::Bell), "pitchBell", "Bell pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Moves every bell note up (positive) or down in pitch, in cents. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchParam(DrumRole::Tom), "pitchTom", "Tom pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Moves every tom note up (positive) or down in pitch, in cents. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchParam(DrumRole::Perc), "pitchPerc", "Perc 1 pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Moves every perc 1 note up (positive) or down in pitch, in cents. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchParam(DrumRole::Perc2), "pitchPerc2", "Perc 2 pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Moves every perc 2 note up (positive) or down in pitch, in cents. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchParam(DrumRole::Shaker), "pitchShaker", "Shaker pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Moves every shaker note up (positive) or down in pitch, in cents. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchParam(DrumRole::Crash), "pitchCrash", "Crash pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Moves every crash note up (positive) or down in pitch, in cents. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchVarParam(DrumRole::Kick), "pitchVarKick", "Kick pitch variation", 0, kDrumPitchVarMaxCents, 0, 0, false, "", true, "cents",
     "Moves each kick note by up to this many cents, up or down (repeatable: the Seed decides how far). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchVarParam(DrumRole::Snare), "pitchVarSnare", "Snare pitch variation", 0, kDrumPitchVarMaxCents, 0, 0, false, "", true, "cents",
     "Moves each snare note by up to this many cents, up or down (repeatable: the Seed decides how far). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchVarParam(DrumRole::Hat), "pitchVarHat", "Hat pitch variation", 0, kDrumPitchVarMaxCents, 0, 0, false, "", true, "cents",
     "Moves each hat note by up to this many cents, up or down (repeatable: the Seed decides how far). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchVarParam(DrumRole::OpenHat), "pitchVarOpenHat", "Open Hat pitch variation", 0, kDrumPitchVarMaxCents, 0, 0, false, "", true, "cents",
     "Moves each open hat note by up to this many cents, up or down (repeatable: the Seed decides how far). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchVarParam(DrumRole::Ride), "pitchVarRide", "Ride pitch variation", 0, kDrumPitchVarMaxCents, 0, 0, false, "", true, "cents",
     "Moves each ride note by up to this many cents, up or down (repeatable: the Seed decides how far). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchVarParam(DrumRole::Bell), "pitchVarBell", "Bell pitch variation", 0, kDrumPitchVarMaxCents, 0, 0, false, "", true, "cents",
     "Moves each bell note by up to this many cents, up or down (repeatable: the Seed decides how far). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchVarParam(DrumRole::Tom), "pitchVarTom", "Tom pitch variation", 0, kDrumPitchVarMaxCents, 0, 0, false, "", true, "cents",
     "Moves each tom note by up to this many cents, up or down (repeatable: the Seed decides how far). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchVarParam(DrumRole::Perc), "pitchVarPerc", "Perc 1 pitch variation", 0, kDrumPitchVarMaxCents, 0, 0, false, "", true, "cents",
     "Moves each perc 1 note by up to this many cents, up or down (repeatable: the Seed decides how far). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchVarParam(DrumRole::Perc2), "pitchVarPerc2", "Perc 2 pitch variation", 0, kDrumPitchVarMaxCents, 0, 0, false, "", true, "cents",
     "Moves each perc 2 note by up to this many cents, up or down (repeatable: the Seed decides how far). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchVarParam(DrumRole::Shaker), "pitchVarShaker", "Shaker pitch variation", 0, kDrumPitchVarMaxCents, 0, 0, false, "", true, "cents",
     "Moves each shaker note by up to this many cents, up or down (repeatable: the Seed decides how far). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumPitchVarParam(DrumRole::Crash), "pitchVarCrash", "Crash pitch variation", 0, kDrumPitchVarMaxCents, 0, 0, false, "", true, "cents",
     "Moves each crash note by up to this many cents, up or down (repeatable: the Seed decides how far). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumFillPitchParam(DrumRole::Kick), "fillPitchKick", "Kick fill pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Bends the kick's notes in a fill: from 0 at the fill's first note to this many cents at its end. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumFillPitchParam(DrumRole::Snare), "fillPitchSnare", "Snare fill pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Bends the snare's notes in a fill: from 0 at the fill's first note to this many cents at its end. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumFillPitchParam(DrumRole::Hat), "fillPitchHat", "Hat fill pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Bends the hat's notes in a fill: from 0 at the fill's first note to this many cents at its end. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumFillPitchParam(DrumRole::OpenHat), "fillPitchOpenHat", "Open Hat fill pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Bends the open hat's notes in a fill: from 0 at the fill's first note to this many cents at its end. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumFillPitchParam(DrumRole::Ride), "fillPitchRide", "Ride fill pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Bends the ride's notes in a fill: from 0 at the fill's first note to this many cents at its end. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumFillPitchParam(DrumRole::Bell), "fillPitchBell", "Bell fill pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Bends the bell's notes in a fill: from 0 at the fill's first note to this many cents at its end. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumFillPitchParam(DrumRole::Tom), "fillPitchTom", "Tom fill pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Bends the tom's notes in a fill: from 0 at the fill's first note to this many cents at its end. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumFillPitchParam(DrumRole::Perc), "fillPitchPerc", "Perc 1 fill pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Bends the perc 1's notes in a fill: from 0 at the fill's first note to this many cents at its end. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumFillPitchParam(DrumRole::Perc2), "fillPitchPerc2", "Perc 2 fill pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Bends the perc 2's notes in a fill: from 0 at the fill's first note to this many cents at its end. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumFillPitchParam(DrumRole::Shaker), "fillPitchShaker", "Shaker fill pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Bends the shaker's notes in a fill: from 0 at the fill's first note to this many cents at its end. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumFillPitchParam(DrumRole::Crash), "fillPitchCrash", "Crash fill pitch", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "Bends the crash's notes in a fill: from 0 at the fill's first note to this many cents at its end. Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendParam(DrumRole::Kick), "bendKick", "Kick bend", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "How far each kick note glides in pitch after it starts, in cents (negative: down, a tom's drop). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendParam(DrumRole::Snare), "bendSnare", "Snare bend", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "How far each snare note glides in pitch after it starts, in cents (negative: down, a tom's drop). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendParam(DrumRole::Hat), "bendHat", "Hat bend", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "How far each hat note glides in pitch after it starts, in cents (negative: down, a tom's drop). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendParam(DrumRole::OpenHat), "bendOpenHat", "Open Hat bend", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "How far each open hat note glides in pitch after it starts, in cents (negative: down, a tom's drop). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendParam(DrumRole::Ride), "bendRide", "Ride bend", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "How far each ride note glides in pitch after it starts, in cents (negative: down, a tom's drop). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendParam(DrumRole::Bell), "bendBell", "Bell bend", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "How far each bell note glides in pitch after it starts, in cents (negative: down, a tom's drop). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendParam(DrumRole::Tom), "bendTom", "Tom bend", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "How far each tom note glides in pitch after it starts, in cents (negative: down, a tom's drop). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendParam(DrumRole::Perc), "bendPerc", "Perc 1 bend", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "How far each perc 1 note glides in pitch after it starts, in cents (negative: down, a tom's drop). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendParam(DrumRole::Perc2), "bendPerc2", "Perc 2 bend", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "How far each perc 2 note glides in pitch after it starts, in cents (negative: down, a tom's drop). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendParam(DrumRole::Shaker), "bendShaker", "Shaker bend", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "How far each shaker note glides in pitch after it starts, in cents (negative: down, a tom's drop). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendParam(DrumRole::Crash), "bendCrash", "Crash bend", -kDrumPitchMaxCents, kDrumPitchMaxCents, 0, 0, false, "", true, "cents",
     "How far each crash note glides in pitch after it starts, in cents (negative: down, a tom's drop). Sounds only while the Drum Sampler's Pitch from notes is on. Changes from the next bar"},
    {drumBendMsParam(DrumRole::Kick), "bendMsKick", "Kick bend time", kDrumBendMinMs, kDrumBendMaxMs, kDrumBendDefMs, 0, false, "", true, "ms",
     "How long the kick's bend takes, in milliseconds. Changes from the next bar"},
    {drumBendMsParam(DrumRole::Snare), "bendMsSnare", "Snare bend time", kDrumBendMinMs, kDrumBendMaxMs, kDrumBendDefMs, 0, false, "", true, "ms",
     "How long the snare's bend takes, in milliseconds. Changes from the next bar"},
    {drumBendMsParam(DrumRole::Hat), "bendMsHat", "Hat bend time", kDrumBendMinMs, kDrumBendMaxMs, kDrumBendDefMs, 0, false, "", true, "ms",
     "How long the hat's bend takes, in milliseconds. Changes from the next bar"},
    {drumBendMsParam(DrumRole::OpenHat), "bendMsOpenHat", "Open Hat bend time", kDrumBendMinMs, kDrumBendMaxMs, kDrumBendDefMs, 0, false, "", true, "ms",
     "How long the open hat's bend takes, in milliseconds. Changes from the next bar"},
    {drumBendMsParam(DrumRole::Ride), "bendMsRide", "Ride bend time", kDrumBendMinMs, kDrumBendMaxMs, kDrumBendDefMs, 0, false, "", true, "ms",
     "How long the ride's bend takes, in milliseconds. Changes from the next bar"},
    {drumBendMsParam(DrumRole::Bell), "bendMsBell", "Bell bend time", kDrumBendMinMs, kDrumBendMaxMs, kDrumBendDefMs, 0, false, "", true, "ms",
     "How long the bell's bend takes, in milliseconds. Changes from the next bar"},
    {drumBendMsParam(DrumRole::Tom), "bendMsTom", "Tom bend time", kDrumBendMinMs, kDrumBendMaxMs, kDrumBendDefMs, 0, false, "", true, "ms",
     "How long the tom's bend takes, in milliseconds. Changes from the next bar"},
    {drumBendMsParam(DrumRole::Perc), "bendMsPerc", "Perc 1 bend time", kDrumBendMinMs, kDrumBendMaxMs, kDrumBendDefMs, 0, false, "", true, "ms",
     "How long the perc 1's bend takes, in milliseconds. Changes from the next bar"},
    {drumBendMsParam(DrumRole::Perc2), "bendMsPerc2", "Perc 2 bend time", kDrumBendMinMs, kDrumBendMaxMs, kDrumBendDefMs, 0, false, "", true, "ms",
     "How long the perc 2's bend takes, in milliseconds. Changes from the next bar"},
    {drumBendMsParam(DrumRole::Shaker), "bendMsShaker", "Shaker bend time", kDrumBendMinMs, kDrumBendMaxMs, kDrumBendDefMs, 0, false, "", true, "ms",
     "How long the shaker's bend takes, in milliseconds. Changes from the next bar"},
    {drumBendMsParam(DrumRole::Crash), "bendMsCrash", "Crash bend time", kDrumBendMinMs, kDrumBendMaxMs, kDrumBendDefMs, 0, false, "", true, "ms",
     "How long the crash's bend takes, in milliseconds. Changes from the next bar"},
};
consteval bool drumSeqParamInfoInOrder() {
  for (size_t i = 0; i < std::size(kDrumSeqParamInfo); ++i)
    if (static_cast<size_t>(kDrumSeqParamInfo[i].id) != i) return false;
  return true;
}
static_assert(std::size(kDrumSeqParamInfo) == static_cast<size_t>(DrumSeqParamId::Count), "kDrumSeqParamInfo: one row per id");
static_assert(drumSeqParamInfoInOrder(), "kDrumSeqParamInfo: rows in DrumSeqParamId order");
consteval bool drumSeqChoicesMatchRanges() {
  for (const DrumSeqParamInfo& r : kDrumSeqParamInfo) {
    if (r.choices.empty()) continue;
    size_t n = 1;
    for (const char c : r.choices) n += c == '|' ? 1 : 0;
    if (static_cast<float>(n) != r.max - r.min + 1) return false;
  }
  return true;
}
static_assert(drumSeqChoicesMatchRanges(), "kDrumSeqParamInfo: an enum's choices are one per value of its range");
inline const DrumSeqParamInfo& drumSeqParamInfo(DrumSeqParamId id) noexcept {
  return kDrumSeqParamInfo[static_cast<size_t>(id)];
}
// Values as floats: enums and ints rounded, booleans > 0.5; Phrase is the index into kDrumPhraseBars. RT-safe.
void setDrumSeqParam(DrumParams& p, DrumSeqParamId id, float value) noexcept;

// ---- The seeded generator, exposed for the tests (bit-exact ports of lattice util.ts) ------------------------------------
// hashN: FNV-like mix of 32-bit integers; mulberry32: the PRNG, uniform in [0, 1).
constexpr uint32_t drumHashStep(uint32_t h, uint32_t x) noexcept {
  h ^= x;
  h *= 16777619u;
  h ^= h >> 13;
  return h;
}
template <class... Ints>
constexpr uint32_t drumHash(Ints... xs) noexcept {
  uint32_t h = 2166136261u;
  ((h = drumHashStep(h, static_cast<uint32_t>(xs))), ...);
  return h;
}
struct DrumRng {
  uint32_t a = 0;
  constexpr explicit DrumRng(uint32_t seed) noexcept : a(seed) {}
  constexpr double next() noexcept {  // RT-safe
    a += 0x6d2b79f5u;
    uint32_t t = (a ^ a >> 15) * (1u | a);
    t = (t + (t ^ t >> 7) * (61u | t)) ^ t;
    return static_cast<double>(t ^ t >> 14) / 4294967296.0;
  }
  // Roughly normal, σ ≈ 1 (the sum of four draws).
  constexpr double gauss() noexcept {
    const double a0 = next(), a1 = next(), a2 = next(), a3 = next();
    return (a0 + a1 + a2 + a3 - 2.0) * 1.73;
  }
};

}  // namespace pq::engine
