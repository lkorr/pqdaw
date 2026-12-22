#pragma once

// Built-in modules (BS.4: one part of them; what a module is, the catalogue: modules.h).

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/model.h"
#include "pq/document/module_enums.h"
#include "pq/document/panel.h"
#include "pq/dsp/curve.h"

namespace pq::doc {

// ---- FD.2: lane cables — Lanes, Merge, Unpack, Pack (docs/plans/FD.md "Design", "FD.2"; lanes.h; lower.h "Lane cables") --
// A LANE CABLE is a cable N channels wide (N = 1 … 16 in total, not per ear; BR22.E: any N): every block on it runs once per lane
// (one Delay Tap = N delay lines, one EQ Band = N filters; the compiler schedules one op per channel, state per
// channel), and a lane cable into a control makes that control per lane. Four groups of `pack` / `channel` atom blocks
// (aliases: no op of their own is scheduled) make and end one:
//   Lanes    stereo → N lanes: L to the even lanes, R to the odd ones (a mono input to all): channel(In, 0),
//            channel(In, 1) packed, then doubled (pack(s, s)) up to N. Costs nothing. BR22.E: an odd N has a middle
//            lane that is both ears' (lanes.h laneEar): (L + R) / 2 here, to both × 1 / √2 in Merge.
//   Merge    N lanes → stereo: the even lanes summed to L, the odd ones to R, each × 1 / √(N / 2) (N incoherent lanes
//            keep their power; Lanes → Merge is × √(N / 2), N = 2: the identity). N − 2 adds and 2 multiplies a sample.
//   Unpack   a lane cable → N mono outputs (channel(In, i)): N output jacks on its face. Costs nothing.
//   Pack     N mono inputs → a lane cable: N input jacks on its face (each takes the first channel of what is plugged
//            in, so the cable is exactly N wide), packed pairwise. Costs nothing.
// N is the group's setting kLaneCountSetting (which module it is: kLaneModuleSetting); the face's N chip (the views'
// "lanecount" element on that setting) runs ops::setLaneCount, which rebuilds the inside (edit_ops.h "FD.2"). A Merge or
// an Unpack whose N differs from its cable's, like a lane cable into Lanes, is refused at the module's input (lanes.h
// LaneWidths::bound: they read In channel by channel): the cable is cut and says so.
// Faces: Lanes / Merge 120 × 46 (the name, SL.2 the Stereo | Mono cells beside it — kLaneStereoElement —, the N chip
// under both); Unpack / Pack (no room for the cells: the block menu's Stereo Lanes) 152 wide (the name, the chip, the main jack — In
// for Unpack, Out for Pack — and the lane jacks eight to a row, numbered). Lane i's jack is panel element
// kLaneJackBase + i, bound to lane i's block: ops::setLaneCount keeps the blocks (and so the cables) of the lanes that
// stay.
// SL.1 (docs/plans/SL.md; lanes.h "STEREO LANES"): with the group setting kLaneStereoSetting the module's lanes are
// STEREO — lane k is the channel pair (2k, 2k + 1), N = 1 … 8 lanes on 2N channels (ops::setLaneStereo sets it for
// the whole cable):
//   Lanes    stereo → N stereo lanes: every lane is the input pair (the same L R L R … layout, 2N channels wide).
//   Merge    N stereo lanes → stereo: the lanes' lefts summed to L, their rights to R, each × 1 / √N (laneMergeGain:
//            the same rule — 1 / √(channels per ear)).
//   Unpack   N STEREO output jacks: lane k's block is a `pack` of channel(In, 2k) and channel(In, 2k + 1).
//   Pack     N STEREO input jacks: lane k's block is a child group "k" (In → channel 0, channel 1 → pack → Out), so a
//            stereo cable gives both its channels and a mono one fills both; anything wider is refused at that jack
//            (lanes.h LaneWidths::bound).
enum class LaneModule : uint8_t { None = 0, Lanes, Merge, Unpack, Pack };
inline constexpr std::string_view kLaneModuleSetting = "laneModule", kLaneCountSetting = "lanes";
inline constexpr uint32_t kDefaultLaneCount = 8, kMaxLaneCount = 16;
inline constexpr uint32_t kLaneJackBase = 100;  // the panel element id of lane 0's jack (Unpack, Pack)
inline constexpr uint32_t kLaneChipElement = 3; // … of the N chip
constexpr bool laneCountValid(uint32_t n) noexcept { return n >= 1 && n <= kMaxLaneCount; }
std::string_view laneModuleName(LaneModule m) noexcept;  // "Lanes", "Merge", "Unpack", "Pack"
// Merge's gain on each ear: 1 / √(channels per ear) — mono lanes 1 / √(N / 2), stereo lanes (SL.1) 1 / √N.
double laneMergeGain(uint32_t lanes, bool stereo = false) noexcept;
struct LaneModuleRoles {
  DeviceId group;
  // Unpack: lane i's channel block (its output "out" is lane i); Pack: lane i's input block (its input "x"). Else empty.
  std::vector<DeviceId> lane;
  std::vector<DeviceId> inner;  // every other block inside
};
struct LaneModuleOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = the module's name
  uint32_t lanes = kDefaultLaneCount;  // 1 … 16 (anything else: 8)
  bool stereo = false;                 // SL.1: stereo lanes (N = 1 … 8; more: 8)
  bool active = true;
};
BlockSet laneModuleBlocks(IdSource& ids, LaneModule kind, const LaneModuleOptions& o = {}, LaneModuleRoles* roles = nullptr);
// The inside of lane module `kind` in group `group` for `lanes` lanes: its blocks and wires (no group device). `keep`:
// lane blocks that exist already (Unpack / Pack: the first min(keep.size(), lanes) lanes use them, made and wired
// before; only the missing ones are made). What laneModuleBlocks and ops::setLaneCount place. SL.1: `stereo`: for
// stereo lanes (a kept lane block must be one of that kind — a stereo Unpack's kept `pack` gets its two channel picks
// again, they are not lane blocks; a stereo Pack's kept child group is whole).
BlockSet laneModuleInside(IdSource& ids, LaneModule kind, DeviceId group, uint32_t lanes, std::span<const DeviceId> keep = {},
                          LaneModuleRoles* roles = nullptr, bool stereo = false);
