#pragma once

// Built-in modules (BS.4: one part of them; what a module is, the catalogue: modules.h).

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/document/modules.h"
#include "pq/dsp/curve.h"

namespace pq::doc {

// ---- EQ.3: the band and the EQ (docs/plans/EQ.md "Structure") ------------------------------------------------------
// BAND (module:eq_band): a group In → svf atom → Out whose value blocks carry a `bandRole` setting (found by role, never
// by name, as racks.h's rackRole):
//   Frequency  0 … 20 kHz on one Exp segment of bend ln 2001: the knob travel t is the response display's axis
//              x = log(1 + f / 10 Hz) / log(2001) exactly (f = 10 Hz · (2001^t − 1)) → the svf's cutoff
//   Q          0.1 … 40, octave law → q
//   Gain       ±24 dB (a dB curve with the DbToGain output: the block gives the linear gain the svf's `gain` takes)
//   Stages     1 … 64, stepped → the svf's const input `stages` (a structural value: lower.h "Structural value blocks")
//   Type       0 … 7, stepped, the svf modes in their order (kBandTypeItems) → the const input `mode`
// Bell and Notch run one stage whatever Stages says (the atom's rule). Bypass = the band group switched off.
// DYNAMIC BAND (VS.11, docs/plans/VS.md; the law: pq/dsp/band_dynamics.h). A band with a gain (Bell, Low Shelf, High Shelf) can
// answer to the sound: Gain is then the MOST it does, reached as the level in the band rises over Threshold. A new band has none of
// it; ops::setBandDynamic (edit_modules.h) builds it in when it is first switched on and from then on turns only the block Dynamic:
//   Dynamic    0 | 1, stepped, a structural value: 0 folds all of this away and the band compiles to what it was
//   Threshold  -80 ... 0 dB, a straight line in dB: the peak of a sine in the band (bandHearsPower: the same scale from a print)
//   Ratio      1 ... 100, octave law (the Compressor's): how far the band moves per dB over Threshold, at most Gain
//   Attack, Release  the Compressor's curves (seconds)
//   Listen     a group, In -> Out: what the band hears. Its In has the band's own In as its normal (model.h Wire::normal);
//              in an EQ a cable from the chain's In takes its place, so every band hears what comes INTO the EQ
//   Sidechain  a group, In -> Out: its normal is Listen; a cable from another track (the `cablesource` picker) takes its place
// All of them take cables and automation as Gain, Frequency and Q do (Dynamic none: it is structural). At a Gain of 0 dB the band
// is its input, whatever it hears. Stages: one while it is dynamic (bandStagesCurve). The atom `band_dynamics` gives the
// SHARE of the filter that is applied, 0 ... 1, on its `out`: a tap there (BandInfo::dynamics) is what the displays read. A mono
// input is heard alone, a stereo one by its louder channel, mono lanes each by itself (lanes.h kChannelWholeSetting), stereo
// lanes a lane at a time (kStereoInputSetting).
// EQ (module:eq): value blocks Mode (Stereo | L/R | M/S, stepped: structural), Output (±24 dB) and Edit Chain (the strip's
// A / B tabs; feeds nothing), each with an `eqRole`; two chain groups with a `bandChain` setting (1 = A, 2 = B) holding
// bands in series (In → band → … → Out; an empty chain wires In to Out); the matrix as literal muxes on Mode:
//   Stereo  In → A → Out (B and the matrix folded away: no op of theirs is scheduled)
//   L/R     channel 0 → A, channel 1 → B, pack(A, B)
//   M/S     M = (L + R)/2 → A, S = (L − R)/2 → B, pack(M + S, M − S)
// then a smoothed gain by Output. Its panel: the `response` display (EQ.4; its analyser on the EQ's Out, its input dimmed)
// with the `phase` strip under it, the Mode menu, the Output knob, the chain tabs (L|R or M|S, shown when Mode ≠ Stereo)
// and the BAND STRIP: per band of each chain a column — a plate bound to the band (lit while it is selected on the
// display), its Type as a `bandtype` glyph menu, Hz, Q, a gain slider for the gain types, Stages for the others —, chain
// A's shown in Stereo or when the tabs pick A, chain B's when they pick B. The ops (edit_ops.h "EQ") lay the strip out
// again.
enum class BandRole : uint8_t {
  None = 0, Frequency, Q, Gain, Stages, Type,
  Dynamic, Threshold, Ratio, Attack, Release,  // VS.11: value blocks, there once the band was dynamic
  Listen, Sidechain,                           // VS.11: its two groups (the setting is on the group)
};
enum class EqRole : uint8_t { None = 0, Mode, Output, EditChain };
// VS.46 (paint_eq.h): on the EQ itself: 1: painting made it, so painting may put its bands into another one it made; 0: painting made it
// where the user asked for one more, so it stays by itself.
inline constexpr std::string_view kEqPaintedSetting = "eqPainted";
inline constexpr std::string_view kBandRoleSetting = "bandRole", kEqRoleSetting = "eqRole";
inline constexpr std::string_view kBandChainSetting = "bandChain";  // a chain group: 1 = A, 2 = B
// Band solo (ops::setBandSolo): the soloed band carries kBandSoloSetting = 1, each other band of its chain the active
// state it had (kSoloRestoreSetting 0 / 1) while it is held off.
inline constexpr std::string_view kBandSoloSetting = "bandSolo", kSoloRestoreSetting = "soloRestore";
// VS.5 (edit_eq_brush.h): 1 on a band that the Visualizer's brush made. Only such bands hold its strokes; every other one is the
// user's own, whatever automation it has.
inline constexpr std::string_view kBandStrokesSetting = "bandStrokes";
// VS.16 (edit_eq_brush.h "AS PAINTED"): 1 on such a band for each of its strokes that is as the brush left it, eight hex digits of what the
// stroke is behind the prefix. Nothing that plays reads it and no view shows it (VS.27: an Automation change, as the stroke itself).
inline constexpr std::string_view kStrokeMarkPrefix = "stroke_";
constexpr bool strokeMarkSetting(std::string_view name) noexcept { return name.starts_with(kStrokeMarkPrefix); }
inline constexpr const char* kBandTypeItems = "Low Pass|High Pass|Band Pass|Notch|Bell|Low Shelf|High Shelf|All Pass";
inline constexpr const char* kEqModeItems = "Stereo|L/R|M/S";
inline constexpr const char* kOversampleItems = "1×|2×|4×|8×";  // TX.group-oversample: a group's `oversample` (model.h)
// (VS.49: 128, it was 32. Strokes that overlap in time need bands of their own, and one who paints is not to run out of them. A band costs
// CPU while it does something, next to nothing at 0 dB. Nothing but this bounds how many there are.)
inline constexpr uint32_t kMaxBandsPerChain = 128;
inline constexpr double kBandMaxHz = 20000.0, kBandAxisHz = 10.0;  // the Frequency curve: f = 10 · (2001^t − 1)
// EqMode: module_enums.h.
BandRole bandRole(const Device& d) noexcept;
EqRole eqRole(const Device& d) noexcept;
uint32_t bandChainOf(const Device& d) noexcept;  // 1 / 2, 0: not a chain group
// Whether a svf mode has a gain (Bell, Low Shelf, High Shelf) / honours Stages (not Bell, Notch).
bool bandTypeHasGain(uint32_t type) noexcept;
bool bandTypeHasStages(uint32_t type) noexcept;
// VS.42: where the Frequency knob of a kind without a gain stands for doing nothing (its position): a Low Pass at the top, a High Pass at the
// bottom. The others have no such place.
std::optional<float> bandTypeOpenAt(uint32_t type) noexcept;
bool bandOpen(uint32_t type, double position) noexcept;  // it stands there
dsp::Curve bandFrequencyCurve();
// VS.11: a dynamic band's curves and what it starts with.
inline constexpr double kBandThresholdMinDb = -80.0, kBandThresholdDb = -30.0, kBandRatio = 4.0;
inline constexpr double kBandAttackSeconds = 0.010, kBandReleaseSeconds = 0.100;
inline constexpr std::string_view kBandShareOutput = "out";  // of BandInfo::dynamics: the share applied now (tap this)
dsp::Curve bandThresholdCurve();  // straight in dB: position = 1 + dB / 80
dsp::Curve bandRatioCurve();
dsp::Curve bandAttackCurve();
dsp::Curve bandReleaseCurve();
// A dynamic band has ONE stage: what it does now is a share of the filter mixed with its input, and the phase of a longer row of
// shelves makes such a mix notch at the corner, far beyond Gain (two stages: by 18 dB and more at 24 dB of Gain and a Q of 2; one
// stage dips by 1 dB at most). Its Stages block then has the range 1 … 1, so no knob, cable or typed value takes it further.
inline constexpr std::string_view kBandOneStage =
    "A dynamic band has one stage: while a longer row is only partly on, it would cut a notch beside the band.";
dsp::Curve bandStagesCurve(bool dynamic);  // 1 … 64, or 1 … 1

struct BandInfo {
  DeviceId group;
  DeviceId frequency, q, gain, stages, type;  // the role blocks (invalid: missing)
  // VS.11 (invalid: the band never was dynamic). `dynamics`: the atom block whose `out` is the share applied now.
  DeviceId dynamic, threshold, ratio, attack, release, listen, sidechain, dynamics;
  bool isDynamic = false;  // it answers to the sound: Dynamic is on and its type has a gain
  bool painted = false;    // an EQ brush made it (kBandStrokesSetting)
};
struct EqInfo {
  DeviceId group;
  DeviceId mode, output, editChain;
  DeviceId chain[2];               // A, B
  std::vector<BandInfo> bands[2];  // per chain in series order (In → … → Out; bands off the series after them)
};
// The band group `band` (a group holding a Frequency role block), nullopt: not one.
std::optional<BandInfo> bandInfo(const Project& p, DeviceId band);
// The EQ group `eq` (a group holding chain groups A and B), nullopt: not one.
std::optional<EqInfo> eqInfo(const Project& p, DeviceId eq);
// The EQ (and chain index 0 / 1) a band sits in, nullopt: none.
std::optional<std::pair<EqInfo, uint32_t>> eqOfBand(const Project& p, DeviceId band);
// A value block's value in its curve's units (dB for a gain).
double valueBlockUnits(const Device& valueBlock) noexcept;
// BR17.G: the latency device `d` (a block, a module, any group) REPORTS, in seconds — the largest of its `latency` /
// `lead` atoms (frames at 48 kHz + time: a cabled value block's units, else the atom's param) and its Imager EQ
// engines in Linear mode (dsp::kImagerLatencySeconds), at any depth. The largest, not a sum: a module's lookaheads sit
// on parallel paths (the Limiter's audio and detector). 0: none. What the circuit's cable tag shows (display only; the
// compiler's graph::pathLatency is the truth for plugin-delay compensation).
double reportedLatencySeconds(const Project& p, DeviceId d);
// Every single block of `p` that reports one (> 0; no groups), with reportedLatencySeconds' answer, in the order of the tracks
// and their blocks: one walk of the project for all of them.
struct ReportedLatency {
  const Track* track = nullptr;
  const Device* device = nullptr;
  double seconds = 0.0;
};
std::vector<ReportedLatency> reportedLatencies(const Project& p);

struct EqBandOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the chain group it sits in, or none
  std::string name;  // "" = "Band"
  uint32_t type = 4; // dsp::SvfMode (Bell)
  double freqHz = 1000.0, q = 0.70710678118654752, gainDb = 0.0;
  uint32_t stages = 1;
  bool active = true;
};
BlockSet eqBandBlocks(IdSource& ids, const EqBandOptions& o = {});
// VS.11: what makes band `band` dynamic ("DYNAMIC BAND" above): the blocks and cables to add inside its group (no group device of
// their own), Dynamic on. `filtered`: the output that drove the band's Out until now, the filter's; its cable into Out is the
// caller's to remove (one comes with the set).
BlockSet bandDynamicsBlocks(IdSource& ids, const BandInfo& band, DeviceId filtered, std::string_view port);
// The band's own panel laid out for `band` as it is now: a dynamic band has a row of controls more.
Panel layBandPanel(const Panel& panel, const BandInfo& band);
BlockSet eqBlocks(IdSource& ids, const StockModuleOptions& o = {});
// `panel` with its band strip laid out again for `bands` (A, B): the elements tagged as strip columns replaced, the
// panel's width (and its plate) following the longest chain. Element ids: fresh ones past the panel's.
// VS.45: the strip is a STRIP OF ITEMS (item_strip.h), one item a band, a row per chain: a face shows the band that is selected, and eight
// columns at most once the user opened it (the fold, "Bands", keeps that).
Panel layEqStrip(const Panel& panel, const std::vector<BandInfo> (&bands)[2]);
// EQ.7: an EQ's strip from before VS.45, all its columns side by side and no button that folds them. A song's are laid out again as it is
// read (parseProject): with twenty bands such a face is five times as wide as its display.
bool eqStripCannotFold(const Panel& p) noexcept;
Snapshot eqStripsRefreshed(const Snapshot& s);