// Its face (`laneBlocks`: Unpack / Pack's lane blocks, `lanes` of them; `stereo`: their kind — a stereo Pack's jack is
// its lane group's main input).
Panel laneModulePanel(LaneModule kind, DeviceId group, uint32_t lanes, std::span<const DeviceId> laneBlocks, bool stereo = false);
// The lane module `group` is (by its settings), nullopt: not one. `lane`: the blocks its panel's lane jacks name, in
// lane order, as far as they are still its members; `inner`: its other (direct) members. `stereo`: kLaneStereoSetting.
struct LaneModuleInfo {
  LaneModule kind = LaneModule::None;
  uint32_t lanes = 0;
  bool stereo = false;
  LaneModuleRoles roles;
};
std::optional<LaneModuleInfo> laneModuleInfo(const Project& p, DeviceId group);

// ---- FD.3: Spread — a source with a different value per lane (docs/plans/FD.md "Design", "FD.3") ------------------------
// A group with ONE output, a lane cable of N lanes (1 … 16; its setting kLaneCountSetting, the same N chip as the
// lane modules: ops::setLaneCount):
//     value_i = Min + (Max − Min) · t_i        one `lerp(Min, Max, t)` atom, t = the N constants t_i packed
//   Min, Max   value blocks (role kSpreadRoleSetting; automatable, wire targets like any control). Their curve is
//              linear 0 … 1 unless the builder gives another (SpreadOptions: seconds for delay lengths). Both are
//              RANGED (model.h kValueRangedSetting): while nothing drives them the compiler knows their curve's range,
//              so the output's range is known — every lane lies between Min's and Max's smallest and largest values —
//              and a delay loop whose times are a Spread with both floors above 0 runs in sub-blocks (graph/
//              value_range.h; `lerp` over a constant t in [0, 1] is the hull of its ends).
//   t_i        constants per SHAPE (the setting kSpreadShapeSetting; spreadFractions), all in [0, 1]:
//     Even     t_i = i / (N − 1): lane 0 is Min, the last lane Max (one lane: ½, the middle).
//     Random   t_i uniform in [0, 1) from the SEED (kSpreadSeedSetting, 0 … kSpreadMaxSeed) and i alone (a hash:
//              the same seed gives the same values in every project, and a lane keeps its value when N changes).
//              Reshuffle is the next seed (spreadNextSeed).
//     Scatter  for delay lengths: fixed tables per N (tools/fixtures/spread_scatter.mjs) with this property —
//              STRATIFIED: lane i lies in the middle 80 % of the i-th of N equal parts of [0, 1] (ascending, no two
//              closer than 0.2 / N, none on Min or Max), and NO SMALL-INTEGER RATIO: at each typical ratio Max / Min
//              of kScatterRatios, and at Min = 0, no two lanes' values are within kScatterTolerance (relative) of a
//              ratio p : q of whole numbers up to kScatterMaxInt — two lanes' echoes do not land on the same sample
//              for their first 8 rounds. It cannot hold at EVERY Min / Max: values are affine in t, so a pair's
//              ratio moves continuously from 1 towards t_i / t_j as Max / Min grows and crosses the fractions
//              between; the tables are clear at the listed ratios (and so near them).
// The shape, the seed and N are STRUCTURAL: ops::setSpread (edit_ops.h "FD.3") rebuilds the constants, the packs and
// the lerp in one undo step and keeps Min, Max and every cable. Cost: the constants and packs schedule nothing; the
// lerp is N param-rate values, computed in the blocks in which Min or Max moves.
// N ON CONNECT: a cable from a Spread's output takes the lane count of the lane cable its signal meets, when the
// document can tell at the edit (ops::addWire: lanes.h laneWidthAhead), in the same undo step; else N stays as set
// and a mismatch is the usual width refusal.
// Its face (168 × 66): the name, the N chip, the "spread" element (the N values as ticks on a line over Min's travel,
// between the draggable Min and Max handles; their readouts), the "spreadshape" cells Even | Random | Scatter and,
// for Random, the seed cell (a click reshuffles).
// SL.1: with kLaneStereoSetting (ops::setLaneStereo / setSpread) the output is N STEREO lanes: the same N values t_i,
// lane i's on both of its channels (the pack holds each constant twice: 2N channels).
// SpreadShape: module_enums.h.
enum class SpreadRole : uint8_t { None = 0, Min, Max };
inline constexpr std::string_view kSpreadShapeSetting = "spreadShape", kSpreadSeedSetting = "spreadSeed",
                                  kSpreadRoleSetting = "spreadRole";
inline constexpr uint32_t kSpreadMaxSeed = 9999;
inline constexpr const char* kSpreadShapeItems = "Even|Random|Scatter";
inline constexpr uint32_t kSpreadLineElement = 4, kSpreadShapeElement = 5;  // the panel element ids
inline constexpr double kScatterRatios[] = {1.5, 2.0, 3.0, 4.0, 5.0, 6.0, 8.0, 10.0, 12.0, 16.0, 20.0};  // Max / Min (and Min = 0)
inline constexpr uint32_t kScatterMaxInt = 8;
inline constexpr double kScatterTolerance = 5e-4;
std::string_view spreadShapeName(SpreadShape s) noexcept;  // "Even" …
// The t_i of `shape` for `lanes` lanes (1 … 16; anything else: empty) and `seed` (Random only), as the float32
// constants the module holds.
std::vector<float> spreadFractions(SpreadShape shape, uint32_t lanes, uint32_t seed);
// Its lane `i` alone (0 for an invalid N or lane): what spreadFractions packs, and what a control's live spread (FD.12,
// lanes.h "Lane spread") places its lanes by, without allocating.
float spreadFraction(SpreadShape shape, uint32_t lanes, uint32_t seed, uint32_t i) noexcept;
constexpr uint32_t spreadNextSeed(uint32_t seed) noexcept { return seed >= kSpreadMaxSeed ? 0u : seed + 1u; }
SpreadRole spreadRole(const Device& d) noexcept;
struct SpreadRoles {
  DeviceId group, min, max;  // the group, the value blocks
  DeviceId lerp;             // the lerp atom (its `out` is the group's output)
  std::vector<DeviceId> inner;  // everything setSpread rebuilds: the constants, the packs, the lerp
};
struct SpreadOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = "Spread"
  uint32_t lanes = kDefaultLaneCount;  // 1 … 16 (anything else: 8)
  bool stereo = false;                 // SL.1: stereo lanes (N = 1 … 8; more: 8)
  SpreadShape shape = SpreadShape::Even;
  uint32_t seed = 1;
  double min = 0.0, max = 1.0;                   // in the curves' units
  std::optional<dsp::Curve> minCurve, maxCurve;  // none: linear 0 … 1
  bool active = true;
};
BlockSet spreadBlocks(IdSource& ids, const SpreadOptions& o = {}, SpreadRoles* roles = nullptr);
// The rebuilt part inside Spread group `group` reading value blocks `min` and `max`: the constants, the packs, the lerp
// and its wire into the group's Out. What spreadBlocks and ops::setSpread place.
BlockSet spreadInside(IdSource& ids, DeviceId group, DeviceId min, DeviceId max, SpreadShape shape, uint32_t lanes, uint32_t seed,
                      SpreadRoles* roles = nullptr, bool stereo = false);