// ---- MB.1: the Multiband Split (docs/plans/TD.md "MB.1"; pq/dsp/crossover.h) -----------------------------------------
// module:multiband_split: a stereo input split into 2 … 5 bands (the group setting kMultibandBandsSetting; default 3),
// each band an OUTPUT of its own — a pass-through child group whose main output is the band's jack on the panel and
// whose members are the band's value blocks Gain (±24 dB), Mute and Solo (0 / 1 switches: params, automatable). A band
// IS its child group (a stable id); its name is a label from its position for the count (2 bands: Low, High; 3: Low,
// Mid, High; 4: Low, Low-Mid, High-Mid, High; 5: Low, Low-Mid, Mid, High-Mid, High), renamed when the count changes.
// Inside, atom and value blocks only: channel L / R → the native `crossover` atom (pq/dsp/atoms.h "Stereo": the
// phase-compensated LR tree, `bands` a const setting, `slope` the Slope value block (6 | 12 | 24 dB/oct, a structural
// value: lower.h "Structural value blocks"), f1 … the Crossover value blocks (20 Hz … 20 kHz, octave law; the atom keeps
// them ≥ 1/6 octave apart, clamped per sample) → per band pack(L, R) → `gain` (smoothed) by Gain · (1 − Mute) ·
// (1 − any Solo · (1 − Solo)) → the band's child group. Every band's output also goes into Out (the group's main output
// is their sum: the input through the crossovers' allpasses, shaped by the gains, mutes and solos). Stereo-bound
// (stereoInput): on a cable of stereo lanes it runs once per lane (lane_replicate), every band jack carrying the lanes.
// Roles (kMultibandRoleSetting, by POSITION; never by name): the Slope, the Crossover value blocks (Crossover + c, lowest
// first), the band child groups (Band + b, lowest first) and their Gain / Mute / Solo.
// ops::setMultibandBands changes the count without destroying work (one undo step; orchestrator, QUESTIONS Q?-MB.1-a):
// ADDING a band splits the widest band (in octaves; the outer bands bounded at 20 Hz / 20 kHz) with a new crossover at
// its log-centre — every band keeps its group (cables, Gain / Mute / Solo, automation) and every crossover its value;
// the split band stays the lower half, the new band (a fresh group) is its upper half. REMOVING a band drops the TOP
// band: its group with its cables and the highest crossover go, the band below extends to 20 kHz. The default
// frequency tables (2: 500 Hz; 3: 200 / 2 kHz; 4: 125 / 450 / 3.5 kHz; 5: 100 / 400 / 1.5 k / 5 kHz) are a fresh
// module's only.
inline constexpr std::string_view kMultibandBandsSetting = "multibandBands";
inline constexpr std::string_view kMultibandRoleSetting = "multibandRole";
inline constexpr uint32_t kMultibandMaxBands = 5;
enum class MultibandRole : uint8_t {
  None = 0, Slope = 1,
  Amount = 2, Time = 3, Knee = 4, Detector = 5, Output = 6,  // MC.1: the Multiband Compressor's own, for every band
  Crossover = 10, Band = 20, Gain = 30, Mute = 31, Solo = 32,
  Dynamics = 33,                                             // MC.1: the band's child group "Dynamics", and in it:
  Active = 40, Input = 41, Above = 42, AboveRatio = 43, Below = 44, BelowRatio = 45, Attack = 46, Release = 47
};
// The name index (0 Low, 1 Low-Mid, 2 Mid, 3 High-Mid, 4 High) of band b (0 = lowest) of `bands`, and that name.
uint32_t multibandNameIndex(uint32_t bands, uint32_t b) noexcept;
std::string_view multibandName(uint32_t nameIndex) noexcept;
std::string multibandCrossoverName(uint32_t c);  // "Crossover 1" …
struct MultibandBand {
  DeviceId group, gain, mute, solo;
  // MC.1 (a Multiband Compressor's band; else none): the `gain` atom inside the band's group, its child group "Dynamics", that
  // group's controls, and the block that carries (what the band hears, linear; the dB it is moved by) for the face
  // (`meter`: not found by multibandInfo, which stays cheap: multibandMeters).
  DeviceId vca, dynamics, active, input, above, aboveRatio, below, belowRatio, attack, release, meter;
  bool valid() const noexcept { return group.valid(); }
};
struct MultibandInfo {
  DeviceId group;
  uint32_t bands = 3;
  DeviceId slope;
  std::array<DeviceId, kMultibandMaxBands - 1> crossover{};  // by position (lowest first)
  std::array<MultibandBand, kMultibandMaxBands> band{};       // by position (lowest first)
  // MC.1: the Multiband Compressor's blocks for every band. `dynamics`: the group is one (its bands have a Dynamics group).
  bool dynamics = false;
  DeviceId amount, time, knee, detector, output;
};
std::optional<MultibandInfo> multibandInfo(const Project& p, DeviceId group);
void multibandMeters(const Project& p, MultibandInfo& info);  // MC.1: fills band[].meter (walks the project's cables once)
// The inside for `bands` (without the group device): `keep` (may be null) names the Slope, crossovers and band groups
// that stay, by their NEW position (not rebuilt, only wired; their roles and names are the caller's to update); a
// crossover position without one is made at `hz[c]` (empty: the count's default); `roles` gets every role of the result.
// `dynamics` (MC.1): a Multiband Compressor's inside; `keep` then names its blocks for every band too.
BlockSet multibandInside(IdSource& ids, DeviceId group, uint32_t bands, const MultibandInfo* keep, MultibandInfo& roles,
                         std::span<const double> hz = {}, bool dynamics = false);