Panel spreadPanel(DeviceId group, DeviceId min, DeviceId max);
// The Spread group `group` (by its settings and role blocks), nullopt: not one.
struct SpreadInfo {
  SpreadRoles roles;
  SpreadShape shape = SpreadShape::Even;
  uint32_t lanes = 0, seed = 0;
  bool stereo = false;  // SL.1: kLaneStereoSetting
};
std::optional<SpreadInfo> spreadInfo(const Project& p, DeviceId group);

// ---- FD.4: the Matrix (docs/plans/FD.md "Design", "FD.4"; SPEC §15 "lanes and the matrix") ---------------------------
// Lanes in, lanes out, ORTHOGONAL at every setting: what leaves has the energy of what entered, so a feedback loop
// through it (a cable back through a gain ≤ 1, as for the Delay Tap) never gains energy. A group on a lane cable of N
// lanes (the group setting kLaneCountSetting; the face's N chip), built of atom and value blocks only:
//   In → Mix 1 [→ Delays 1 → Mix 2 → … → Delays S−1 → Mix S] → Guard → Out      (S = Stages, kMatrixStagesSetting, 1 … 4)
// Each of these is a CHILD GROUP, so the opened Matrix shows that chain and a module can be cabled in between two of
// them. The controls are value blocks of the Matrix group (kMatrixRoleSetting), wired into the stage groups:
//   Mix     0 … 1 (default 1). A "Mix k" group: θ = Mix · 45°, s = sin θ, c = √(max(1 − s², 0)) — c² + s² = 1 by
//           construction, whatever the sine kernel's last bits — then log2 N stages of butterflies on `channel` pairs
//           (i, i + span), span = 1, 2, … N / 2 (matrixButterflies, also for other N: at 4 lanes the last level pairs (1, 4) and
//           (2, 3)):  a' = c·a − s·b,  b' = s·a + c·b  (a rotation: two `mul`, two `muladd`), or the other way round
//           (a' = c·a + s·b, b' = c·b − s·a) where matrixButterflies says (BR.N, BR.T), repacked.
//           Mix 0 is the identity bit for bit (c = 1, s = 0), Mix 1 the Hadamard matrix of order N up to the signs (every
//           entry ±1 / √N). BR.N: the turns are chosen so that EQUAL lanes (a mono signal broadcast, or what Lanes makes of
//           one) are not gathered into one lane — with every butterfly turned the same way, Mix 1 put all of them on the
//           last lane, the Delays after it delayed that one lane only, and Mix 2 → Merge cancelled it exactly (Stages 2
//           silent, Stages 1 hard right, at 4 … 16 lanes). BR.T: and so that a STEREO pair spread by Lanes (L on the even
//           lanes, R on the odd ones) comes back the right way round from a Merge at every stage count, mid and side
//           alike (matrixButterflies: the numbers and the
//           trade-off). Same atoms, same cost. 2·N·log2 N element-wise atoms a sample, fused inline (no kernel call); c and s
//           cost one evaluation per block in which Mix moves (a Control region), or per sample when a cable drives Mix
//           at audio rate — then the matrix is orthogonal sample by sample. While the KNOB moves, the engine ramps c and
//           s linearly over the block (schedule.h "Param ramps"): the pair runs along a chord of the unit circle, so the
//           matrix is a rotation times a gain in [cos(Δθ / 2), 1] — it loses a little for that block and never gains.
//   Smear   0 … kMatrixSmearMaxSeconds (default 8 ms; shown while Stages > 1). A "Delays k" group (k = 1 … S − 1): one
//           `delay_whole` on the lane cable (FD.6; it was `delay_allpass`, 4× the cost) whose time is per lane:
//           matrixStageTime(N, k, lane) · Smear · 2^(k−1) + (matrixStageCell(N, k, lane) + 1) / sr — a `pack` of N
//           constants (literals) times the control, plus the lane's cell number in SAMPLES (constants over the `sr`
//           block: folded). The read takes the nearest whole sample: no interpolation, so it is lossless at every
//           frequency (a linear or cubic read at a fractional time is not), costs one tap, and the float32 rounding of
//           seconds · sr (QUESTIONS Q?-FD.4-b) cannot matter. The cell term makes the rounded times rise by at least
//           one sample from cell to cell: ≥ 1 sample and DISTINCT per lane at every Smear and sample rate (Smear 0:
//           1, 2, … N samples). While Smear moves the times step whole samples (it is not a performance control).
//           THE TIMES (BR.AC, bug 2026-12-10_17-27-49 and the user's answer to Q?-BR.AA-a: PRIME DIVISIONS of
//           Smear): the divisors are 1 and then the primes (kMatrixDivisors: 1, 2, 3, 5, 7, 11, 13 …); an N-lane stage
//           uses the first N of them, so its delays are Smear / 1, Smear / 2, Smear / 3, Smear / 5 … (at 50 ms: 50,
//           25, 16.7, 10, 7.14, 4.55 … ms): the longest is Smear at every lane count and the rest cluster short. Smear is
//           the only scale. In stage k each lane gets ONE of them (a permutation of the lanes, another one per stage: a
//           fixed hash of N and the stage, the same times in every project — the cell order: cell 0 the shortest, cell
//           N − 1 Smear itself, so the times rise with the (cell + 1)-sample term) times 2^(k−1): later stages are
//           longer. (BR.AA had p · Smear / 53; FD.4 the velvet rule: N equal cells of the span, a pseudo-random point
//           in each. Source of the structure: Schlecht & Habets, "Scattering in Feedback Delay Networks", arXiv
//           1912.08888 — orthogonal mixing matrices alternating with per-channel delays stay lossless for any delays.)
//   (every stage group has a name plate as its panel, 84 × 28: opened, the Matrix shows them as closed blocks)
//   Guard   a "Guard" group with its own stepped value block (default on): the Math module's soft clip on every lane,
//           a `mux` on the literal switch (off: nothing is scheduled). Exactly the identity while |x| ≤ 1; beyond, bounded
//           by ±kSoftClipBound. The matrix cannot gain; the guard bounds what a patch adds around it (a loop gain > 1).
// N and Stages are structural: ops::setLaneCount / ops::setMatrixStages (edit_ops.h "FD.4") rebuild what depends on
// them and keep the stage groups, so cables and modules between the stages stay.
// A cable that is not N lanes wide (a mono signal broadcasts) is refused at the Matrix's input (lanes.h bound).
// SL.1 (docs/plans/SL.md "Matrix in stereo mode"; lanes.h "STEREO LANES"): with kLaneStereoSetting the Matrix runs N
// STEREO lanes (N = 1 … 8 on 2N channels): the SAME N × N Mix — matrixMixWeights(N, mix), the butterflies, partners
// and turns of N mono lanes — once on the lanes' left channels and once on their right ones (the butterfly of lanes
// (i, j) is on channels (2i, 2j) and on (2i + 1, 2j + 1)), so left never mixes into right and each ear's matrix is
// orthogonal: what leaves an ear has the energy of what entered it. Delays: lane i's time on both of its channels (the
// constants packed twice). Mask, Guard, Stages, Smear mean what they did; the routing view draws N lanes. Twice the
// atoms of N mono lanes (the cost of 2N channels: 2 · 2·N·log2 N element-wise atoms per Mix).
// Why the mono-lane turns and not plain rotations all turned one way (QUESTIONS Q?-SL.1-a): Lanes gives every stereo
// lane the same pair, so an ear's N channels are EQUAL — the case BR.N is about: plain rotations gather equal lanes
// into the last one at Mix 1, and a second Mix stage then spreads it with signs that sum to zero (Stages 2 → Merge is
// silent). The mono pattern's behaviour for a mono signal — every lane equal — is exactly an ear here.
// The face's "Stereo | Mono" cells (the views' "lanestereo", kLaneStereoElement, on kLaneStereoSetting; Mono lit when
// the setting is absent) run ops::setLaneStereo for the whole lane cable.
// Face (176 × 90 closed): the name, the N chip, the Stereo | Mono cells, the Mix and Smear knobs, the Stages chip (the views' "stagecount"), Guard,
// and (LV.2) the ROUTING chevron under Guard (a fold of look "chevron", kMatrixRouteFoldElement, folded by default: view
// state; Panel::fit): open, the face grows by kMatrixRouteH and shows the views' "matrixroute" element
// (kMatrixRouteElement; slot 0 the Mix control, slot 1 the group's kLaneCountSetting): N inputs → N outputs per Mix stage
// as micro cables weighted by matrixMixWeights at the shown Mix, one bundle per stage with the per-lane delays between.
enum class MatrixRole : uint8_t { None = 0, Mix, Smear, Guard, MixStage, DelayStage, GuardStage };
inline constexpr std::string_view kMatrixRoleSetting = "matrixRole", kMatrixStagesSetting = "matrixStages",
                                  kMatrixStageSetting = "matrixStage";  // a stage group's number (1 …)
inline constexpr uint32_t kMaxMatrixStages = 4;
inline constexpr double kMatrixSmearMaxSeconds = 0.05, kMatrixDefaultSmearSeconds = 0.008;
inline constexpr uint32_t kMatrixStagesElement = 7;  // the Stages chip's panel element id (the N chip: kLaneChipElement)
inline constexpr uint32_t kMatrixRouteFoldElement = 9, kMatrixRouteElement = 10;  // LV.2: the chevron, the view
inline constexpr uint32_t kLaneStereoElement = 11;  // SL.1: the Stereo | Mono cells
inline constexpr const char* kLaneStereoItems = "Stereo|Mono";
inline constexpr float kMatrixFaceH = 90.0f, kMatrixRouteH = 104.0f;  // LV.2: the closed face, what the open view adds
MatrixRole matrixRole(const Device& d) noexcept;
// BR.AC: a Matrix lane's delay is Smear over one of these: 1, then the first 15 primes (an N-lane stage: the first N).
inline constexpr uint32_t kMatrixDivisors[16] = {1, 2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47};
// Lane `lane`'s delay in "Delays `stage`" (1 …) of an N-lane Matrix as a fraction of the stage's span Smear · 2^(k−1):
// 1 / kMatrixDivisors[N − 1 − cell], in (0, 1] (cell N − 1 at 1: the longest is the span; it rises with the cell).
double matrixStageTime(uint32_t lanes, uint32_t stage, uint32_t lane) noexcept;
// The lane's CELL: the index of its prime, 0 … N − 1 (a permutation of the lanes per stage); its (cell + 1) samples
// keep the rounded times ≥ 1 sample and distinct (above).
uint32_t matrixStageCell(uint32_t lanes, uint32_t stage, uint32_t lane) noexcept;
// Room in a stage's delay line for the (cell + 1)-sample terms (16 samples down to 8 kHz).
inline constexpr double kMatrixStageSlackSeconds = 0.002;
// The Mix matrix at `mix` (the butterflies above, in double): out[i] = Σ_j m[i · lanes + j] · in[j]. The tests' reference.
// SL.1: over LANES — with stereo lanes this N × N matrix is each ear's (out L i = Σ_j m[i · N + j] · in L j, R alike).
std::vector<double> matrixMixReference(uint32_t lanes, double mix);
// The same into `out` (row-major, at least lanes² entries; lanes must be laneCountValid): no allocation. LV.2: the
// routing view's weights. RT-safe.
void matrixMixWeights(uint32_t lanes, double mix, std::span<double> out) noexcept;
struct MatrixRoles {
  DeviceId group, mix, smear;            // the Matrix group, its value blocks
  DeviceId guardGroup, guard;            // the Guard group and its switch (a value block inside it)
  std::vector<DeviceId> mixStage;        // "Mix 1" … "Mix S" (groups)
  std::vector<DeviceId> delayStage;      // "Delays 1" … "Delays S−1" (groups)
};
struct MatrixOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = "Matrix"
  uint32_t lanes = kDefaultLaneCount;  // 1 … 16 (anything else: 8)
  bool stereo = false;                 // SL.1: stereo lanes (N = 1 … 8; more: 8)
  uint32_t stages = 1;                 // 1 … kMaxMatrixStages
  double mix = 1.0;                    // 0 … 1
  double smearSeconds = kMatrixDefaultSmearSeconds;
  bool guard = true;
  bool active = true;
};
BlockSet matrixBlocks(IdSource& ids, const MatrixOptions& o = {}, MatrixRoles* roles = nullptr);
// The BUTTERFLIES of an N-lane Mix, in order: a rotation of lanes (a, b) by θ, a' = c·a − s·b, b' = s·a + c·b, or
// turned `back` (BR.N / BR.T: a' = c·a + s·b, b' = c·b − s·a). What matrixMixWeights and matrixMixInside both run.
// N a power of two: log2 N levels on the pairs (i, i + span), span = 1, 2 … N / 2 (at 4 lanes the last level pairs
// (0, 3) and (1, 2)). 8 and 16 lanes: the first level turns back where bit 1 of i is set, the middle levels where its
// top bit (N / 2) is set, the last one (span N / 2) where bit 1 is clear. 4 lanes: only the last level, where bit 0 is
// clear. Never at 2 lanes (one plain rotation: Mix 1 turns a mono pair to one side, as ever).
// BR22.E, any other N: H the largest power of two below it, E = N − H lanes over: the E lanes over each turned with a
// lane of the first H, the H lanes' own pattern above, then the same E pairs turned again, back — a product of rotations
// like the rest (orthogonal; the identity at Mix 0), in which every lane reaches every other one. An odd N counts its middle
// lane (lanes.h laneEar) last, so the others alternate left and right as the pattern expects. The signs of the two outer
// turns (plain, then back) are the pair that keeps a stereo pair spread by Lanes the right way round at every N, with
// both ears sounding for a mid and a side signal after one and after two Mix stages (tests/document/test_matrix.cpp).
struct MatrixButterfly {
  uint8_t a = 0, b = 0;  // the lanes
  bool back = false;
};
struct MatrixButterflies {
  MatrixButterfly list[32];  // (16 lanes: 4 levels of 8; 15: 7 + 12 + 7)
  uint32_t count = 0;
  const MatrixButterfly* begin() const noexcept { return list; }
  const MatrixButterfly* end() const noexcept { return list + count; }
};
MatrixButterflies matrixButterflies(uint32_t lanes) noexcept;  // (empty for an invalid N and for 1)
// What that gives, for a stereo pair through Lanes → Mix → Merge against Lanes → Merge (tests/document/test_matrix.cpp
// "a stereo pair"; from an exhaustive search over the sign patterns at 4 lanes — every pairing of the lanes per level —
// and at 8 lanes — 4096 — and over the per-level index-parity patterns at 16 — 65536):
//   Stages 1          the pair itself, L left and R right, mid and side alike, no crosstalk at any Mix: at Mix 1
//                     × 1 at 4 lanes, × 1 / √2 at 8 (−3 dB), × 1 / 2 at 16 (−6 dB), rising to 1 towards Mix 0.
//   Stages 2 and up   at 8 and 16 lanes an input's energy reaches both ears equally at Mix 1 (never more in the other
//                     ear than in its own at any Mix); at 4 lanes each ear keeps its own input (below).
//   empty lanes       what the next Delays stage gets at Mix 1: a mono signal and a side signal fill every lane
//                     equally at 4 and 16 lanes (a signal on one side only: half of them); at 8 lanes it is the other
//                     way round — mono and side fill 4 of the 8, one side all 8.
// The trade-offs taken. 4 LANES: with the pairs (i, i + 2) no sign pattern keeps a stereo pair (all 16 turn it by
// 45° — L' = (L − R) / √2 — or pass its mid or its side alone after one stage; BR.N's swapped L and R after two). With the last level on (0, 3)
// and (1, 2) a pair spread by Lanes passes a Mix stage UNCHANGED at every Mix (it lies in the matrix's fixed subspace:
// the first Mix of a Matrix does nothing to it, the Delays after it and the later Mix stages do), and a lane reaches
// one ear only: 4 lanes diffuse each ear on its own (Stages 2: L's two delays in the left ear, R's in the right), the
// ears cross from Stages 3. Nothing found with 4 butterflies does both. 8 LANES: kept as BR.N had it. A pattern that
// leaves no lane empty for a mono signal exists (72 of the 4096), but a Hadamard matrix of order 8 can only do that
// with one lane carrying 9 / 16 of the energy and seven 1 / 16 each (now: four lanes a quarter each), it passes
// Stages 1 at −9 dB, leaves 3 lanes empty for a signal on one side and leaks between the ears below Mix 1. So the stock
// 8-lane Reverb's first Delays stage smears a mono input over 4 delays, not 8 (its later stages over all of them).
// 16 LANES: BR.N's pattern passed a mono pair unchanged but dropped its side and swapped the ears after two stages;
// this one passes both at −6 dB. Several hundred of the 65536 parity patterns do the same for a stereo pair; among 27
// of them tried in the stock 16-lane Reverb this one rings least (tests/app/test_reverb.cpp "no ringing mode": the
// strongest bin of the late tail 4.1 / 4.2 / 3.3 dB above its neighbourhood for Room / Hall / Plate; the candidates
// ran from 4.2 to 6.7 dB at their worst preset, the bound is 6, BR.N's had 4.1; BR.AA's prime delays: 4.8 / 5.6 / 2.9 dB at 16
// lanes, 4.6 / 5.3 / 3.6 at 8, with the Room's loop Smear 3 → 2.5 ms — at 3 ms its 16 lanes rang 6.9 dB; BR.AC's prime
// divisions, same presets: 3.9 / 5.4 / 3.5 dB at 16 lanes, 4.9 / 5.1 / 3.2 at 8).
// The pieces matrixBlocks and the ops place. A stage group's device (in `matrix`, its role and number set) …
DevicePtr matrixStageGroup(DeviceId id, DeviceId matrix, MatrixRole role, uint32_t stage);
// … and what is inside it (no group device): "Mix k" reading the Matrix's Mix block `mix`, "Delays `stage`" reading
// its Smear block `smear`, "Guard" (`guardSwitch`: its switch, a value block made with the rest).
// SL.1: `stereo`: for N stereo lanes (the same mix / the same times on a lane's two channels).
BlockSet matrixMixInside(IdSource& ids, DeviceId stageGroup, uint32_t lanes, DeviceId mix, bool stereo = false);
BlockSet matrixDelayInside(IdSource& ids, DeviceId stageGroup, uint32_t lanes, uint32_t stage, DeviceId smear, bool stereo = false);
BlockSet matrixGuardInside(IdSource& ids, DeviceId stageGroup, bool on, DeviceId* guardSwitch = nullptr);
Panel matrixPanel(const MatrixRoles& r);
// The Matrix `group` is (by its settings and role blocks), nullopt: not one. `complete`: every piece of the chain for
// its stage count was found (Mix, Smear, Mix 1 … S, Delays 1 … S−1, Guard and its switch).
struct MatrixInfo {
  MatrixRoles roles;
  uint32_t lanes = 0, stages = 0;
  bool stereo = false;  // SL.1: kLaneStereoSetting
  bool complete = false;
};
std::optional<MatrixInfo> matrixInfo(const Project& p, DeviceId group);

}  // namespace pq::doc