Panel multibandPanel(const MultibandInfo& roles);  // (a Multiband Compressor's: multibandCompressorPanel)
BlockSet multibandSplitBlocks(IdSource& ids, const StockModuleOptions& o = {});

// ---- MC.1: the Multiband Compressor (pq/dsp/level_gain.h: the law) ---------------------------------------------------
// module:multiband_compressor: the Multiband Split with a DYNAMICS submodule in every band. It is the same group (the same
// settings, roles, crossover display and band ops), and a band is the same child group with its jack, Gain, Mute and Solo;
// between the band's In and its gain lies a child group of its own, "Dynamics", that the user can open:
//
//   band:      In → Dynamics → `gain` (Gain · (1 − Mute) · heard · Output) → Out
//   Dynamics:  In → L, R → `level_gain` (Input, Above Threshold / Ratio, Below Threshold / Ratio, Attack · Time, Release · Time,
//              Amount, Knee, Detector) → pack → Active? → Out
//
// Above Threshold the level is pushed down (or, with a positive ratio, up), below Below Threshold it is lifted (or, with a
// negative one, pushed down: a gate), both at once: two controls of one atom, because they share the level, the followers' step
// and the gain. The ratio controls hold the SLOPE v (Ableton's own number: −1 … 1, and to ±2 here): v dB of gain per dB past the
// threshold; the ratio a compressing one makes is 1 / (1 − |v|), what the face shows beside it.
//
// Active is a switch: off, the lowering takes the band's In and nothing of its Dynamics is compiled (lower.h "Structural value
// blocks"); so is Detector. A band's Gain, Mute and Solo work with Dynamics off.
//
// With every ratio at 0 (a new module) a band's Dynamics gives its input bit for bit, and the module is the Multiband Split.
//
// The bands: 2 … 5 (ops::setMultibandBands: adding splits the widest band, removing drops the top one). ops::removeMultibandBand
// drops any one of them, the band beside it taking its range: the lowest one is Ableton's Low split switched off, the highest
// its High split.
Panel multibandCompressorPanel(const MultibandInfo& roles);
Panel multibandDynamicsPanel(const MultibandBand& band, uint32_t nameIndex);  // the submodule's own
BlockSet multibandCompressorBlocks(IdSource& ids, const StockModuleOptions& o = {});

// Its factory presets: control names as the panel's blocks have them, a band's as "Low/Input" (the band's name at that count),
// in the control's units (dB, Hz, seconds, 0 … 1, a switch's index). What a preset does not name keeps the module's default.
struct MultibandPresetValue {
  std::string_view control;
  double value;
};
struct MultibandPreset {
  std::string_view name, description;
  uint32_t bands;
  std::span<const MultibandPresetValue> values;
};
std::span<const MultibandPreset> multibandCompressorPresets() noexcept;

}  // namespace pq::doc
