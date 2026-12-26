#pragma once

// The immutable project model (SPEC §2, §3.2, §9.3–9.6; T3.4).
//
// A Snapshot is a `shared_ptr<const Project>`. Every node that can be shared between snapshots is held by
// `shared_ptr<const T>` (tracks, clips, note chunks, automation lanes, tuning slots, the timeline), so an edit copies
// only the path from the changed node to the root and every untouched subtree stays pointer-equal across commits.
// Nodes are never mutated after they are published in a snapshot; commands build new nodes (see commands.h).
//
// View state that is not part of undo (fold, track/lane height, selection, zoom, scroll; Q15) lives in
// ViewState (store.h), not here: a snapshot only holds what undo restores.
//
// Not RT code. The audio thread never reads the document; T3.16/T3.17 lower it to plain-data images.

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "pq/dsp/warp.h"
#include "pq/core/grid.h"
#include "pq/core/id_map.h"
#include "pq/core/result.h"
#include "pq/core/time.h"
#include "pq/document/chunk_list.h"
#include "pq/document/groove.h"
#include "pq/document/ids.h"
#include "pq/dsp/curve.h"
#include "pq/document/note_seq.h"
#include "pq/document/panel.h"
#include "pq/meta/data.h"
#include "pq/tuning/edo.h"
#include "pq/tuning/ji_generate.h"
#include "pq/tuning/mos.h"
#include "pq/tuning/tuning.h"

namespace pq::graph {
struct PatchFile;
}

namespace pq::doc {

// 0xRRGGBB. Clip/track colours come from the theme palette (T3.2) but are stored as plain RGB.
struct Colour {
  uint32_t rgb = 0x808080;
  friend constexpr bool operator==(Colour, Colour) noexcept = default;
};

// ---- Tunings (SPEC §3.2) ---------------------------------------------------------------------------------------

// A Scala scale tuning as data (T2.4, embedded in the project so it is self-contained, T3.5): the .scl scale and,
// if one was imported, the .kbm keyboard mapping. The mapping only decides which degree a MIDI key plays (and is
// kept for export); the pitch of degree 0 is always TuningDef::referenceHz, which an import derives from the
// mapping's reference key and frequency (makeScaleDef), so the reference stays one continuous parameter for every
// tuning kind.
struct ScaleDef {
  tuning::ScalaScale scale;  // description must be valid UTF-8 (convert with descriptionUtf8() on import)
  std::optional<tuning::KeyboardMapping> mapping;
  // TW.2a: what `scale` was made from, to open the JI pane as it was left; nothing plays it. Holds only while
  // generateJi(*recipe) == scale: AddTuning, SetTuningDef and the loader drop one that no longer does, so an edit of the
  // scale need not think of it.
  std::optional<tuning::JiRecipe> recipe;
  friend bool operator==(const ScaleDef&, const ScaleDef&) = default;
};

// A tuning definition as data: the system plus its reference pitch (the Hz of degree 0, equave 0). A JI context
// joins the variant when pq::tuning has one (tuning.h).
struct TuningDef {
  std::variant<tuning::Edo, tuning::MosParams, ScaleDef> system = tuning::Edo::standard12();
  double referenceHz = tuning::kDefaultReferenceHz;

  const tuning::Edo* edo() const noexcept { return std::get_if<tuning::Edo>(&system); }
  const tuning::MosParams* mos() const noexcept { return std::get_if<tuning::MosParams>(&system); }
  const ScaleDef* scale() const noexcept { return std::get_if<ScaleDef>(&system); }
};
bool operator==(const TuningDef& a, const TuningDef& b) noexcept;
// Builds the resolvable tuning (validates the definition: Mos::make / Scale::make, a valid .kbm, a UTF-8 scale
// description, reference > 0). Allocates for MOS and Scale.
Result<tuning::Tuning> buildTuning(const TuningDef& def);
// A Scale definition from an imported .scl (+ optional .kbm). Without a mapping the reference is `referenceHz`;
// with one it is derived from the mapping (tuning::makeScalaTuning), so key → Hz matches Scala. The description
// is converted to UTF-8 (descriptionUtf8). Errors: as buildTuning / makeScalaTuning.
Result<TuningDef> makeScaleDef(tuning::ScalaScale scale, std::optional<tuning::KeyboardMapping> mapping,
                               double referenceHz = tuning::kDefaultReferenceHz);

// A named main tuning (SPEC §3.2). Its automation lanes live on tracks (ParamRef with a Tuning* kind).
struct TuningSlot {
  TuningId id;
  std::string name;
  Colour colour;
  TuningDef def;
};
bool operator==(const TuningSlot& a, const TuningSlot& b) noexcept;
using TuningSlotPtr = std::shared_ptr<const TuningSlot>;

// Which tuning a track or clip uses (TU.3: every tuning is a named project tuning; there are no private ones).
//   Inherit: a clip uses its track's tuning; a track uses its parent group's, and a top-level track the project's
//            default tuning (Project::defaultTuning).
//   Main:    a named project tuning (`main`).
enum class TuningMode : uint8_t { Inherit, Main };
struct TuningAssignment {
  TuningMode mode = TuningMode::Inherit;
  TuningId main;

  static TuningAssignment inherit() { return {}; }
  static TuningAssignment mainTuning(TuningId id) { return {TuningMode::Main, id}; }
};
bool operator==(const TuningAssignment& a, const TuningAssignment& b) noexcept;

// ---- Grooves (GL.5, docs/plans/BR14.md D2 "Grooves work like tunings") ---------------------------------------------
// A SECTION of a groove: `groove` (its bar and beat layers, pq/document/groove.h "Layers") warps song ticks over
// `range` (cycles anchored at range.start) on the notes and audio of every track that uses the groove, and their own
// automation lanes while `warpsAutomation` (GR.15: off unless asked for; lanes are drawn and edited at their written
// ticks either way). Invariants (SetGroove, the loader): layers normalised with at least one
// on (period ≥ 2, ≥ 2 divisions), range.start ≥ 0, range.end − range.start a positive multiple of the section period,
// sections sorted by start and not overlapping.
struct GrooveSection {
  TickRange range;
  GrooveLayers groove;
  bool warpsAutomation = false;
  friend bool operator==(const GrooveSection&, const GrooveSection&) = default;
};
// A named project groove, as a TuningSlot is a named tuning. `enabled` false: it plays straight, but its sections and
// settings are kept (enabling it brings them back). The project's Master groove (Project::masterGroove) is created
// disabled; adding or editing a section switches a groove on (DF.1: ops::addGrooveSection / setGrooveSections).
struct GrooveSlot {
  GrooveId id;
  std::string name;
  Colour colour;
  bool enabled = true;
  std::vector<GrooveSection> sections;
  friend bool operator==(const GrooveSlot&, const GrooveSlot&) = default;
};
using GrooveSlotPtr = std::shared_ptr<const GrooveSlot>;
// A new project's Master: kMasterGrooveId, "Master", disabled, no sections.
GrooveSlot defaultMasterGroove();
// Which groove a track (of any kind) uses:
//   Inherit: its parent group's; a top-level track (and a return, the master) the project's Master groove.
//   Main:    a named project groove (`main`; the Master too).
//   Off:     none: the track plays straight (and so do the tracks inheriting from it).
enum class GrooveMode : uint8_t { Inherit, Main, Off };
struct GrooveAssignment {
  GrooveMode mode = GrooveMode::Inherit;
  GrooveId main;
  static GrooveAssignment inherit() { return {}; }
  static GrooveAssignment mainGroove(GrooveId id) { return {GrooveMode::Main, id}; }
  static GrooveAssignment off() { return {GrooveMode::Off, {}}; }
  friend bool operator==(const GrooveAssignment&, const GrooveAssignment&) = default;
};

// ---- Parameters and automation (SPEC §9.6) -----------------------------------------------------------------------

// Every automatable or engine-visible parameter has a stable identity. T3.17 keys param slots by ParamRef.
enum class ParamKind : uint8_t {
  TrackVolume,      // owner = track, dB in [kMinVolumeDb, kMaxVolumeDb]
  TrackPan,         // owner = track, [−1, 1]
  TrackMute,        // owner = track, 0/1 (Ableton's track activator; Q15: mute is a param, not structural)
  TrackSolo,        // owner = track, 0/1; not automatable
  TrackSend,        // owner = track, target = return track, dB
  TuningReference,  // owner = tuning, Hz
  TuningEquave,     // owner = EDO tuning, equave in cents
  MosGenerator,     // owner = MOS tuning, cents
  MosPeriod,        // owner = MOS tuning, cents
  MosStretch,       // owner = MOS tuning, cents added to the 1200-cent octave
  // T4.1: a param of a device (owner = device id, target = deviceParamHash(name)). Its range, unit and default are
  // the device patch's (DeviceCatalog, devices.h); a rack's macros and selector are its params too (T4.8). T4.18:
  // automatable (its lane carries the name: AutomationLane::paramName).
  DeviceParam,
  // T4.7: the amount of a modulation wire (owner = wire id), in [−1, 1]; a runtime param. T4.18: automatable.
  WireAmount,
  // TMM.3: a param of a NESTED meta-module instance (owner = device id, target = deviceParamHash("<path>.<name>"));
  // a runtime param "dev<id>:<path>.<name>". Not automatable or macro-mappable in MM (docs/plans/MM.md). A chain-level
  // meta device's params are its DeviceParams.
  MetaParam,
  // T6.1: a track's record arm (0/1) and monitor switch (MonitorMode as a number), owner = track. Not automatable; both
  // set the monitor gate "<id>:monitor" of an audio track with an input (lower.h "Signal flow": Audio).
  TrackArm,
  TrackMonitor,
  // GL.7: a groove's controls (owner = groove id, target = the layer: GrooveLayer as a number, Bar 0 / Beat 1). Their
  // lanes live on any track, as tuning lanes do; they are not runtime params: the off-thread warp compile
  // (region_groove.h) samples them at every cycle start of the groove's sections.
  GrooveHardness,  // [−1, 1] (pq/document/groove.h "hardness")
  GrooveSwing,     // [−1, 1], the stored s (the controls show 200 · s %)
  GrooveMode,      // the MOS mode (GrooveMos::rotation), rounded, taken mod the mode count
};

struct ParamRef {
  ParamKind kind = ParamKind::TrackVolume;
  uint32_t owner = 0;   // raw TrackId / TuningId
  uint32_t target = 0;  // raw TrackId of the return for TrackSend, else 0
  friend constexpr auto operator<=>(const ParamRef&, const ParamRef&) noexcept = default;

  static ParamRef track(ParamKind k, TrackId t, TrackId target = {}) { return {k, t.value, target.value}; }
  static ParamRef tuning(ParamKind k, TuningId t) { return {k, t.value, 0}; }
  // GL.7: a groove control of one layer (GrooveHardness / GrooveSwing / GrooveMode).
  static ParamRef groove(ParamKind k, GrooveId g, GrooveLayer layer) { return {k, g.value, static_cast<uint32_t>(layer)}; }
  static ParamRef device(DeviceId d, std::string_view param);  // {DeviceParam, d, deviceParamHash(param)}
  static ParamRef wireAmount(WireId w) { return {ParamKind::WireAmount, w.value, 0}; }
  // TMM.3: {MetaParam, d, deviceParamHash(path + "." + param)}.
  static ParamRef metaParam(DeviceId d, std::string_view path, std::string_view param);
};
// FNV-1a 32 of a device param's name: the ParamRef target of a device param (QUESTIONS Q129, item 2).
uint32_t deviceParamHash(std::string_view name) noexcept;
bool isTrackParam(ParamKind k) noexcept;
// A tuning's param (owner = tuning id): TuningReference … MosStretch.
bool isTuningParamKind(ParamKind k) noexcept;
// GL.7: a groove's control (owner = groove id, target = layer): GrooveHardness, GrooveSwing, GrooveMode.
bool isGrooveParamKind(ParamKind k) noexcept;
// Whether a param of kind `k` can have an automation lane (every kind but solo; T4.18: device params, wire amounts and
// chain volumes / pans too). The ParamRef form is exact: of a chain's values only kChainVolume / kChainPan.
bool isAutomatable(ParamKind k) noexcept;
bool isAutomatable(const ParamRef& r) noexcept;
// T4.18: a device, chain or wire param (its lane lives on the track holding that device: laneHome, model.h).
bool isDeviceParamKind(ParamKind k) noexcept;
struct ParamRange {
  double min = 0.0;
  double max = 1.0;
};
ParamRange paramRange(ParamKind k) noexcept;
// A device param's range is its patch's (the document does not know it: any finite value).
ParamRange paramRange(const ParamRef& r) noexcept;

// Volume/send floor: the fader bottom, treated as −∞ (silence) by the lowering. A finite floor keeps every stored
// value finite (JSON, T3.5) and matches Ableton's fader (−∞ below −70 dB).
inline constexpr float kMinVolumeDb = -70.0f;
inline constexpr float kMaxVolumeDb = 6.0f;

struct Breakpoint {
  Ticks tick = 0;
  float value = 0.0f;  // in the parameter's own unit (ParamRange)
  float curve = 0.0f;  // [−1, 1] curvature of the segment to the next point; 0 = linear (pq/core/automation_curve.h)
  BreakpointId id;
  friend bool operator==(const Breakpoint&, const Breakpoint&) noexcept = default;
};

struct AutomationLane {
  LaneId id;
  ParamRef param;
  std::vector<Breakpoint> points;  // sorted by (tick, id)
  // T4.18: a DeviceParam lane's param name (deviceParamHash(paramName) == param.target), else "". The project file
  // stores it, and the link's param key ("dev<id>:<name>") is built from it.
  std::string paramName;
};
bool operator==(const AutomationLane& a, const AutomationLane& b) noexcept;
using LanePtr = std::shared_ptr<const AutomationLane>;

// ---- Clips (SPEC §9.4) -----------------------------------------------------------------------------------------

// Loop brace in clip-content ticks (Ableton semantics: playback starts at contentStart and wraps end → start).
struct ClipLoop {
  bool enabled = false;
  Ticks start = 0;
  Ticks end = kTicksPerWhole;  // one bar of 4/4
  friend constexpr bool operator==(const ClipLoop&, const ClipLoop&) noexcept = default;
};

// A note clip. `start`/`length` place it on the arrangement timeline; notes are in content ticks, and content tick
// `contentStart` plays at arrangement tick `start` (Ableton's start marker), so resizing the clip's left edge while
// keeping notes at their absolute time changes start, length and contentStart together.
// ---- Virtual fundamental (T3.6-fix1; SPEC §4.3, QUESTIONS Q40, Q106) -----------------------------------
// The reference-anchored Ratio notes of a clip share a virtual fundamental F, DERIVED on read from what is entered
// (virtualFundamental below): F = 1/D with D = lcm over those notes of each note's effective denominator — its own
// reduced denominator, or, while the note still has the pitch an Up/Down step (or a vertical drag) gave it, the
// denominator of the fundamental it was stepped on (a HarmonicStep). Ratios stay stored reduced and exact: 5/4 Up is
// stored 3/2 with the step {note, 4, 3/2}, so the next Up still lands on 7/4. Adding 4/3 gives lcm(4, 3) = 12;
// deleting it gives 4 again; undo / redo restore both, because the steps live in the clip snapshot.
//
// A declared harmonic ("this note is the N-th harmonic") is a JI GROUP (below): its own fundamental, per group.
inline constexpr int64_t kMaxFundamentalDenominator = int64_t{1} << 20;  // finer: no fundamental (own denominators)
// lcm(a, b) for a, b ≥ 1, or −1 when it exceeds `cap` (computed without overflow: std::lcm is undefined when the
// result does not fit; T2.6-fix4, M3 review L8). RT-safe.
int64_t lcmCapped(int64_t a, int64_t b, int64_t cap) noexcept;

struct HarmonicStep {
  NoteId note;
  int64_t denominator = 1;   // the fundamental 1/denominator the step used (≤ kMaxFundamentalDenominator)
  tuning::Rational ratio;    // the reference-anchored ratio it produced; the step applies while the note has it
  friend bool operator==(const HarmonicStep&, const HarmonicStep&) noexcept = default;
};

inline constexpr uint32_t kMaxHarmonicIndex = 4096;  // a group's declared index, 1 … this

struct ClipFundamental {
  std::vector<HarmonicStep> steps;        // sorted by note id, unique; only steps finer than the ratio's own denominator
  bool empty() const noexcept { return steps.empty(); }
  friend bool operator==(const ClipFundamental&, const ClipFundamental&) noexcept = default;
};

// ---- JI groups, warps and note curves (T7.13; SPEC §15; docs/plans/M7.md "Rework: notes-first JI" R1–R4) ----------
// The note is the only primitive. A JI GROUP is a declaration about ordinary notes of a clip: an ANCHOR note (any
// identity: Degree / Cents / Ratio; it keeps its identity and its pitch — it is frozen), the harmonic `index` it is
// declared to be, and its MEMBERS — the clip's Ratio notes anchored to the anchor note (AnchorKind::Note). Nothing is
// stored per member: membership is the note's own identity. A note is the anchor of at most one group; a member's
// group is its anchor's.
//
// The group's fundamental is derived (groupHarmonics): F = anchor pitch / (index · m), m the smallest integer that
// makes every member a whole harmonic (member ratio n/d to the anchor → harmonic index · m · n / d). Anchor declared
// 5 + a member 3/2 above it: m = 2, the anchor reads 10 and the member 15; delete the member and it reads 5 again.
// A member too fine for any numbering (index · m > kMaxFundamentalDenominator) is left unnumbered.
//
// WARPS (R4): "play a tempered chord, then warp it into JI" and back. A member may remember what it was WRITTEN as
// before it was tuned (NoteClip::written: Degree, Cents or a reference-anchored Ratio). A group's warps are points in
// GROUP TICKS — ticks from the ANCHOR's start (T7.16a, M7 review M7: so deleting, splitting off or resizing any other
// note never moves them; they move with the anchor, and a builder that changes the anchor shifts them by the same
// amount); they may be negative (a member that starts before the anchor) — sorted, alternating in direction and not
// overlapping:
//   toJi    before `at` such a member sounds at its written pitch; it glides over [at, at + glide] (shape) and sounds
//           at its JI pitch (anchor × ratio) from at + glide on;
//   !toJi   the reverse: JI before `at`, written from at + glide on.
// No warps: JI throughout. Members without a written identity and the anchor do not move. A note that spans a warp
// glides mid-note; a note that starts after it starts on the target pitch (pitch_resolve.h resolves a note's Hz at its
// start with the warp state there; note_bend.h is the ONE evaluation of the curve from there on).
//
// TUNED (T7.16a, M7 review M1 / M3): Tune to JI is a state the group keeps. `tuned` false ("Back to Tuning"): every
// note of the group that has a written identity — the members, and an anchor that has one (it was a tuned member made
// the anchor by "Is Harmonic") — sounds as written throughout; the reading (the members' ratios) and the warps stay
// stored and come back with `tuned` true. effectiveJiWarps is what the evaluation reads.
inline constexpr uint32_t kMaxJiWarps = 1024;  // per group
inline constexpr uint32_t kMaxCurvePoints = 1u << 16;  // per note curve
inline constexpr float kMaxCurveCents = 1200.0f * 16;  // |value| of a note-curve point

// How a glide (a warp, a bend) moves from pitch a to pitch b: cents = a + (b − a)·s(u), u ∈ [0, 1].
//   LogLinear  s(u) = u (a straight line in cents = exponential in Hz)
//   SCurve     s(u) = 3u² − 2u³
//   Bezier     the CSS cubic-bezier(x1, y1, x2, y2): x1, x2 ∈ [0, 1], y1, y2 ∈ [−1, 2] (overshoot allowed)
// The handles are kept (and compared) for every kind, so switching kinds and back loses nothing.
struct GlideShape {
  enum Kind : uint8_t { LogLinear, SCurve, Bezier };
  Kind kind = SCurve;
  float x1 = 0.42f, y1 = 0.0f, x2 = 0.58f, y2 = 1.0f;
  friend bool operator==(const GlideShape&, const GlideShape&) noexcept = default;
};
// s(u) of a glide shape, u clamped to [0, 1]; s(0) = 0, s(1) = 1. RT-safe.
double glideShapeValue(const GlideShape& shape, double u) noexcept;
// bug-bend-shape: where a glide TURNS — the u at which s(u) = 1/2, its inflection for the S shapes (1/2 for LogLinear
// and SCurve; a Bezier by bisection, to 1e-9) — and the S-shaped glide that turns at `u` (clamped to
// [kMinGlideTurn, 1 − kMinGlideTurn]): a Bezier with y1 = 0, y2 = 1 (it leaves and arrives flat; monotonic, no
// overshoot) whose handles x1 + x2 = (u − 1/8) / (3/8) put y = 1/2 at x = u, moving linearly from the default
// (0.42, 0.58) at u = 1/2 towards (0, 0) / (1, 1). glideShapeTurn(glideShapeTurningAt(u)) = u. RT-safe.
inline constexpr double kMinGlideTurn = 0.15;
double glideShapeTurn(const GlideShape& shape) noexcept;
GlideShape glideShapeTurningAt(double u) noexcept;

struct JiWarp {
  Ticks at = 0;     // group ticks (from the anchor's start), −kMaxTicks … kMaxTicks: where the glide starts
  Ticks glide = 0;  // ≥ 0; 0 = a jump at `at`. The glide ends at at + glide, at or before the next warp's `at`
  GlideShape shape;
  bool toJi = true;  // true: written → JI; false: JI → written
  friend bool operator==(const JiWarp&, const JiWarp&) noexcept = default;
};
struct JiGroup {
  JiGroupId id;
  NoteId anchor;       // a note of the clip (any identity); the anchor of this group only
  uint32_t index = 1;  // the harmonic the anchor is declared to be, 1 … kMaxHarmonicIndex
  std::vector<JiWarp> warps;  // ≤ kMaxJiWarps; `at` strictly ascending, toJi alternating, glides not overlapping
  bool tuned = true;          // false: Back to Tuning (see TUNED above); the warps are kept but not applied
  friend bool operator==(const JiGroup&, const JiGroup&) noexcept = default;
};
// The warps the evaluation applies: the group's own, or — not tuned — one jump to the written state at group tick
// −kMaxTicks (written throughout). RT-safe.
std::span<const JiWarp> effectiveJiWarps(const JiGroup& g) noexcept;
// What a tuned member was written as (Degree, Cents or a reference-anchored Ratio), so "Back to Tuning" restores it
// exactly and a warp knows the tempered pitch. Only records of notes that are members — or anchors — of a group mean
// anything; the builders drop the others.
struct NoteWritten {
  NoteId note;
  tuning::PitchId written;
  friend bool operator==(const NoteWritten&, const NoteWritten&) noexcept = default;
};
// A bend between two notes of a clip (T7.11a; QUESTIONS Q289 option b: DERIVED, not baked). The note glides for
// `length` ticks in from (NoteCurves::bendIn, over its first `length` ticks) or out to (bendOut, over its last
// `length` ticks) the pitch of note `other`. Only the neighbour's NAME is stored: the glide's far end is computed from
// the two notes' CURRENT resolved pitches wherever the curve is read (pq/document/note_bend.h effectiveNoteCurve: the
// roll, pitch_resolve, the playback lowering), so it follows either note when one is moved, retuned or the tuning
// changes. A bend whose `other` is not a note of the clip does nothing; the commands that remove or move notes away
// drop such bends in the same edit (RemoveNotes, a clip split), and copies re-point them (clone / duplicate / paste).
struct NoteBend {
  Ticks length = 0;  // 1 … kMaxTicks while set (the effective glide is clamped to the note's length)
  GlideShape shape;  // cents = from + (to − from) · glideShapeValue(shape, u)
  NoteId other;      // a note of the same clip, never the note itself; invalid: no bend
  bool set() const noexcept { return other.valid(); }
  friend bool operator==(const NoteBend&, const NoteBend&) noexcept = default;
};
// A note's vibrato (T7.14; plan M7 V1–V3): a PROPERTY of the note, not baked breakpoints. A sine of `depthCents`
// (peak, each way) added to the note's pitch from `onset` (note ticks; phase 0 there, rising first — falling first when
// the depth is negative: the inverted vibrato) to its end, with
// an amplitude envelope of four corners: 0 at `onset`, the full depth from onset + fadeIn, the full depth until
// stop − fadeOut, 0 at stop — stop = `end`, or the note's end when `end` is 0 (so a resize keeps "to the end") or lies
// beyond it. The two inner corners may meet (a swell); where the fades overlap the smaller of the two wins.
// `rate`: cycles per second (Hz: the period in ticks is taken from the tempo where the note starts and kept for the
// note) or cycles per quarter note (Beats). Evaluated by note_bend.h (effectiveNoteCurve) wherever the curve is read.
inline constexpr float kMaxVibratoCents = 1200.0f;
inline constexpr float kMinVibratoHz = 0.1f, kMaxVibratoHz = 30.0f;        // RateUnit::Hz
inline constexpr float kMinVibratoBeats = 1.0f / 64, kMaxVibratoBeats = 64.0f;  // RateUnit::Beats (cycles per quarter)
struct NoteVibrato {
  enum class RateUnit : uint8_t { Hz, Beats };
  float depthCents = 0.0f;  // 0: no vibrato (then every other field is its default); else 0 < |depth| ≤ kMaxVibratoCents
  float rate = 0.0f;
  RateUnit unit = RateUnit::Hz;
  Ticks onset = 0;    // note ticks ≥ 0
  Ticks fadeIn = 0;   // ≥ 0
  Ticks end = 0;      // note ticks; 0: the note's end; else > onset
  Ticks fadeOut = 0;  // ≥ 0
  bool set() const noexcept { return depthCents != 0.0f; }
  friend bool operator==(const NoteVibrato&, const NoteVibrato&) noexcept = default;
};
// A note's own curves (SPEC §3.1). pitch: the FREE curve (drawn curves) — a cents offset added to the note's
// pitch, ticks from the note's start, sorted by tick, ids unused (invalid); before the first / after the last point
// the curve holds their value. bendIn / bendOut: the derived glides from / to another note (NoteBend), added to it.
// vibrato: see NoteVibrato. pressure / timbre (VP.10b): the note's voice.pressure / voice.timbre (0 … 1), ticks from
// the note's start, sorted, ids unused; held outside their points like pitch; empty: pressure 0 / timbre 0.5 (MPE's
// defaults) throughout. Recorded from MPE / poly-aftertouch input and kept by Capture MIDI; no editor draws them yet.
// A note has an entry only while it has a curve, a bend or a vibrato (an empty record is no entry).
struct NoteCurves {
  NoteId note;
  std::vector<Breakpoint> pitch;
  NoteBend bendIn;   // over [0, min(length, the note's length)]: starts on `other`'s pitch, arrives on the note's own
  NoteBend bendOut;  // over the last min(length, the note's length) ticks: leaves the note's own pitch for `other`'s
  NoteVibrato vibrato;
  std::vector<Breakpoint> pressure, timbre;  // VP.10b
  bool empty() const noexcept {
    return pitch.empty() && !bendIn.set() && !bendOut.set() && !vibrato.set() && pressure.empty() && timbre.empty();
  }
  friend bool operator==(const NoteCurves&, const NoteCurves&) noexcept = default;
};
// ---- MIDI clip mode (VP.1; docs/plans/VP.md D1) ---------------------------------------------------------------------
// A note clip is in one of two modes:
//   Hz    today's tuning roll: notes are Degree / Ratio / Cents identities (never Key);
//   Midi  a 128-key roll for MIDI / MPE instruments: every note is a Key identity (tuning::PitchKind::Key: a MIDI key
//         0 … 127 plus a detune in cents). A key's pitch is what the same key played live gives: the track's NoteInput
//         through its InputPitchMap (input_map.h) in the clip's effective tuning — Keys input: it follows the tuning
//         (signals, MOS morphs) like a Degree; Hz input: frozen Hz — times 2^(offsetCents / 1200).
// The invariant (checks: the note commands, AddClip, the loader): a Midi clip holds only Key notes, an Hz clip none.
// ops::convertClipMode switches a clip between them (one undo step): Hz → Midi puts every note on the key whose
// mapped Hz is nearest in cents, with the residual as its offset, and keeps what it was in `converted`; Midi → Hz gives
// a note that still has exactly that key and offset its original identity back (lossless: Ratio anchors included),
// any other note the map's identity for its key (pq/document/clip_mode.h). Groups, written identities and curves are
// kept untouched in both directions (the JI ones evaluate again once the clip is Hz).
enum class NoteClipMode : uint8_t { Hz, Midi };
struct NoteConverted {
  NoteId note;
  tuning::PitchId original;  // its identity before Hz → Midi (never Key)
  tuning::PitchId asKey;     // the Key identity the conversion gave it (Key)
  friend bool operator==(const NoteConverted&, const NoteConverted&) noexcept = default;
};

using JiGroupList = std::vector<JiGroup>;          // sorted by id, unique
using NoteWrittenList = std::vector<NoteWritten>;  // sorted by note id, unique
using NoteCurveList = std::vector<NoteCurves>;  // sorted by note id, unique
using NoteConvertedList = std::vector<NoteConverted>;  // sorted by note id, unique

struct NoteClip {
  ClipId id;
  std::string name;
  Colour colour;
  Ticks start = 0;
  Ticks length = kTicksPerWhole;
  Ticks contentStart = 0;
  ClipLoop loop;
  TimeSignature signature;  // display only (SPEC §9.4)
  TuningAssignment tuning;  // Inherit = the track's tuning
  bool active = true;       // deactivated clips are kept but not played
  NoteClipMode mode = NoteClipMode::Hz;  // VP.1 (see "MIDI clip mode")
  ClipFundamental fundamental;  // T3.6-fix1: what the virtual fundamental is derived from (see above)
  NoteSeq notes;
  // Null = none (never an empty list). Shared between snapshots; a note edit does not copy them.
  std::shared_ptr<const JiGroupList> groups;       // T7.13: a group whose anchor is not in `notes` is ignored
  std::shared_ptr<const NoteWrittenList> written;  // (RemoveNotes drops it), and so is a record of a missing note
  std::shared_ptr<const NoteCurveList> curves;  // a curve whose note is not in `notes` is ignored (RemoveNotes drops it)
                                                // and so is a bend whose `other` is not (NoteBend)
  // VP.1: a Midi clip's record of what its notes were before Hz → Midi (null: none; an Hz clip has none). A record
  // whose note is gone (RemoveNotes drops it) or whose pitch is no longer `asKey` is ignored.
  std::shared_ptr<const NoteConvertedList> converted;
};
bool operator==(const NoteClip& a, const NoteClip& b) noexcept;
using ClipPtr = std::shared_ptr<const NoteClip>;
// A copy of every field except the notes, which are replaced (avoids copying the old chunk directory). The groups,
// written identities and curves are kept (shared).
NoteClip withNotes(const NoteClip& c, NoteSeq notes);

// Lookups (binary searches; empty / nullptr when the clip has none).
std::span<const JiGroup> jiGroupsOf(const NoteClip& c) noexcept;
std::span<const NoteWritten> notesWrittenOf(const NoteClip& c) noexcept;
std::span<const NoteCurves> noteCurvesOf(const NoteClip& c) noexcept;
const JiGroup* findJiGroup(const NoteClip& c, JiGroupId id) noexcept;
const JiGroup* findJiGroupByAnchor(const NoteClip& c, NoteId anchor) noexcept;  // O(groups)
const NoteWritten* findNoteWritten(const NoteClip& c, NoteId note) noexcept;
const NoteCurves* findNoteCurves(const NoteClip& c, NoteId note) noexcept;
std::span<const NoteConverted> notesConvertedOf(const NoteClip& c) noexcept;  // VP.1
const NoteConverted* findNoteConverted(const NoteClip& c, NoteId note) noexcept;
// VP.1: the identity kinds a clip of mode `m` holds (Midi: Key only; Hz: anything but Key).
constexpr bool pitchFitsMode(const tuning::PitchId& p, NoteClipMode m) noexcept {
  return (p.kind() == tuning::PitchKind::Key) == (m == NoteClipMode::Midi);
}
// The note a pitch is anchored to (a Ratio with AnchorKind::Note); invalid for every other identity.
NoteId noteAnchorOf(const tuning::PitchId& p) noexcept;
// The group a note belongs to: the one it anchors, else the one whose anchor it is anchored to; nullptr: none.
const JiGroup* jiGroupOfNote(const NoteClip& c, const Note& n) noexcept;
// What a written identity may be: Degree, Cents or a reference-anchored Ratio.
bool plainPitch(const tuning::PitchId& p) noexcept;
// The rules of a clip's groups, written identities and curves as lists (sorted, unique, every group / warp / record
// valid, every group's anchor a note of the clip and the anchor of that group only, every written note a note of the
// clip): what AddClip and the loader check.
Status validateClipJi(const NoteClip& c);

// A group's harmonic numbering (see "JI groups"). nullopt: the anchor is not a note of the clip.
struct GroupMember {
  NoteId note;
  tuning::Rational ratio{1};  // to the anchor
  int64_t harmonic = 0;       // its number; 0: too fine to number
  friend bool operator==(const GroupMember&, const GroupMember&) noexcept = default;
};
struct GroupHarmonics {
  int64_t anchor = 1;                   // the anchor's number: index · m
  tuning::Rational fundamental{1};      // F as a ratio to the anchor's pitch: 1 / (index · m)
  std::vector<GroupMember> members;     // in the clip's note order (the anchor is not one)
  std::vector<int64_t> proportion;      // the distinct numbers of the anchor and the numbered members, ascending
  friend bool operator==(const GroupHarmonics&, const GroupHarmonics&) noexcept = default;
};
// O(notes) for one group.
std::optional<GroupHarmonics> groupHarmonics(const NoteClip& clip, const JiGroup& group);
// Only F (ratio to the anchor's pitch) and the anchor's number, without the member list. O(notes), no allocation.
struct GroupFundamental {
  int64_t anchor = 1;
  tuning::Rational fundamental{1};
};
std::optional<GroupFundamental> groupFundamental(const NoteClip& clip, const JiGroup& group) noexcept;
// A group's span in content ticks: [earliest start, latest end) over its anchor and members; `origin` is the anchor's
// start, where its warps count from. nullopt: the anchor is not a note of the clip. O(notes).
struct GroupSpan {
  Ticks start = 0, end = 0;
  Ticks origin = 0;
};
std::optional<GroupSpan> groupSpan(const NoteClip& clip, const JiGroup& group) noexcept;
// How far a member with a written identity is from its JI pitch at group tick `tick`: 0 = JI, 1 = written, between
// them inside a glide (see JiWarp). No warps: 0. At the tick of a jump (glide 0): the state from that tick on, or with
// `before` the state it arrives with. Exactly 0 / 1 outside the glides. O(log warps). RT-safe.
double jiWarpWritten(std::span<const JiWarp> warps, double tick, bool before = false) noexcept;

// The clip's derived fundamental relative to the reference (see "Virtual fundamental"): 1/D. nullopt: nothing to
// derive from (no reference-anchored Ratio note, or D > kMaxFundamentalDenominator). `ownDenominators`: the lcm of the
// reference-anchored Ratio notes' own denominators if the caller has it cached (0 none, −1 too large), or
// kComputeOwnDenominators to scan the clip. O(1) without steps (given the lcm); else one pass over the notes.
inline constexpr int64_t kComputeOwnDenominators = -2;
std::optional<tuning::Rational> virtualFundamental(const NoteClip& clip,
                                                   int64_t ownDenominators = kComputeOwnDenominators);

// ---- Samples and audio clips (T5.3, T5.8; SPEC §9.4, §12; docs/plans/M5.md) -------------------------------------

// One entry of the project's sample table: a file many audio clips may play. The document never decodes it: `path` is
// what the project file stores (UTF-8, '/' separators: project-relative "samples/…" — anything not absolute is
// relative to the project directory — or absolute), the rest is what a probe of the file said when it entered the
// project (samples.h SampleProbe: media's probe in the app, the test WAV reader in tests). Which entries are missing on
// this machine is not document state (samples.h resolveSamples; the app keeps it).
struct SampleRef {
  SampleId id;
  std::string path;
  uint64_t contentHash = 0;  // samples.h sampleContentHash (0 = unknown: resolution then trusts name + size)
  uint64_t size = 0;         // bytes
  int64_t frames = 1;        // >= 1
  double rate = 48000.0;     // Hz, > 0
  uint32_t channels = 1;     // >= 1
  std::string displayName;   // the file name without its extension, unless renamed
  friend bool operator==(const SampleRef&, const SampleRef&) = default;
};
using SampleList = std::vector<SampleRef>;  // sorted by id

// How an audio clip's source follows the arrangement (M5: Off and Re-Pitch; M6 adds Beats / Tones / Texture / Complex).
//   Off      the clip keeps its duration in SECONDS (user answer 2026-10-30, plan Q1): its arrangement length follows
//            the tempo map from `start` (a tempo edit moves its end; AudioClip::length is derived, see below). The source
//            plays at its own rate, sped up by the transpose: the source frame at song time tau (seconds) is
//            contentStartFrame + (tau - tau(start)) * rate * k, k = the transpose and detune ratio (audioRateRatio). The
//            transpose changes how fast the source is read, never the clip's duration.
//   RePitch  the clip follows the tempo like a note clip: `length`, `contentStart` and `loop` are in ticks of CONTENT,
//            content tick 0 = source frame 0, one content quarter = 60 / sourceBpm seconds of source (the frame of
//            content tick c is c * rate * 60 / (sourceBpm * kPpq)); playback speed (and pitch) follows tempo / sourceBpm.
//            Transpose and detune do not apply (as in Live, which greys them out in Re-Pitch).
//   Beats, Tones, Texture, Complex, ComplexPro (T6.1; their engines are T6.3 / T6.5): WARPED like RePitch — `length`,
//            `contentStart` and `loop` in content ticks, the same source law content tick → source frame (audio_clip.h
//            warpFrameAt: the markers, else one segment at sourceBpm) — but the source is TIME-STRETCHED: its pitch does
//            not follow the tempo, and the transpose and detune apply (as in Live). WarpParams tune them.
// Every warped mode may carry warp markers (AudioClip::markers).
// SM.15: the enum is dsp::AudioWarp (pq/dsp/warp.h: the one the engine's clips and the Sampler use too).
using AudioWarp = dsp::AudioWarp;  // Off, RePitch, Beats, Tones, Texture, Complex, ComplexPro
inline constexpr AudioWarp kLastAudioWarp = dsp::kLastAudioWarp;
// Every mode but Off: the clip's time is content ticks (it follows the tempo).
inline constexpr bool isWarped(AudioWarp w) noexcept { return w != AudioWarp::Off; }
// Whether the transpose and detune play in this mode (Off and the time-stretch modes; never RePitch).
inline constexpr bool warpTransposes(AudioWarp w) noexcept { return w != AudioWarp::RePitch; }
// T6.1: a warp marker pins content tick `content` to source frame `sourceFrame` (fractional). A clip's markers are
// strictly increasing in both; between two markers the source is read linearly, before the first and after the last
// at the slope of the nearest segment (a lone marker: at sourceBpm through it). None: one implied segment through
// (frame 0, tick 0) at sourceBpm (M5's law).
struct WarpMarker {
  double sourceFrame = 0.0;
  Ticks content = 0;
  friend constexpr bool operator==(const WarpMarker&, const WarpMarker&) noexcept = default;
};
inline constexpr size_t kMaxWarpMarkers = 4096;
// T6.1: Beats' loop of a slice shorter than its gap (Live's "Transient Loop Mode"). SM.15: dsp::WarpSliceLoop.
using BeatsLoop = dsp::WarpSliceLoop;  // Off, Forward, BackForward
// T6.1: the settings of the time-stretch modes (each reads only its own; all are kept, so a mode switch loses none).
struct WarpParams {
  Ticks beatsGranulation = kPpq / 4;  // Beats' "Preserve": slices on this grid (0: at transients); [0, kTicksPerWhole]
  BeatsLoop beatsLoop = BeatsLoop::Forward;
  float beatsEnvelope = 100.0f;       // Beats: the fade of each slice, [0, 100]
  float grainSizeMs = 30.0f;          // Tones / Texture: [kMinGrainMs, kMaxGrainMs]
  float flux = 0.0f;                  // Texture: grain randomness, [0, 100]
  float formants = 100.0f;            // Complex Pro: formant preservation in %, [0, 100]
  float envelope = 128.0f;            // Complex Pro: spectral envelope order, [kMinWarpEnvelope, kMaxWarpEnvelope]
  friend constexpr bool operator==(const WarpParams&, const WarpParams&) noexcept = default;
};
inline constexpr float kMinGrainMs = 1.0f;
inline constexpr float kMaxGrainMs = 500.0f;
inline constexpr float kMinWarpEnvelope = 8.0f;
inline constexpr float kMaxWarpEnvelope = 256.0f;
// The transpose of an audio clip (plan: cents, steps of the clip's tuning, or an exact ratio).
enum class TransposeUnit : uint8_t { Cents, Steps, Ratio };
inline constexpr double kMaxTransposeCents = 4800.0;  // +-48 semitones (a resolved Steps transpose is clamped to it)
inline constexpr int32_t kMaxTransposeSteps = 1024;   // degrees of the clip's tuning
inline constexpr double kMaxDetuneCents = 50.0;
inline constexpr float kMinClipGainDb = -70.0f;       // the floor is -inf (silence), as on the faders
inline constexpr float kMaxClipGainDb = 24.0f;
// BR.Q: a clip starts in Steps (0 steps: no transpose in any tuning), so its Transpose moves by the track's scale.
struct AudioTranspose {
  TransposeUnit unit = TransposeUnit::Steps;
  double cents = 0.0;          // Cents: [-kMaxTransposeCents, kMaxTransposeCents]
  int32_t steps = 0;           // Steps: degrees of the clip's effective tuning, resolved when lowered (follows retuning)
  tuning::Rational ratio{1};   // Ratio: positive, within +-kMaxTransposeCents
  static AudioTranspose inCents(double c) {
    AudioTranspose t;
    t.unit = TransposeUnit::Cents;
    t.cents = c;
    return t;
  }
  friend bool operator==(const AudioTranspose&, const AudioTranspose&) = default;
};
// A fade at a clip edge: `length` ticks (0 = none), `curve` in [-1, 1] (0 = linear in gain; the automation curve law).
struct AudioFade {
  Ticks length = 0;
  float curve = 0.0f;
  friend constexpr bool operator==(const AudioFade&, const AudioFade&) noexcept = default;
};

// An audio clip (audio tracks only). Reverse mirrors the clip in time: offset o plays what the forward clip plays at
// offset length - o, read backwards (non-destructive; plan "Decisions").
struct AudioClip {
  ClipId id;
  std::string name;
  Colour colour;
  Ticks start = 0;
  // Arrangement length. RePitch: stored. Off: DERIVED from `seconds` and the tempo map (the nearest tick to
  // tau(start) + seconds, minus start, >= 1): commands keep it in sync (audio_clip.h syncedLength) whenever the start,
  // the duration or the tempo map changes, so every generic clip edit can use start + length.
  Ticks length = kTicksPerWhole;
  SampleId sample;
  AudioWarp warp = AudioWarp::Off;
  // Off: the source frame playing at the clip start (fractional, so splits and trims keep every frame where it plays)
  // and the duration in seconds (> 0).
  double contentStartFrame = 0.0;
  double seconds = 1.0;
  // Warped (every mode but Off): the start marker and the loop brace in content ticks (as NoteClip), and the tempo of
  // the source (the slope of the implied segment and of a lone marker).
  Ticks contentStart = 0;
  ClipLoop loop;
  double sourceBpm = 120.0;  // [kMinBpm, kMaxBpm]
  float gainDb = 0.0f;       // [kMinClipGainDb, kMaxClipGainDb]; at the floor: silence
  AudioTranspose transpose;  // every mode but RePitch (warpTransposes)
  float detuneCents = 0.0f;  // every mode but RePitch; [-kMaxDetuneCents, kMaxDetuneCents]
  bool reverse = false;
  AudioFade fadeIn, fadeOut;  // the lowering clamps them to the clip (fadeIn first)
  // A crossfade with the clip that ends exactly at `start` on the same track: its length in ticks, centred on the
  // boundary (0 = none). A command that leaves the two clips no longer adjacent drops it in the same step. A tempo
  // increase that makes a warp-Off left neighbour (which keeps its seconds) run past `start` keeps it: the lowering
  // ends that clip at `start` (audio_sequence.h AudioClipDesc::cutEnd; M5 review H7), so the two stay crossfaded and
  // the tempo edit is reversible.
  Ticks crossfadeIn = 0;
  TuningAssignment tuning;  // the tuning of a Steps transpose (Inherit = the track's)
  bool active = true;
  // FZ.x-fix (QUESTIONS Q258): true: no 2 ms edge declick at either end (only its own fades and crossfades; lowered as
  // AudioClipDesc::declick false). Set on render clips (flatten, bounce, consolidate: edit_ops.h "Render edits"), whose
  // audio already is what plays there; every edit that copies a clip (split, trim, duplicate, …) keeps it. Saved
  // "noEdgeFade": true only when set.
  bool noEdgeFade = false;
  // BR22.M / BR25.C: true: the clip's audio holds a groove already (a take, a flattened or bounced render made where its
  // track's groove moved time: a render made straight is not marked): the track's groove leaves it where it stands
  // (audioClipWarps). Edits that copy the clip keep it; ops::moveWithGroove clears it. Saved "heldGroove": true only when
  // set.
  bool playedTime = false;
  // T6.1: warp markers (WarpMarker above; kept, unused, while the clip is Off) and the time-stretch settings.
  std::vector<WarpMarker> markers;
  WarpParams warpParams;
  friend bool operator==(const AudioClip& a, const AudioClip& b) noexcept = default;
};
using AudioClipPtr = std::shared_ptr<const AudioClip>;

// A track's clips, sorted by (start, id). The id is kept next to the pointer so finding a clip by id scans a
// contiguous array instead of dereferencing every clip. T5.3: exactly one of `clip` (a note clip, MIDI tracks) and
// `audio` (an audio clip, audio tracks) is set; the accessors serve the edits that treat both alike (select, move,
// copy, split, duplicate, delete, rename, colour, activate, time edits).
struct ClipSlot {
  ClipId id;
  ClipPtr clip;
  AudioClipPtr audio;
  // T6.1: the take lane this clip was comped from (ops::compRegion; display only, never lowered), or invalid.
  LaneId take;

  bool isAudio() const noexcept { return audio != nullptr; }
  Ticks start() const noexcept { return audio ? audio->start : clip->start; }
  Ticks length() const noexcept { return audio ? audio->length : clip->length; }
  Ticks end() const noexcept { return start() + length(); }
  bool active() const noexcept { return audio ? audio->active : clip->active; }
  const std::string& name() const noexcept { return audio ? audio->name : clip->name; }
  Colour colour() const noexcept { return audio ? audio->colour : clip->colour; }
};

// ---- Tracks and mixer (SPEC §9.3) ------------------------------------------------------------------------------

enum class TrackKind : uint8_t { Midi, Group, Return, Master, Audio /* T5.3: audio clips, audio effects only */ };

struct Send {
  TrackId target;  // a Return track
  float levelDb = kMinVolumeDb;
  bool preFader = false;
  friend bool operator==(const Send&, const Send&) noexcept = default;
};

// Where a track's output goes. Default = its parent group, or the master for top-level tracks and returns.
enum class OutputKind : uint8_t { Default, Master, Track /* a Group track */, None /* sends only */ };
struct Output {
  OutputKind kind = OutputKind::Default;
  TrackId track;
  friend bool operator==(const Output&, const Output&) noexcept = default;
};

// TX.pan-laws (bug report 2026-11-05, QUESTIONS Q?-TX.pan-laws-a): how a track's pan p ∈ [−1, 1] sets its output's
// gains (lower.h "Signal flow"; gL / gR per channel, x the track's signal):
//   Balance        gL = min(1, 1 − p), gR = min(1, 1 + p): 0 dB on both at the centre, the far side fades out, the near
//                  side never rises above 0 dB (a mono source loses 3 dB of power at the edges). The default.
//   ConstantPower  θ = (p + 1)·π/4, gL = cos θ, gR = sin θ: −3 dB per side at the centre, 0 dB on the near side at the
//                  edge (that side +3 dB over the centre); the power of a mono source is the same everywhere. A MIDI
//                  track's law before TX.pan-laws (schema ≤ 17 MIDI tracks load with it).
//   Linear         gL = (1 − p)/2, gR = (1 + p)/2: −6 dB per side at the centre, 0 dB at the edge; the mono sum L + R
//                  of a mono source is the same everywhere (its power is +3 dB at the edges over the centre, by design).
//   Stereo         a true stereo pan, each input channel panned on its own (constant power): p > 0 moves the left input
//                  towards the right (L → (L·cos φ, L·sin φ), φ = p·π/2) while the right one stays; p < 0 mirrors it.
//                  0 dB at the centre (the image unchanged); at p = 1 both inputs come out of the right. Uncorrelated
//                  (wide) material keeps its power; identical L and R add coherently at the edge (+3 dB of power).
enum class PanMode : uint8_t { Balance, ConstantPower, Linear, Stereo };
inline constexpr PanMode kPanModes[] = {PanMode::Balance, PanMode::ConstantPower, PanMode::Linear, PanMode::Stereo};
std::string_view panModeName(PanMode m) noexcept;   // the menu's: "Balance", "Constant Power (-3 dB)", …
std::string_view panModeShort(PanMode m) noexcept;  // the mixer face's tag: "BAL", "-3 dB", "-6 dB", "STEREO"
std::string_view panModeKey(PanMode m) noexcept;    // the project file's: "balance", "constantPower", "linear", "stereo"
std::optional<PanMode> panModeFromKey(std::string_view key) noexcept;
// The 2×2 gain matrix law `m` applies at pan `p` (clamped to [−1, 1]; diagonal for every law but Stereo): the
// reference the lowering's graph computes and the tests measure against. Not RT code.
struct PanMatrix {
  double ll = 1.0, rl = 0.0;  // out L = ll·L + rl·R
  double lr = 0.0, rr = 1.0;  // out R = lr·L + rr·R
};
PanMatrix panMatrix(PanMode m, double p) noexcept;

// ---- Recording inputs (T6.1; docs/plans/M6.md) ------------------------------------------------------------------
// What a track hears while it monitors (Live's Monitor switch): Auto = its input while it is armed (the engine refines
// it with the transport in T6.7: armed and stopped or recording), In = always its input, Off = never (its clips).
enum class MonitorMode : uint8_t { Auto, In, Off };
// An audio track's input: `channels` (0 = none, 1 = mono, 2 = a stereo pair) device input channels from `firstChannel`
// (0-based). The lowering reads it as `track.in` (lower.h "Signal flow": Audio); the engine binds those channels.
inline constexpr uint32_t kMaxInputChannels = 256;
struct AudioInput {
  uint16_t firstChannel = 0;  // firstChannel + channels <= kMaxInputChannels
  uint8_t channels = 0;
  bool none() const noexcept { return channels == 0; }
  friend constexpr bool operator==(const AudioInput&, const AudioInput&) noexcept = default;
};
// A MIDI track's note input: every port (the computer keyboard included), one port by name, or none; `channel` 0 = all,
// 1 … 16 one channel.
enum class MidiInputKind : uint8_t { All, Port, None };
// T6.4: the port name that means the computer MIDI keyboard (`M`).
inline constexpr std::string_view kComputerKeyboardPort = "Computer Keyboard";
struct MidiInput {
  MidiInputKind kind = MidiInputKind::All;
  std::string port;     // Port only (non-empty): the port's name
  uint8_t channel = 0;  // [0, 16]
  friend bool operator==(const MidiInput&, const MidiInput&) = default;
};
inline constexpr float kMaxTrackDelayMs = 1000.0f;  // Mixer::trackDelayMs in [−kMaxTrackDelayMs, kMaxTrackDelayMs]

struct Mixer {
  float volumeDb = 0.0f;
  float pan = 0.0f;
  PanMode panMode = PanMode::Balance;  // TX.pan-laws: a structural choice (a recompile of the track)
  bool mute = false;
  bool solo = false;
  bool arm = false;  // T6.1: MIDI and audio tracks; a Param (ParamKind::TrackArm: the monitor gate follows it)
  // T6.1: monitoring and inputs (above). `audioIn` on audio tracks only, `midiIn` on MIDI tracks only.
  MonitorMode monitor = MonitorMode::Auto;
  AudioInput audioIn;
  MidiInput midiIn;
  // T6.1: Live's Track Delay in ms (positive: later); stored here, played by T6.6 (Meta until then).
  float trackDelayMs = 0.0f;
  // Every track implicitly has a send to every return (Ableton); only sends that differ from the default
  // (kMinVolumeDb, post-fader) are stored, sorted by target id, so equal mixers compare equal.
  std::vector<Send> sends;
  Output output;
  friend bool operator==(const Mixer&, const Mixer&) noexcept = default;
};

// ---- Devices (T4.1, SPEC §7.3, §8; QUESTIONS Q129) ----------------------------------------------------------

// What a device is, fixed when it is created from the catalog (devices.h). TX.all-free: a track's devices are blocks
// wired by cables (Track::devices); an instrument takes the notes through its main input, so instruments go on MIDI
// tracks only. A rack chain keeps its list rule (an Instrument Rack chain may start with one instrument, then audio
// effects; an Audio Effect Rack's chains hold audio effects only).
enum class DeviceKind : uint8_t { Instrument, AudioEffect };

// A value the user set on a device: a param or a setting (a `real const` input of the device patch: structural, in its
// own units). GU.1 (docs/plans/GU.md "Curves"): a param stores its KNOB POSITION in [0, 1] — the value is its curve at
// that position (ControlCurve below: the device's own curve for the param, else the one its declaration gives,
// doc::declaredCurve in lower.h), so editing a curve changes what the position means and the sound follows; a rack's
// params (its macros, its chain selector) keep their own values 0 … 127. A nested meta module's params
// (MetaInstance::params) are positions too.
struct DeviceValue {
  std::string name;
  double value = 0.0;
  friend bool operator==(const DeviceValue&, const DeviceValue&) = default;
};

// GU.1 (SPEC §15 2026-11-06 "built GUIs"; docs/plans/GU.md "Curves"; pq/dsp/curve.h): a control's CURVE, per device
// instance and param — knob position → value (range, unit, step, up to 16 segments of shapes and bends, wrap / signed /
// output conversion). A device stores one only where it differs from the declared curve (doc::declaredCurve: the
// param's range, @curve preset, unit, @steps, @wrap, @signed); the knob's position stays when it changes (the sound
// follows). Its class (dsp::curveClass: segment count, shapes, flags) is structural for a driven control (the `curve`
// atom's specialisation and the wire law: an Add wire adds in units on a linear curve); points, bends and the range are
// data (SetParamCurve's `structural` flag says which). Stepped and bool params have curves too (their step 1).
// OPT H6: shared, as nearly all are alike (a big set: 113 different ones in 14,549 blocks, 720 bytes each) and a knob step
// copies its Device. Never null in a document.
using CurvePtr = std::shared_ptr<const dsp::Curve>;
struct ControlCurve {
  std::string param;
  CurvePtr curve;
  ControlCurve() = default;
  ControlCurve(std::string p, const dsp::Curve& c) : param(std::move(p)), curve(std::make_shared<const dsp::Curve>(c)) {}
  ControlCurve(std::string p, CurvePtr c) noexcept : param(std::move(p)), curve(std::move(c)) {}
  friend bool operator==(const ControlCurve& a, const ControlCurve& b) noexcept {
    return a.param == b.param && (a.curve == b.curve || (a.curve && b.curve && *a.curve == *b.curve));
  }
};

// ---- Meta modules (TMM.3; docs/plans/MM.md "Architecture"; pq/meta/type.h) -------------------------------------------
// A meta module's state lives in its device, keyed by its NAME PATH (pq/meta/registry.h validPath): the call binding
// names from the device's root patch to the instance ("acc1", "opA.acc"; the editor names calls acc1, wt1, …), or ""
// for a chain-level meta device itself (Device::patch = "meta:<type>": the device IS the module).
//   type, version  the meta::Type (registered by id) and the state version it was written with (== the type's: a
//                  file with another one is refused)
//   params         a nested instance's param values (runtime params "dev<id>:<path>.<name>": a face drag never
//                  recompiles); a chain device keeps its params / settings in Device::params / settings instead (so
//                  automation, macros and wires work as for any device), and its "" instance holds none
//   settings       a nested instance's structural values (a change recompiles its track's unit)
//   data           meta::DataValue (null: none): never part of the expansion; an edit is the MetaData change class
// A nested call without an entry plays the type's default state. Editing the state of a module inside a STOCK device
// does not fork the device (only its patch text does).
// TMM.10-fix1: a chain meta device's KIND says where it sits in a RACK CHAIN, not what it is: Instrument exactly when it
// is the first device of an Instrument Rack chain (its chain input takes the note source), else AudioEffect; every
// command that changes a rack chain keeps this. TX.all-free: in a track's own blocks the kind of a
// meta device means nothing (what reaches its main input decides: the cables); what the device plays always follows
// from the signal reaching it (pq/document/meta.h chainStages), never from the kind.
inline constexpr std::string_view kMetaDevicePrefix = "meta:";
// SL.5 (docs/plans/SL.md "SL.5"; lanes.h "Lane data"): lane `lane`'s own DATA record (a whole-record override of the
// instance's `data`, the All record).
struct MetaLaneData {
  uint32_t lane = 0;
  meta::DataPtr data;  // never null
};
bool operator==(const MetaLaneData& a, const MetaLaneData& b) noexcept;  // data deep
struct MetaInstance {
  std::string type;
  uint32_t version = 0;
  std::vector<DeviceValue> params;    // sorted by name, unique
  std::vector<DeviceValue> settings;  // sorted by name, unique
  meta::DataPtr data;
  // SL.5 (lanes.h "Lane data"): the data's LANES on a replicated group (lower.h "Replicated groups") — per data knob
  // (meta::Type::dataFields) the lane offsets and live spread named as a value block's (`<field>__l<i>`,
  // `<field>__sp_lo|hi|shape|seed`; sorted by name, unique), and whole-record overrides per lane (sorted by lane,
  // unique). Data, like `data`: an edit is the MetaData change class (SetMetaLanes), never a compile.
  std::vector<DeviceValue> laneValues;
  std::vector<MetaLaneData> laneData;
  const DeviceValue* param(std::string_view name) const noexcept;
  const DeviceValue* setting(std::string_view name) const noexcept;
  const meta::DataValue* laneRecord(uint32_t lane) const noexcept;  // lane's own record (null: it follows All)
  bool hasLanes() const noexcept { return !laneValues.empty() || !laneData.empty(); }
};
bool operator==(const MetaInstance& a, const MetaInstance& b) noexcept;  // data deep
struct MetaEntry {
  std::string path;
  MetaInstance instance;
  friend bool operator==(const MetaEntry&, const MetaEntry&) = default;
};
using MetaMap = std::vector<MetaEntry>;  // sorted by path, unique
using MetaMapPtr = std::shared_ptr<const MetaMap>;

// VP.4 (docs/plans/VP.md D3; pq/document/plugin_devices.h): a PLUGIN device's description, cached in the document so a
// project lowers and shows the device without the plugin installed (a missing plugin plays as a pass-through effect /
// a silent instrument and keeps all of this). Copied from the scanner's descriptor when the device is made; `state`
// names the plugin's saved state, `<project>/plugins/<state>.bin` (content-addressed by FNV-1a 64; "" none). Params are the
// plugin's own (VST3 ParamID / clap_id), values normalised 0 … 1; the device param `p<id>` is param `id`.
struct PluginParamRef {
  uint32_t id = 0;
  std::string name;
  double defaultValue = 0.0;  // normalised
  int32_t steps = 0;          // 0: continuous; n: n + 1 values
  uint32_t flags = 0;         // plugins::ParamInfo::Flags (Automatable 1, Hidden 2, ReadOnly 4, Bypass 8)
  friend bool operator==(const PluginParamRef&, const PluginParamRef&) = default;
};
struct PluginRef {
  std::string format;  // "vst3" | "clap"
  std::string uid;     // VST3 class id (32 hex digits) / CLAP plugin id
  std::string name, vendor, version, path;
  uint32_t mainIn = 0, mainOut = 0, sidechainIn = 0, noteIn = 0;
  uint32_t latency = 0, tail = 0;  // as scanned (the live instance's latency wins while it runs)
  bool noteTuning = false;  // VP.5: it takes a per-note tuning expression (VST3 kTuningTypeID / CLAP note dialect)
  // VP.13a (review M2): and is known to follow it (a VST3's kTuningTypeID; a CLAP the scanner heard move its pitch):
  // pitch out Tuning is then its default, else MPE.
  bool noteTuningVerified = false;
  std::vector<PluginParamRef> params;  // the plugin's order
  std::string state;                   // "" or the FNV-1a 64 (16 hex digits) of the saved state blob
  const PluginParamRef* param(uint32_t id) const noexcept;
  friend bool operator==(const PluginRef&, const PluginRef&) = default;
};
using PluginRefPtr = std::shared_ptr<const PluginRef>;

// One BLOCK of a track's circuit (GU.11, docs/plans/GU.md "One hierarchy"): `patch` says which of exactly six it is —
//   a GROUP          kGroupDevice: the one container (its members name it in Device::group; "Groups" below)
//   an ATOM BLOCK    "atom:<name>": one atom of the graph's registry ("Atom blocks and value blocks" below)
//   a VALUE BLOCK    kValueDevice: one control
//   a NATIVE ENGINE  "meta:<type>": a meta type whose expansion is real DSP (the wavetable oscillator, the envelope, the
//                    analysers' taps): a leaf with a face and no inside ("Meta modules" above)
//   AP.2: a NOTE DEVICE    "note:<type>": a note stage on a MIDI track's notes link (the arpeggiator; note_devices.h)
//   VP.4: a PLUGIN         "plugin:<format>:<uid>": a hosted VST3 / CLAP plugin (Device::plugin; plugin_devices.h), an
//                    instrument (a MIDI track's, its notes as events) or an audio effect, never inside an instrument group
// Nothing else is a block (checks.cpp refuses any other patch: no stock patch, no patch text of the instance's own).
// Ports are the block's fixed patch's signature and are not stored; params / settings not listed play the defaults.
struct Device {
  DeviceId id;
  std::string patch;
  DeviceKind kind = DeviceKind::AudioEffect;
  bool active = true;                // deactivated: left out of the graph (structural, zero CPU)
  std::vector<DeviceValue> params;   // sorted by name, unique
  std::vector<DeviceValue> settings; // sorted by name, unique (racks: none)
  // T4.17: the instance's own name (Live: Ctrl+R renames a device), shown in its title bar; "" = the patch's default
  // name (the catalog's / the panel description's title). Meta.
  std::string name;
  // TMM.3: meta-module state by name path (see "Meta modules" above); null: none. Shared, so a param edit copies the
  // Device but never the map (nor the data in it).
  MetaMapPtr meta;
  // TX.groups (SPEC §15 2026-11-01 "resize, groups, and the free-device rack"; "Groups" below): the group this device
  // belongs to (a group device of the same track's own blocks), or invalid. A member is never on its track's main path
  // (main_path.h: a group has no order inside): it plays through its cables only; membership changes no sound (Meta:
  // SetDeviceGroup), it says where the circuit draws the device (inside its group's capsule) and that the Device view
  // shows only the group.
  DeviceId group;
  // GU.1: the params whose curve is not their declared one (ControlCurve above), sorted by param, unique. Racks and
  // groups have none.
  std::vector<ControlCurve> curves;
  // GU.3 (pq/document/panel.h): a group's panel — its face built from elements bound to what is inside it; null (or
  // empty): the group is drawn as its mini circuit. Groups only. Shared, so a param edit copies the Device, never the
  // panel; SetGroupPanel replaces it whole (Meta: a panel is never lowered).
  PanelPtr panel;
  // TX.reset-default: a VALUE BLOCK's default knob position in [0, 1] — where a reset (Delete, double-click: ops::
  // setDeviceParam with nullopt) puts its knob. Set when the block is made: a module's builder gives the module's
  // default (Phase Accumulator Amplitude ×1 at 0.5, Pitch 0 c, an EQ band's Gain 0 dB), a rack's macro the position it
  // was made at; nullopt (a value block the user places, made at 0): the declaration's default, 0. Value blocks only.
  // Meta (it changes no sound).
  std::optional<double> defaultPosition;
  // VP.4: a plugin device's description (PluginRef above); null for every other block. Shared: a param edit copies the
  // Device, never the description.
  PluginRefPtr plugin;
  // PB.5: a plugin device's NODE EDITOR size (the editor's picture in its circuit block), world units (canvas units, like
  // every block: it scales with the zoom and nothing else), set only by the user's drag of the node's corner
  // (SetEditorSize, Meta: one undo step); 0 × 0 = the editor's own size at 100 % (the size it opened at). The picture is
  // scaled to fit; a resizable editor is asked for it. Plugin devices only, kMinEditorSize … kMaxEditorSize.
  float editorW = 0.0f, editorH = 0.0f;
  // PB.7 (pq/document/plugin_devices.h "strip"): a plugin device's CONFIGURED params — plugin param ids in the order the
  // user configured them (the node editor's Configure toggle and a gesture in the plugin, or the strip's Remove: one
  // SetPluginParamConfigured each, Meta: it changes no sound). With the automated, wired and mapped ones they are the
  // params the node's parameter strip shows (pluginStripParams). Plugin devices only; unique ids.
  std::vector<uint32_t> configured;
  // RD.1 (modules.h moduleDefinition): a GROUP's definition — the built-in module it was made as (ModuleInfo::key, or
  // kDefaultInstrumentKey), stamped by the module's builder (nested modules too); "" none (a user's own group). It is
  // what "Reset to default" rebuilds the group's values from (ops::resetModule). Meta (it changes no sound); groups only.
  std::string module;
  // PS.1 (module_presets.h PresetMark): the preset the device was loaded from or saved as, for its title; "" none. Meta
  // (SetDevicePreset).
  std::string preset;
  bool hasPanel() const noexcept { return panel != nullptr && !panel->empty(); }
  const dsp::Curve* curve(std::string_view param) const noexcept;  // null: the declared curve
  const MetaInstance* metaAt(std::string_view path) const noexcept;  // nullptr: no entry
  const DeviceValue* param(std::string_view key) const noexcept;    // nullptr: the patch's default
  const DeviceValue* setting(std::string_view key) const noexcept;  // nullptr: the patch's default
};
inline constexpr float kMinEditorSize = 32.0f;    // PB.5: Device::editorW / editorH (world units)
inline constexpr float kMaxEditorSize = 4096.0f;
bool operator==(const Device& a, const Device& b) noexcept;  // deep (racks by content, user texts by text)
using DevicePtr = std::shared_ptr<const Device>;
// OPT H6: one curve for all that are alike to the bit, for whoever makes many devices at once (the loader, an import, a
// module's blocks). It lives as long as that call: nothing keeps a curve but the devices that have it.
class CurveTable {
public:
  CurvePtr shared(const dsp::Curve& c);
  DevicePtr shared(DevicePtr d);  // `d`, or a copy of it with the table's curves where it holds one of its own

private:
  std::unordered_map<std::string, CurvePtr> curves_;
};
// TMM.3: a chain-level meta device (patch "meta:<type>") and its type id ("" for any other device).
bool isMetaDevice(const Device& d) noexcept;
std::string_view metaDeviceType(const Device& d) noexcept;

// ---- Groups (TX.groups; SPEC §15 2026-11-01 "resize, groups, and the free-device rack"; QUESTIONS Q?-TX.groups-a) ----
// A GROUP is a capsule of blocks in a track's circuit (the first nested layer: a track's own blocks, never inside a
// rack or a device's circuit) that is one audio-effect block: "basic synth → group" instead of "basic synth → phase
// accumulator → wavetable → phase accumulator". It is built only from what the circuit already has — no second
// mechanism:
//   the group     a Device whose patch is kGroupDevice (kind AudioEffect, no params, no settings, no rack), a block like
//                 any (on its track's main path or off it). It plays the fixed patch groupPatchText(): its main input `x`
//                 and main output `y` are where its cables meet it, and its two TERMINALS are ports of the same device:
//                 the In terminal is its output kGroupInPort (= x: what reaches the group), the Out terminal its input
//                 kGroupOutPort (y = the sum of the wires into it). Nothing else: zero cost of its own.
//   the members   the devices whose Device::group names it, in the same track; never on the main path (no order
//                 inside: everything is placed freely): they play through their cables only. Their positions are the
//                 circuit's view state (ViewState::patchNudges by device id), as every block's.
//   the wires     ordinary Project::wires: In → a member's input is a wire from (group, kGroupInPort); a member's
//                 output → Out a wire into (group, kGroupOutPort); between members, and across the capsule's boundary
//                 (an LFO outside into a knob inside, a member's output into another track), wires work unchanged
//                 because they name devices, not containers.
// Audio enters and leaves through the terminals the user wires (ops::groupInCircuit wires a grouped series In → … → Out,
// so it sounds the same). Polyphony follows the wires, as for every free device.
// GU.2 (docs/plans/GU.md "Nesting and instrument groups"): GROUPS NEST — a group may be a member of another group of the
// same list (any depth up to kMaxGroupDepth, no cycles: checkList). A member at any depth plays through its cables as
// every member does (wires name devices, not containers, so a cable across a nested capsule's edge needs nothing).
// "Inside g" means at any depth (groupContains / groupMembersDeep); Device::group names the innermost group.
// TX.groups-fix1 (SPEC §15 2026-11-01 "notes are a signal"; QUESTIONS Q?-TX.groups-fix1-a): the In terminal carries
// WHATEVER reaches the group's place on the main path (meta.h chainStages): audio, a per-voice signal (the group
// continues the voices: they pass In and Out per voice, and the run goes on after it), or at a MIDI track's note source
// the notes (the group is the track's instrument: In gives each input it reaches the note's signal of that input's
// meaning — a frequency the note's Hz, a phase the note's phase, as a main input at the note source reads it — and the
// voices end as a meta voice run's do, by what reaches Out). The inner wires Ctrl+G makes are chain links (Wire::chain).
inline constexpr std::string_view kGroupDevice = "Group";
inline constexpr std::string_view kGroupInPort = "input";    // the In terminal: an output of the group device
inline constexpr std::string_view kGroupOutPort = "output";  // the Out terminal: an input of the group device
bool isGroupDevice(const Device& d) noexcept;
// The patch every group plays (lower.h "Groups"): `patch Group { in x; in output; out y = output; out input = x }`.
std::string_view groupPatchText() noexcept;
// TX.groups-fix1: what a group plays where voices reach it (devices.h groupVoicePatch / groupNotesPatch).
std::string_view groupVoicePatchText() noexcept;
std::string_view groupNotesPatchText() noexcept;
// FD.2 (docs/plans/FD.md; lower.h "Lane cables"; lanes.h LaneWidths::bound): Group (GroupVoice) with its main input
// BOUND to `width` channels ("GroupIn<N>", per voice "GroupVoiceIn<N>"; devices.h groupInWidthPatch): what the lowering
// has a group play when a cable reaches it that its inside cannot take, so the compiler refuses that cable — cut, with
// its reason — instead of some of its channels being read.
std::string groupInWidthPatchName(uint16_t width, bool voice);
std::string groupInWidthPatchText(uint16_t width, bool voice);
// The members of group `group` in `list` (list order): its own (Device::group == group), not theirs.
std::vector<const Device*> groupMembers(const std::vector<DevicePtr>& list, DeviceId group);
// GU.2: nesting. The deepest a group may sit (a member of a group of a group … : depth 1 is a top-level group's member).
inline constexpr uint32_t kMaxGroupDepth = 16;
// Every device inside group `group` at any depth (its members, their members …), list order.
std::vector<const Device*> groupMembersDeep(const std::vector<DevicePtr>& list, DeviceId group);
// Whether device `d` sits inside group `group` at any depth (false for the group itself, or when `d` is in no group).
bool groupContains(const std::vector<DevicePtr>& list, DeviceId group, DeviceId d) noexcept;
// FD.8: one device list by id. groupContains, groupMembersDeep and findDevice walk the list for every lookup, so code
// that asks about many devices of one list (a validator, a bulk edit, a panel's bindings) builds this once — O(n) —
// and asks it: O(1) a lookup, O(depth) a containment. It points into the list: valid while the list's devices live.
class DeviceIndex {
public:
  DeviceIndex() = default;
  explicit DeviceIndex(const std::vector<DevicePtr>& list);
  void add(const Device& d);  // a device appended to the list (a second device with an id is ignored)
  const Device* find(DeviceId id) const noexcept;
  bool has(DeviceId id) const noexcept { return find(id) != nullptr; }
  size_t size() const noexcept { return map_.size(); }
  // groupContains: whether `d` sits inside group `group` at any depth.
  bool contains(DeviceId group, const Device& d) const noexcept;

private:
  IdMap<const Device*> map_;
};
// The outermost group `d` sits in (`d` itself is not counted; invalid: `d` is in no group). Follows Device::group up to
// kMaxGroupDepth steps (a cycle, refused by checkList, stops there).
DeviceId outermostGroup(const std::vector<DevicePtr>& list, DeviceId d) noexcept;
// TX.insert-group: where a wire is drawn — its target's track (into a mixer: that track) and the innermost group
// holding both its ends. An end sits in the group of the block it touches (Device::group), but a group's own terminal
// reached from inside — its In terminal (the output kGroupInPort), its Out terminal (the input kGroupOutPort) — is
// inside that group (its other ports, its main input and output, are reached from outside). A note source, a mixer or
// an end on another track is the track's top level (an invalid group). An invalid track: the target is gone. A block
// inserted on the cable goes there.
struct Project;
struct Wire;
struct WireContainer {
  TrackId track;
  DeviceId group;
};
WireContainer wireContainer(const Project& p, const Wire& w) noexcept;

// ---- Atom blocks and value blocks (GU.2; docs/plans/GU.md "Concepts") ---------------------------------------------
// The native ingredients a module is built from, as document blocks (free devices of a track, inside groups or not):
//   an ATOM BLOCK   a Device whose patch is "atom:<name>" (kAtomDevicePrefix + an atom of graph::AtomRegistry that may
//                   stand alone: devices.h atomBlockAllowed): the atom itself — its inputs are the block's inputs (an
//                   optional one keeps the atom's default while unwired; a const one is a setting), its outputs the
//                   block's outputs. It lowers inline (devices.h atomBlockPatch: one call the compiler flattens to the
//                   atom; no generated text, no user patch). No params of its own (controls are value blocks).
//   a VALUE BLOCK   a Device whose patch is kValueDevice ("Value"): one control, `value`, whose value (through its
//                   curve, GU.1: Device::curves owns the range and law) is the block's output `y`. Undriven it costs
//                   nothing per sample (a runtime param); driven, the curve atom after the sum of its wires.
// Neither has a rack, a source text or meta modules. Kind AudioEffect.
inline constexpr std::string_view kAtomDevicePrefix = "atom:";
inline constexpr std::string_view kValueDevice = "Value";
inline constexpr std::string_view kValueParam = "value";
inline constexpr std::string_view kValueOutput = "y";
bool isAtomDevice(const Device& d) noexcept;
std::string_view atomDeviceName(const Device& d) noexcept;  // "" when not an atom block
bool isValueDevice(const Device& d) noexcept;
// FD.3: a RANGED value block — the setting kValueRangedSetting = 1 on it — tells the compiler its curve's range: while
// nothing drives it (no wire, no lane) and its curve is plain (rangedValueCurve), its runtime param is declared
// [curve.min .. curve.max], so the interval analysis (graph/value_range.h) bounds everything computed from it (a
// delay time with a floor: its loop runs in sub-blocks). The price: an edit of its curve recompiles (SetParamCurve on
// it is structural), where any other knob's range drags without one. lower.h "Ranged value blocks".
inline constexpr std::string_view kValueRangedSetting = "ranged";
// Whether `d` is a value block with that setting, or a Matrix's Smear (BR22.I: by its role), whose curve has a range to
// declare: min < max, not stepped, Clip mode, no output conversion (its output is then within [min, max] at every
// position).
bool rangedValueBlock(const Device& d) noexcept;
// LF.1: an OFF-AT-ZERO value block — the setting kValueOffAtZeroSetting = 1 on a continuous one (the LFO's Jitter and
// Smooth) — is STRUCTURAL only while its knob gives exactly 0 and it chooses a branch or is a factor of a product (lower.h
// "Structural value blocks"): there it lowers as the literal 0, so what it switches on is not compiled; anywhere else it is a runtime param
// (a drag never recompiles, only crossing 0 does).
inline constexpr std::string_view kValueOffAtZeroSetting = "offAtZero";
// A STEREO value block — the setting kValueStereoSetting = 1 on it — takes BOTH channels of a stereo cable from its own
// track (any other control takes the first), as every control takes a lane cable's lanes: its position, its curve with the
// clamp at its ends and what it feeds are then per channel (lower.h "Lane cables" CONTROLS; the Auto Filter's Frequency).
inline constexpr std::string_view kValueStereoSetting = "stereo";
bool stereoValueBlock(const Device& d) noexcept;
// Whether `d` is an off-at-zero block whose knob now gives exactly 0 (its curve's output at its position).
bool offAtZeroNow(const Device& d) noexcept;
// BR21.B (lower.h "Group Mix"): a group's MIX — the dry / wet of the strip every group face shows (Mix bar + OS selector,
// pq/document/panel.h "The strip") — is a value block DIRECTLY inside the group with the setting kGroupMixSetting = 1
// (0 … 100 %, linear; a knob like any other: automatable, learnable, modulatable). At 100 % and undriven it lowers to
// nothing; anywhere else the group's output is In (delayed to the group's latency) + Mix · (Out − In). A change that
// crosses 100 % recompiles (structural, like an off-at-zero block at 0); any other is a param write. A group without one
// (a source: no audio In) has no Mix (its strip shows OS only). makeGroupMixBlock builds one: a stock effect's builder,
// or (BR22.B) the first drag of a user group's Mix bar (ops::setGroupMix; panel.h offersGroupMix).
inline constexpr std::string_view kGroupMixSetting = "groupMix";
bool isGroupMixBlock(const Device& d) noexcept;
DevicePtr makeGroupMixBlock(DeviceId id, DeviceId group, double position);  // (its double-click default: `position`)
bool groupMixFull(const Device& d) noexcept;  // a Mix block whose knob gives exactly 1 (100 %)
std::string_view valuePatchText() noexcept;  // the patch every value block plays (devices.h valuePatch)

// ---- Bus nodes (BR17.K; docs/plans/LX.md "BR17.K") ----------------------------------------------------------------
// A BUS is a return track's input: the sum every mixer's send to it adds into (Mixer::sends; lower.h "Sends"). Two
// blocks tap it from anywhere in any track's circuit, the return track named by their setting kBusSetting (its id;
// 0 / no such return: no bus, the block only passes its input on):
//   SEND X   (patch kBusSendDevice)    adds its input into bus X — summed at the return's input exactly as a mixer send
//            at 0 dB is (one sum: the return's), and passes the input on (it may sit on a main path).
//   RETURN X (patch kBusReturnDevice)  outputs bus X's sum: the return's own signal, before its effects (what a cable
//            from the return's source carries), wired into its input kBusReturnInput — its main input is not read.
// The mixers' sends and the return lanes stay as they are. A tap that closes a loop (a Return whose output reaches a
// Send into the same bus, a track reading a bus it sends to) gets the lowering's one-sample feedback delay where the
// loop closes, as every cross-track loop does. Kind AudioEffect; no params, the one setting.
inline constexpr std::string_view kBusSendDevice = "BusSend";
inline constexpr std::string_view kBusReturnDevice = "BusReturn";
inline constexpr std::string_view kBusSetting = "bus";
inline constexpr std::string_view kBusReturnInput = "from";  // the Return's input the lowering wires the bus into
bool isBusSendDevice(const Device& d) noexcept;
bool isBusReturnDevice(const Device& d) noexcept;
bool isBusDevice(const Device& d) noexcept;  // either
TrackId busOf(const Device& d) noexcept;     // the return it names (invalid: none)
std::string_view busPatchText(bool send) noexcept;

// ---- Instrument groups (IG.1-2; SPEC §15 2026-11-04 "instrument groups", 2026-11-06 "single-signal cables";
// docs/plans/IG.md; pq/document/instrument_groups.h finds them) ------------------------------------------------------
// A group whose main input is fed NOTES (it heads a MIDI track's main path, or a notes cable from a MIDI track's source
// enters its main input) is an INSTRUMENT GROUP: everything inside runs per note (one copy per sounding voice of that
// source), its Out sums the voices; outside it everything is single-signal. Its POLYPHONY is stored as settings of the
// group device (Device::settings; SetDeviceSetting, undoable; absent = the default below):
//   voices   the voice count (1 … kMaxPolyphony); absent: kDefaultGroupVoices, as its Voices control shows
//   mono     0 / 1: one voice (a new note takes the voice)
//   legato   0 / 1 (with mono: a note that overlaps the held one does not retrigger) — stored; IG.4 plays it
//   glide    seconds of portamento (0: none) — stored; IG.4 plays it
//   steal    0 oldest, 1 quietest, 2 none (drop notes beyond the voice count)
inline constexpr std::string_view kGroupVoices = "voices";
inline constexpr std::string_view kGroupMono = "mono";
inline constexpr std::string_view kGroupLegato = "legato";
inline constexpr std::string_view kGroupGlide = "glide";
inline constexpr std::string_view kGroupSteal = "steal";
inline constexpr uint32_t kDefaultGroupVoices = 16;  // a new instrument group's voice count (docs/plans/IG.md "Open")
enum class GroupSteal : uint8_t { Oldest = 0, Quietest = 1, None = 2 };
struct GroupPolyphony {
  uint32_t voices = 0;  // (groupPolyphony: ≥ 1)
  bool mono = false, legato = false;
  double glide = 0.0;
  GroupSteal steal = GroupSteal::Oldest;
};
GroupPolyphony groupPolyphony(const Device& group) noexcept;
// A new instrument group (kGroupDevice) with the default polyphony written out (16 voices, steal oldest, no glide).
DevicePtr makeInstrumentGroup(DeviceId id);

// ---- Oversampled groups (TX.group-oversample; lower.h "Oversampled groups") -----------------------------------------
// ANY group may run its contents at N times the sample rate: the setting `oversample` of the group device
// (Device::settings; SetDeviceSetting: one undo step, a structural change — one recompile; absent = 0) holds the
// exponent, 0 … kMaxGroupOversample: 1× / 2× / 4× / 8×. The lowering puts every device inside the group (at any depth)
// into one oversample region of the track patch (PATCH_LANGUAGE §2.3): its atoms see sr = N·sr, wires across the
// group's edge go through the region's half-band converters. Nested oversampled groups share the OUTERMOST one's region
// at the largest factor of the nest (regions do not nest). Latency: the half-bands' group delay,
// groupOversampleLatency; reported by the converters and compensated by the project's PDC (T6.2, to the nearest sample).
inline constexpr std::string_view kGroupOversample = "oversample";
inline constexpr uint32_t kMaxGroupOversample = 3;  // 8×
uint32_t groupOversampleFactor(const Device& group) noexcept;  // 1, 2, 4 or 8 (1: not a group, or not set)
// The up + down converters' group delay at DC in base-rate samples (the same at every rate: PATCH_LANGUAGE §2.3):
// 1× 0, 2× 3.62, 4× 4.74, 8× 5.17.
double groupOversampleLatency(uint32_t factor) noexcept;

// ---- Math faces (MX.24; modules.h "the Math module") ----------------------------------------------------------------
// Two settings of a Math group that only its face reads (SetDeviceSetting: one undo step, a META change — nothing
// compiles; saved with the group; absent = 0): `mathOpen` 1 shows a single operation's FULL face instead of its round
// one (the circuit area with the operation inside; a collapse control on the box returns it); `mathPlotZoom` k the
// function plot's static view at ±2^k on both axes (−6 … 6; 0: ±1).
inline constexpr std::string_view kMathOpenSetting = "mathOpen", kMathPlotZoomSetting = "mathPlotZoom";
inline constexpr int32_t kMathPlotZoomMin = -6, kMathPlotZoomMax = 6;
inline bool mathFaceSetting(std::string_view name) noexcept { return name == kMathOpenSetting || name == kMathPlotZoomSetting; }

// ---- Racks (GU.9 v2; pq/document/racks.h) -----------------------------------------------------------------------
// A rack is not stored: it is a set of PARALLEL GROUPS derived from the wiring (racks.h). These are the spawn ids the
// menus and the browser offer (ops::addDevice / ops::addRack build the groups).
inline constexpr std::string_view kAudioEffectRack = "AudioEffectRack";
inline constexpr std::string_view kInstrumentRack = "InstrumentRack";

DevicePtr makeDevice(DeviceId id, std::string patch, DeviceKind kind);
DevicePtr makeGroup(DeviceId id);              // TX.groups: an empty group device (kGroupDevice, AudioEffect)

// ---- Modulation wires (T4.7, SPEC §7.1, §7.4, §9, §15 2026-10-24; QUESTIONS Q129 item 5) -------------------------
// A wire from a device's `export` (an output jack on top of the device) to a `param` of any device in the project
// (the same device, another device of its chain, a device on another track). Wires are project entities, not track
// entities: a wire may cross tracks, and moving a device to another track keeps its wires (they name device ids).
// Removing a device (or its track) removes its wires in the same command.
//
// The law of a cable into a KNOB (a real param) is MD.1's DEPTH law (below); a cable into an input adds raw. The knob
// keeps the user's value (the modulation never writes the document). A voice source into a global target is reduced
// per wire (`reducer`, SPEC §7.4: sum by default). Wires add no delay; a wire that would close a delay-free cycle gets
// an automatic 1-sample delay (SPEC §15 2026-10-24; decided by the lowering, lower.h).
//
// TMM.10-fix2 (SPEC §15 2026-11-01 "notes are a signal", "the note source is a Hz piano roll"): a wire's source may
// instead be a MIDI track's NOTE SOURCE (its piano roll, in Hz): `noteSource` names the track, `from` stays invalid and
// `port` is one of its note outputs (kNoteOutputs: "hz", "gate", "velocity"). The lowering reads that track's voice
// terminals: per voice into a device that runs per voice on the same track, through the wire's reducer into any other
// (a global device of the track, or a device on another track, as an export's wire). Removing the track removes them.
//
// TX.patching (SPEC §15 2026-11-01 "a wire adds its value in the target param's own units", "free patching in the
// circuit"; QUESTIONS Q?-TX.patching-a): a wire's source is ANY output of its device (an `out` as well as an export: a
// meta module's output, an effect's audio), and its target any real param or any non-const INPUT of its device
// (`param` names either: a device's audio in, a meta module's frequency or phase-modulation input; SM.3: a Bool input,
// a gate — the Envelope's, the Sampler's —, which reads true where the sum of its wires is > 0). The wire's LAW (MD.1, SPEC §15 2026-12-05, docs/plans/MD.md;
// pq/document/wire_depth.h; replaces 2026-11-01's "scaling is the patch's job" for knobs):
//   Depth    every new user cable into a real param (ops::connect; wire_depth.h knobTarget / defaultLaw).
//            In the target's knob POSITION (0..1, before its curve; GU.1: +1 = the whole travel through the curve,
//            wrapped by a wrap curve, mirrored by a signed one):
//                position = clamp(knob + Σ depth_i · n_i(source_i), 0, 1)
//            n normalises the source by its DECLARED RANGE (wire_depth.h declaredRange: an envelope 0..1, an LFO ±1,
//            velocity / gate 0..1, a frequency as a pitch, …, ±1 when nothing is declared) and the wire's POLARITY: unipolar (`bipolar` false)
//            maps the range to 0..1 (the knob is one end of the arc, knob + depth the other), bipolar to −1..1 (±depth
//            around the knob). `amount` is the depth, in [−1, 1] (negative inverts); a new cable takes 0.5 and its
//            source's natural polarity (a range below 0: bipolar). Depth and polarity are RUNTIME values (the lowering
//            reads them as params: an edit is param writes, never a compile; SW.3). A Depth cable that reaches an
//            input (no knob) adds raw, as every cable into an input does.
//   Raw      the per-cable opt-in (the cable's menu): adds in the knob's own units exactly as TX.patching's Add law —
//            in position on a curve that is not linear, in the curve's units on a linear one (Hz into a linear cutoff
//            = +Hz exactly; dB into a dB gain), clamped to the curve's range (wrap: not clamped; signed:
//            ±max(|min|, |max|)); into an input, added to what the input reads (the chain's signal; an unpatched
//            input's default is what it reads only while no wire reaches it). No depth (`amount` 1), no polarity.
//            Every cable into a main input, a mixer or an Audio In, and every chain link is Raw (checkWire);
//            ops::connectWire / connectNoteWire (the programmatic builders) make Raw cables. BR.AL: a FREQUENCY
//            source (a note source's Hz, an instrument group's In: the note) declares a PITCH range (wire_depth.h), so
//            a new cable from it into a knob is Depth like any other (keytracking: bipolar, ±depth over ±5 octaves).
// (TX.patching's Travel and Units laws are gone with MD.1: Depth replaced Travel — a macro mapping is a unipolar Depth
// cable from the macro's 0..1 value block — and no stock patch needed Units.)
// TX.groups-fix1: a wire may be a CHAIN LINK (`chain`): a link of a series that Ctrl+G turned into wires (In → first,
// device → next, last → Out). The lowering plans chain links before every other wire, as it plans the main path's own
// links (lower.h "Modulation wires"): a feedback loop through a grouped series keeps its automatic 1-sample delay on the
// wire that had it; into one input, chain links are summed first (as the path's signal is), then the other wires in id
// order. Ctrl+Shift+G removes exactly the chain links of its group. Nothing else differs (the views draw them as any
// wire; a wire the user draws is never one). The project file holds a chain link only where it joins one group's In
// terminal, members and Out terminal (chainLinkProblem); one whose end leaves the group in an edit is an ordinary cable
// from then on (AQ.4: apply.cpp finishChainLinks, for every command alike).
//
// TX.all-free (SPEC §15 2026-11-03 "everything is free; the chain is just cables"; main_path.h): EVERY connection of a
// track's circuit is a wire, the series included. Two more ends:
//   MAIN PORTS   `port` kMainPort ("") is its device's MAIN OUTPUT (its first `out`; a rack's output) and `param`
//                kMainPort its target's MAIN INPUT (a stock effect's first audio `in`, a meta module's chain input
//                Device::chainInput, a group's `x`, a rack's input; an instrument's main input is its notes). A wire
//                between two main ports is what the series was: a link of the main path when it lies on it.
//   SOURCE       `noteSource` + `port` kMainPort: the track's own signal — a MIDI track's notes, an audio track's clips,
//                a group's or the master's summed input, a return's sends (any track kind; the note outputs "hz", "gate",
//                "velocity" only on a MIDI track).
//   MIXER        `mixer` valid (`to` invalid, `param` kMainPort): the track's mixer input (its volume, pan, sends,
//                routing). Only from a device of that track or its own source.
// RT.1 (docs/plans/RT.md; pq/document/audio_in.h): two more ends, for recording from a track (Live's "Audio From"):
//   AUDIO IN     `recordInput` valid (`to` invalid, `mixer` invalid, `param` kMainPort): an AUDIO track's record and
//                monitor input. At most one wire into it, and none while the track's Mixer::audioIn (Ext. In) is set:
//                ONE SOURCE. It starts at any audio output in the project (a device's / group's / rack chain's output, a
//                track's own signal, a MIXER OUT); never at notes or a control ("Audio In takes audio"), never on its
//                own track or at anything its track feeds ("Audio From would create a loop"; the final pass of every
//                command, audio_in.h "Loops").
//   MIXER OUT    `mixerOut` valid (`from`, `noteSource` invalid, `port` kMainPort): a track's mixer output (after
//                volume, pan, mute; Live's Post Mixer); the master's is Resampling. Only into an Audio In.
// The audio path is the wiring; the lowering compiles it (lower.h "The main path"); a track with no path to its mixer is
// silent.
inline constexpr std::string_view kMainPort = "";
enum class WireReducer : uint8_t { Sum, Last, Highest, Lowest, Loudest };
enum class WireLaw : uint8_t { Raw, Depth };  // MD.1 (above)
inline constexpr double kDefaultWireAmount = 0.5;  // a new Depth cable's depth (half the knob's travel)
inline constexpr float kMaxWireTap = 1.0e6f;       // TL.1: |Wire::tap| (world units)
// CB.1 (user 2026-12-08: signal cables are orthogonal, "a clean easy intuitive way to shuffle and order the cabling
// around"): where the user dragged the free segments of a signal cable's orthogonal path (the project patch view;
// pq/views/circuit/ortho.h), as offsets from the automatic path — so they survive moving the blocks: `mid` the middle
// segment of a forward cable (or of a U), `first` / `rail` / `last` the three of a feedback cable (out, along, back
// in). World units at block scale 1, along the world axis the segment is free on. All zero: automatic. View only.
inline constexpr float kMaxWireRoute = 1.0e5f;
inline constexpr size_t kMaxWireRouteHops = 16;
struct WireRoute {
  float mid = 0.0f, first = 0.0f, rail = 0.0f, last = 0.0f;
  bool automatic() const noexcept { return mid == 0.0f && first == 0.0f && rail == 0.0f && last == 0.0f; }
  friend bool operator==(const WireRoute&, const WireRoute&) = default;
};

struct Wire {
  WireId id;
  DeviceId from;      // the source device (invalid for a source wire)
  std::string port;   // its output: an `out` or an export (a source wire: its note output), kMainPort: its main output
  DeviceId to;        // the target device (may be `from` itself; invalid into a mixer)
  std::string param;  // its param, or (TX.patching) one of its inputs; kMainPort: its main input (and into a mixer)
  // Depth: its depth in [−1, 1], knob travel per unit of the normalised source. Raw: always 1 (no depth).
  double amount = 1.0;
  WireReducer reducer = WireReducer::Sum;
  // TMM.10-fix2: valid: the source is this track's source (TX.all-free: a MIDI track's note source, or with port
  // kMainPort any track's own signal; see above).
  TrackId noteSource;
  WireLaw law = WireLaw::Raw;  // MD.1 (above)
  bool bipolar = false;        // MD.1: a Depth cable's polarity (runtime, as its depth); false on a Raw cable
  bool chain = false;          // TX.groups-fix1: a chain link of a grouped series (planned first; see above)
  TrackId mixer;               // TX.all-free: valid: the target is this track's mixer input (see above)
  // IG.1-2 (SPEC §15 2026-11-06 "single-signal cables"; "Instrument groups" below): a SINGLE-SIGNAL cable — the voices
  // of a per-note source are reduced at it (by `reducer`: sum, max = Highest, newest = Last), so what it feeds runs once
  // instead of per note. A cable from inside an instrument group to anything outside it reduces whatever this says (the
  // group edge is the same rule by default); inside a group a cable is per note unless this is set. Structural
  // (SetWireSignal).
  bool single = false;
  // MX.5 (user 2026-12-06: "it shouldnt be input + value when you have an input jack used"): a NORMAL — a jack's
  // default connection, as on a normalled patch-bay jack. It delivers only while no other cable reaches the same input
  // (the same `to`, `param`); any other cable into it replaces it. A cable from the In terminal of a group nothing feeds
  // (lower.h NZ.1 "unfed") does not count: it carries nothing. The lowering reports an overridden normal Inactive
  // (normalOverridden below is the document's side of the same rule). Raw, between two blocks (checkWire). The Math
  // module's typed A / B values are their jacks' normals (modules.h "the Math module").
  bool normal = false;
  // BR17.K: lowering-internal, never stored: a cable the lowering makes for a Send node (model.h "Bus nodes") — its
  // target `mixer` is the return's INPUT (its bus sum), not its mixer.
  bool bus = false;
  // TL.1 (SPEC §15 2026-11-08 "track lanes in the circuit view"): a SOURCE wire's cable leaves its track's lane (the
  // project patch view's band lane) at this x: world units from the band's left edge (band-local, so it travels with the
  // band). None: TL.7 the lane's left end. View only — never lowered, a Meta change (SetWireTap).
  std::optional<float> tap;  // |tap| ≤ kMaxWireTap
  // CB.1 (WireRoute above): its route, one per stretch it is drawn in (a wire crossing opened groups' frames is drawn
  // socket to socket: stretch 0 leaves its source); empty, or no trailing automatic entries. View only — never
  // lowered, a Meta change (SetWireRoute).
  std::vector<WireRoute> route;
  TrackId recordInput;       // RT.1: valid: the target is this audio track's Audio In (see above)
  TrackId mixerOut;          // RT.1: valid: the source is this track's mixer output (see above)
  bool depth() const noexcept { return law == WireLaw::Depth; }  // MD.1: has a depth and a polarity
  bool raw() const noexcept { return law == WireLaw::Raw; }
  bool fromNoteSource() const noexcept { return noteSource.valid(); }
  bool toMixer() const noexcept { return mixer.valid(); }
  bool toRecordInput() const noexcept { return recordInput.valid(); }  // RT.1
  bool fromMixerOut() const noexcept { return mixerOut.valid(); }       // RT.1
  // TX.all-free: a wire between two main ports (a device's or the source's main output, a device's main input or the
  // mixer): a link of the main path when it lies on it (main_path.h).
  bool mainLink() const noexcept { return port.empty() && param.empty(); }
  // Whether two wires join the same two ports (a second such wire is refused).
  bool sameEnds(const Wire& o) const noexcept {
    return from == o.from && noteSource == o.noteSource && port == o.port && to == o.to && param == o.param &&
           mixer == o.mixer && recordInput == o.recordInput && mixerOut == o.mixerOut;
  }
  friend bool operator==(const Wire&, const Wire&) = default;
};
// AQ.26 (chunk_list.h): what a project holds, sorted by id: immutable, in chunks its versions share (an edit: with(),
// without()). A wire's address is stable within a version but says nothing about its place: order wires by id.
using WireList = ChunkList<Wire>;
using WireVec = std::vector<Wire>;  // a working list: a block set's, one being made (a WireList takes it over)
// AQ.6: whether two lists hold the same cables between the same ends (their law and kind too), whatever their depths,
// polarity, reducers and routes: a depth drag makes a new list at every step, and what a view indexes by the ends (which
// controls are driven, what replaces a normal) stays through it. O(wires) compares.
bool sameWireEnds(const WireList& a, const WireList& b) noexcept;
// MX.5: whether normal `w` (Wire::normal) is replaced: another cable reaches its input (`to`, `param`; a group's main
// input "" or "x") that is not from the In terminal of an UNFED group (a free group with no cable into its main input,
// or only such cables, at any depth). The lowering's rule (it also knows a group on the path or an instrument group is
// fed); false for a wire that is no normal. O(wires) per call (× the nesting depth of the In terminals on the way).
struct Project;
bool normalOverridden(const Project& p, const Wire& w);

// ---- Block sets (GU.2; pq/document/edit_ops.h "block sets") ------------------------------------------------------
// A BLOCK SET is a piece of a track's circuit taken out of its project: blocks (a group with its members at any depth,
// racks with everything inside) and the wires among them (both ends inside the set: a member's cable into a rack's inner
// device too; never a note source's or a mixer's), with the ids they had. It is what Ctrl+C copies (ops::copyBlocks),
// Ctrl+V pastes (ops::pasteBlocks) and a group preset file holds (library_files.h). A device's group tag names a group of the set, or none (a top-level block
// of the set). GU.3: a group's panel lives on its Device (bindings by DeviceId), so a set carries it with no change of
// its own; ops::remapBlocks is the one place ids are rewritten (panel bindings join it there).
// AUTOMATION is no part of a block and stays behind, but for one kind: the bands an EQ brush made (modules_eq.h
// kBandStrokesSetting) ARE their lanes, so a set has these too, at the places in the song they had. A file has none: a preset
// is saved without such bands (ops::presetBlocks).
struct BlockSet {
  std::vector<DevicePtr> devices;  // its top-level blocks first, then what is inside them (each in list order)
  WireVec wires;                   // by id
  std::vector<LanePtr> lanes;      // what plays the painted bands among `devices` (in track order)
  bool empty() const noexcept { return devices.empty(); }
};
bool operator==(const BlockSet& a, const BlockSet& b) noexcept;
// AQ.7: blocks as the Device view copies, saves and places them: a block set and its PLACES — what of it stands in series
// (on a track's main path or in a rack chain), in signal order. A place is one top-level block of the set, or a rack's
// parallel chains (fed from one point, summed into one). The top-level blocks with no place go beside the series with
// their cables (modulation sources, a rack's macros and selector).
struct DevicePlace {
  std::vector<DeviceId> blocks;
  bool instrument = false;  // it plays the track's notes: it takes the place of the instrument where it goes
  friend bool operator==(const DevicePlace&, const DevicePlace&) noexcept = default;
};
struct DeviceSet {
  BlockSet blocks;
  std::vector<DevicePlace> places;
  bool empty() const noexcept { return blocks.empty(); }
};


// TMM.10-fix2: the outputs of a track's note source (its Hz piano roll), in the order the views draw them: the
// voice terminal each reads (pq/graph atoms `voice.*`; "hz" is the tuned pitch, as devices hear it), its label, and
// whether the terminal is a bool (gate: read as 0 / 1). Per voice; a wire into a global target reduces it.
struct NoteOutput {
  std::string_view port;   // the Wire::port
  std::string_view label;  // its name in readouts and menus
  std::string_view pin;    // drawn next to its pin (short)
  std::string_view atom;   // the voice terminal
  bool boolean = false;
  // MD.1 (wire_depth.h): its declared range (0 … 1), or BR.AL `pitch`: a frequency, normalised as a pitch (wire_depth.h
  // pitchRange: ±kPitchOctaves around middle C, in cents).
  bool pitch = false;
};
inline constexpr NoteOutput kNoteOutputs[] = {
    {"hz", "Hz", "Hz", "voice.hz", false, true},
    {"gate", "gate", "gate", "voice.gate", true},
    {"velocity", "velocity", "vel", "voice.velocity", false},
};
const NoteOutput* findNoteOutput(std::string_view port) noexcept;

struct Track;
// BR21.B ("kGroupMixSetting" above): group `group`'s Mix block in track `t` (active or not), or null.
const Device* groupMixBlockOf(const Track& t, DeviceId group) noexcept;
using TrackPtr = std::shared_ptr<const Track>;

// ---- Note input (T6.1; docs/plans/M6.md "The two note worlds"; pq/document/input_map.h) -----------------------------
// How a MIDI track turns incoming keys (a MIDI port, the computer keyboard) into note identities:
//   Keys  the key is a DEGREE of the track's tuning (PitchKind::Degree): it follows tuning signals and MOS morphs.
//   Hz    the key is a FREQUENCY (PitchKind::Cents, frozen at note-on): for instruments built on voice.hz.
// Which degree / frequency a key gives (InputKeyMap):
//   Tuning            the tuning's Scala .kbm when it carries one, else consecutive degrees from key 60 (= degree 0,
//                     equave 0). The default.
//   Consecutive       consecutive degrees from key 60, a .kbm or not.
//   TwelveTetNearest  the degree nearest to the key's 12-TET pitch (key 69 = 440 Hz).
//   TwelveTetHz       Hz mode: the key's 12-TET pitch itself (440 · 2^((k − 69)/12)); Keys mode: as TwelveTetNearest.
// In Hz mode the first three give the Hz of that degree in the track's tuning.
enum class NoteInputMode : uint8_t { Keys, Hz };
enum class InputKeyMap : uint8_t { Tuning, Consecutive, TwelveTetNearest, TwelveTetHz };
struct NoteInput {
  NoteInputMode mode = NoteInputMode::Keys;
  InputKeyMap keyMap = InputKeyMap::Tuning;
  friend constexpr bool operator==(const NoteInput&, const NoteInput&) noexcept = default;
};

// ---- Take lanes (T6.1; docs/plans/M6.md "Decisions taken") ------------------------------------------------------------
// A recording pass appends one take lane under its track (Track::takes, in display order). The track's own clips are
// the MAIN lane, the comp: ops::compRegion copies a region of a take into it as ordinary clips (ClipSlot::take names
// the take). A take lane is never lowered unless it is the track's audition take (Track::auditionTake): then its clips
// play instead of the main lane's (playedClips; a Sequence change, no compile). Its clips are of the track's kind,
// sorted by (start, id), their ids unique in the project like every clip's.
struct TakeLane {
  LaneId id;
  std::string name;
  std::vector<ClipSlot> clips;
};
bool operator==(const TakeLane& a, const TakeLane& b) noexcept;
using TakeLanePtr = std::shared_ptr<const TakeLane>;

struct Track {
  TrackId id;
  TrackKind kind = TrackKind::Midi;
  std::string name;
  Colour colour;
  TuningAssignment tuning;  // used by Midi tracks and audio clips' Steps transposes (inherited through groups)
  GrooveAssignment groove;  // GL.5: every kind (inherited through groups, to the Master groove)
  Mixer mixer;
  bool active = true;  // deactivate (`0`): structural (Q15)
  // FZ.1 (docs/plans/RB.md D2, D4; "Frozen tracks" below): MIDI and audio tracks only. Structural.
  bool frozen = false;
  std::vector<TrackPtr> children;  // Group only
  std::vector<ClipSlot> clips;     // Midi (note clips) and Audio (audio clips) only, sorted by (start, id)
  std::vector<LanePtr> lanes;      // automation lanes shown under this track
  // T4.1; TX.all-free: the track's blocks (devices, meta modules, groups and their members, racks). A SET: the signal
  // path is the wires (model.h "Modulation wires", main_path.h), never this order; the order only says where a block
  // nobody has placed is drawn and which block a tie goes to. Rack chains (inside racks) keep their list order.
  std::vector<DevicePtr> devices;
  // T6.1: how incoming keys become notes (MIDI tracks; Meta).
  NoteInput noteInput;
  // T6.1: take lanes (MIDI and audio tracks), in display order, and the one that plays instead of the main lane
  // (invalid: the main lane).
  std::vector<TakeLanePtr> takes;
  LaneId auditionTake;
  // Index of the device in `devices`, or −1.
  int32_t deviceIndex(DeviceId device) const noexcept;
  // T6.1: the take lane `id` (nullptr: none) and its index in `takes` (−1: none).
  const TakeLane* takeLane(LaneId id) const noexcept;
  int32_t takeIndex(LaneId id) const noexcept;
};
// T6.1: the clips a track plays — its audition take's, else its own (the main lane). The sequences are lowered from it.
const std::vector<ClipSlot>& playedClips(const Track& t) noexcept;
bool operator==(const Track& a, const Track& b) noexcept;

// ---- Frozen tracks (FZ.1; docs/plans/RB.md D2–D4) ------------------------------------------------------------------
// A FROZEN track (Track::frozen; MIDI and audio tracks; SetTrackFrozen) plays an app-owned render of what its own blocks
// contribute to its mixer input instead of running them (lower.h "Frozen tracks"); its mixer (volume, pan, sends, mute,
// routing) stays live. Its FROZEN CONTENT is what that render depends on and an edit may not touch while it is frozen
// (apply refuses the whole command, "Frozen: unfreeze to edit"; one rule after every command, not per command):
//   its blocks (Track::devices: added, removed, moved, any value, curve, name, group, panel), its clips and their notes
//   (main lane and take lanes, the audition take), its DEVICE LANES (automation of its blocks' params and of the
//   amounts of wires into them: isDeviceParamKind), and its OWN WIRES (ownedByFrozen below).
// Everything else stays editable: its mixer and mixer lanes, mute / solo / arm, sends, output, name, colour, activation,
// its place in the tree, deleting it, Unfreeze — and what reaches it from OUTSIDE: tempo (a warp-Off clip re-synced to
// the new tempo map is not an edit of it), tunings (with the degrees its notes get in a tuning that has another number of
// notes now: TW.1), cables from other tracks into its blocks or its mixer; the render
// is re-made for those (D3), the track plays live meanwhile. A command that unfreezes the track (or freezes it) may
// edit it in the same step: the rule compares the tracks frozen before AND after.
// Track `t`'s own wires: both ends on it — from one of its blocks or its own source, into one of its blocks or its
// mixer. Wires are compared without their view-only tap and route (SetWireTap / SetWireRoute stay allowed).
bool ownedByFrozen(const Track& t, const Wire& w) noexcept;
// Whether the frozen content of `a` and `b` (the same track in two snapshots) is equal, wires aside (shared subtrees
// are not descended into).
bool sameFrozenContent(const Track& a, const Track& b) noexcept;

// A track with no blocks and no wires (it plays nothing: ops::createTrack wires its source to its mixer, a MIDI track
// through the default instrument; builders wire their tracks with ops::wireSeries).
Track makeTrack(TrackId id, TrackKind kind, std::string name);

// ---- Timeline (SPEC §9.2) --------------------------------------------------------------------------------------

struct Timeline {
  std::vector<TempoPoint> tempo{TempoPoint{}};
  std::vector<TimeSigChange> signatures{TimeSigChange{}};
  TempoMap tempoMap;   // built from `tempo`
  TimeSigMap sigMap;   // built from `signatures`
};
bool operator==(const Timeline& a, const Timeline& b) noexcept;

struct Locator {
  LocatorId id;
  Ticks tick = 0;
  std::string name;
  friend bool operator==(const Locator&, const Locator&) = default;
};

struct LoopRegion {
  Ticks start = 0;
  Ticks end = 4 * kTicksPerWhole;
  bool enabled = false;
  friend constexpr bool operator==(const LoopRegion&, const LoopRegion&) noexcept = default;
};

// T6.1: the punch-in / punch-out region (Live's): while enabled, recording writes only inside [in, out). 0 <= in < out.
struct PunchRegion {
  Ticks in = 0;
  Ticks out = 4 * kTicksPerWhole;
  bool enabled = false;
  friend constexpr bool operator==(const PunchRegion&, const PunchRegion&) noexcept = default;
};

// T6.1: the project's record settings (Meta; T6.6: the link hands the metronome's settings to the engine).
//   countInBars      0, 1, 2 or 4 bars of count-in before recording starts
//   metronome        the click on; metronomeDb its level ([kMinVolumeDb, kMaxVolumeDb])
//   metronomeCue     T6.6: the click plays on the output's cue pair (Preferences: Cue Output) instead of the main pair
//   overdub          note recording merges into the main-lane clip under it instead of making a take
//   recordQuantize   recorded note starts snap to this grid (ticks; 0: off), [0, kTicksPerWhole]
//   automationArm    AR.1 (Live's Automation Arm): while recording, moving an automatable parameter writes its lane
struct RecordSettings {
  uint8_t countInBars = 0;
  bool metronome = false;
  float metronomeDb = -6.0f;
  bool overdub = false;
  Ticks recordQuantize = 0;
  bool metronomeCue = false;  // T6.6 (last: positional initialisers keep their meaning)
  bool automationArm = true;  // AR.1 (after metronomeCue for the same reason)
  friend constexpr bool operator==(const RecordSettings&, const RecordSettings&) noexcept = default;
};

// ---- Control mappings (VP.9, SPEC §9.7: MIDI Map mode) ----------------------------------------------------------
// A MIDI controller (a CC, the pitch wheel, channel pressure, or a key's velocity) moving a param. Meta (no compile): the
// playback link lowers the list into the live input's route image (pq/engine/live_input.h "Control mappings"), which
// writes the param on the audio thread; the document follows (one undo step per controller gesture).
//   port      the MIDI input port's name ("": any open port)
//   channel   1 … 16, 0: any
//   source    Cc (number = the controller), PitchBend, ChannelPressure (number 0), NoteVelocity (number = the key)
//   target    MM.1: ANY automatable param (isAutomatable): a device param (owner = the device, target =
//             deviceParamHash(param); `param` its name — plugin params "p<id>" too), a track's volume / pan / activator
//             / send, a wire's amount, a tuning's reference / equave / generator (the MOS circle's hardness slider is a
//             view of the generator) / period / stretch, a groove's hardness / swing / mode. `param` is empty for
//             every kind but DeviceParam. One mapping per target (a new learn replaces it); one source may drive
//             several targets (a learn onto another target keeps the first).
//   min, max  the range [0, 1] the controller sweeps, in the param's POSITION — a device param's knob position; any
//             other param's position on its automation lane (views::paramDisplay: volume as the fader, a frequency
//             log, a generator across its MOS and sister) — min > max: inverted
//   takeover  Pickup: nothing moves until the controller passes the param's value; Scale: the param moves toward the
//             controller's end proportionally until they meet (Live's Value Scaling); None: the param jumps
//   encoding  MM.1: a CC's values as Absolute (0 … 127), or a RELATIVE encoder's steps: TwosComplement (1 … 63 up,
//             127 … 65 down: 128 − v) or BinaryOffset (65 … 127 up, 63 … 0 down, around 64); a relative step moves the
//             position by 1/127 of the range per unit (no takeover: it starts where the param is)
enum class ControlSourceKind : uint8_t { Cc, PitchBend, ChannelPressure, NoteVelocity };
enum class ControlTakeover : uint8_t { Pickup, Scale, None };
enum class ControlEncoding : uint8_t { Absolute, TwosComplement, BinaryOffset };
struct ControlMapping {
  std::string port;
  uint8_t channel = 0;
  ControlSourceKind source = ControlSourceKind::Cc;
  uint8_t number = 0;
  ParamRef target{ParamKind::DeviceParam, 0, 0};
  std::string param;
  double min = 0.0, max = 1.0;
  ControlTakeover takeover = ControlTakeover::Pickup;
  ControlEncoding encoding = ControlEncoding::Absolute;
  friend bool operator==(const ControlMapping&, const ControlMapping&) = default;
};
using ControlMappingList = std::vector<ControlMapping>;  // sorted by target, unique targets
// A device param's mapping (min 0, max 1, Pickup, Absolute) from `source`.
ControlMapping controlMappingFor(DeviceId device, std::string_view param, std::string port, uint8_t channel,
                                 ControlSourceKind source, uint8_t number);
// MM.1: any param's (`param`: a device param's name, else ignored).
ControlMapping controlMappingFor(const ParamRef& target, std::string_view param, std::string port, uint8_t channel,
                                 ControlSourceKind source, uint8_t number);
// MM.1: whether what `r` names exists in `p` (its device, track, wire, tuning of a kind the param applies to, groove); a
// mapping onto one that does not is refused, and leaves when it goes. AQ.4: a send exists from its track to every return
// it can feed, also at -inf, where the document stores none; a groove's param exists with its groove, sections or not.
bool paramTargetExists(const Project& p, const ParamRef& r) noexcept;
// "CC 21", "Pitch Bend", "Pressure", "Note C3 (60)"; with the channel when one is set ("CC 21 · ch 2").
std::string controlSourceLabel(const ControlMapping& m);

// ---- Project ---------------------------------------------------------------------------------------------------

using TuningList = std::vector<TuningSlotPtr>;
using GrooveList = std::vector<GrooveSlotPtr>;
using LocatorList = std::vector<Locator>;

// OS.1: Project::loopOversample's default and its choices (factors).
inline constexpr uint8_t kDefaultLoopOversample = 8;
inline constexpr uint8_t kLoopOversampleChoices[] = {1, 2, 4, 8, 16};
bool validLoopOversample(uint32_t factor) noexcept;  // one of kLoopOversampleChoices

struct CircuitPlaces;  // circuit_places.h

struct Project {
  std::shared_ptr<const Timeline> timeline;
  std::shared_ptr<const TuningList> tunings;    // never empty
  TuningId defaultTuning;                       // TU.3: one of `tunings`; what a top-level Inherit resolves to
  std::shared_ptr<const GrooveList> grooves;    // GL.5: never empty, sorted by id
  GrooveId masterGroove = kMasterGrooveId;      // GL.5: one of `grooves`; what a top-level Inherit resolves to
  std::shared_ptr<const LocatorList> locators;  // sorted by (tick, id)
  LoopRegion loop;
  std::vector<TrackPtr> tracks;   // the track tree (Midi + Audio + Group, nested)
  std::vector<TrackPtr> returns;  // Return tracks
  TrackPtr master;
  std::shared_ptr<const WireList> wires;  // T4.7: modulation wires, sorted by id (null: none)
  std::shared_ptr<const SampleList> samples;  // T5.3: the sample table, sorted by id (null: none)
  PunchRegion punch;      // T6.1
  RecordSettings record;  // T6.1
  std::shared_ptr<const ControlMappingList> controlMappings;  // VP.9 (null: none)
  // VP.11 (ARCHITECTURE "Plugin hosting" → MTS-ESP): the track whose key map the MTS-ESP master publishes as the
  // default table; invalid (or not a MIDI track of the project): the project's default tuning (Project::defaultTuning)
  // through the default note input. Not checked against the tracks: a deleted track falls back to the default.
  TrackId mtsEspSource;
  // LK.1 (Live's Lock Envelopes; SPEC §9.6): false (the default) = a clip moved, nudged, copied, duplicated or pasted
  // on its track takes the automation of its range with it; true = the envelopes stay where they are in time.
  bool lockEnvelopes = false;
  // OS.1 (ARCHITECTURE "Oversampling" → "Feedback loops"): the most a module's AUTOMATIC oversampling (the Wavetable's
  // os = auto: ×16 with a live warp / sync) runs at when a per-sample feedback loop runs through it — the whole loop
  // runs at that rate, so it sets the loop's CPU. 1 (Off: the base rate), 2, 4, 8 or 16 (the module's own factor).
  // Oversampling a user chose (an oversampled group, a Math module's, a Wavetable's os ×n) is never changed. Saved
  // with the song (it changes the sound; renders reproduce it); a change recompiles.
  uint8_t loopOversample = kDefaultLoopOversample;
  // IS.7 (circuit_places.h): what the user moved in the circuit view's layouts (null: nothing). View only: never lowered,
  // never heard.
  std::shared_ptr<const CircuitPlaces> circuitPlaces;
};
// Deep equality (pointer-equal subtrees are not descended into).
bool operator==(const Project& a, const Project& b) noexcept;

using Snapshot = std::shared_ptr<const Project>;

// 120 BPM, 4/4, one main tuning "Tuning A" (12-EDO), the Master groove (defaultMasterGroove), a master track wired from its input to its mixer (TX.all-free; `wireMaster`
// false: unwired, for builders that reproduce an older file's ids and wire every track at the end with
// ops::wireSeries, as the schema 16 → 17 migration does), no other tracks. Ids are drawn from `ids`.
Snapshot makeDefaultProject(IdSource& ids, bool wireMaster = true);

// Largest raw id used by any entity (for IdSource::reserveThrough after loading). Visits every note.
uint32_t maxEntityId(const Project& p);

// ---- Lookups ---------------------------------------------------------------------------------------------------

// Groups may nest up to this depth (the top level counts as 1). Bounds TrackPath to a fixed array.
inline constexpr uint32_t kMaxTrackDepth = 32;

enum class TrackList : uint8_t { Main, Returns, Master };
// Position of a track: which list, then the child index at each level.
struct TrackPath {
  TrackList list = TrackList::Main;
  uint32_t depth = 0;
  std::array<uint32_t, kMaxTrackDepth> index{};
  TrackPath parent() const noexcept {
    TrackPath p = *this;
    p.depth = depth > 0 ? depth - 1 : 0;
    return p;
  }
};

std::optional<TrackPath> findTrack(const Project& p, TrackId id) noexcept;
const Track& trackAt(const Project& p, const TrackPath& path) noexcept;
const Track* findTrackPtr(const Project& p, TrackId id) noexcept;
// The group containing the track (nullptr at the top level or for returns/master).
const Track* parentOf(const Project& p, const TrackPath& path) noexcept;

const TuningSlot* findTuning(const Project& p, TuningId id) noexcept;
// TU.3: the project's default tuning (what a top-level Inherit resolves to; nullptr only in an invalid project).
const TuningSlot* defaultTuningOf(const Project& p) noexcept;
// GL.5: a groove by id (nullptr: none), the Master, and the groove a track uses (its assignment resolved: Inherit
// through its parent groups to the Master; nullptr: Off, or no such track). Enabled or not: a disabled groove is
// still the one its tracks edit; it plays straight (RegionWarps).
const GrooveSlot* findGroove(const Project& p, GrooveId id) noexcept;
const GrooveSlot* masterGrooveOf(const Project& p) noexcept;
const GrooveSlot* trackGroove(const Project& p, TrackId t) noexcept;
const GrooveSlot* trackGroove(const Project& p, const TrackPath& path) noexcept;
// The tracks using groove `g` (resolved as trackGroove), in tree order.
std::vector<TrackId> grooveUsers(const Project& p, GrooveId g);
// Index of the clip in track.clips, or −1.
int32_t findClipIndex(const Track& t, ClipId id) noexcept;
// The track holding device `id` (nullptr: none) and the device.
struct DeviceLoc {
  const Track* track = nullptr;
  const Device* device = nullptr;
  uint32_t index = 0;  // in track->devices
  // The list holding the device.
  const std::vector<DevicePtr>& list() const noexcept;
};
DeviceLoc findDevice(const Project& p, DeviceId id) noexcept;
// How often this thread has searched a project for a device (findDevice: O(its blocks); ViewContext::findDevice has an index): tests count it.
uint64_t deviceSearches() noexcept;
// Visits every device of a list: f(const Device&). (GU.9: no device holds others; a group's members are in its list.)
template <class F>
void forEachDeviceIn(const std::vector<DevicePtr>& list, F&& f) {
  for (const DevicePtr& d : list) f(*d);
}
// T4.7: the project's wires (an empty list when it has none) and one by id (nullptr: none).
const ControlMappingList& controlMappingsOf(const Project& p) noexcept;  // VP.9
const ControlMapping* findControlMapping(const Project& p, const ParamRef& target) noexcept;
const WireList& wiresOf(const Project& p) noexcept;
const Wire* findWire(const Project& p, WireId id) noexcept;
// T4.18: the track an automation lane of a device-kind param lives on (isDeviceParamKind): the track holding the
// device (DeviceParam) or the wire's target device (WireAmount: its amount is a param of
// the target's track patch); nullptr when that entity is gone. Lanes follow it: a command that moves or removes a
// device or wire moves the lanes to the new home track or removes them in the same step (apply.cpp).
const Track* laneHome(const Project& p, const ParamRef& r) noexcept;
// T5.3: the project's sample table (an empty list when it has none) and one entry by id (nullptr: none).
const SampleList& samplesOf(const Project& p) noexcept;
const SampleRef* findSample(const Project& p, SampleId id) noexcept;

// The tuning a track (and optionally one of its clips) plays in, following Inherit up the group chain. nullptr if a
// Main reference is dangling (commands never produce that).
const TuningDef* effectiveTuning(const Project& p, const TrackPath& path, const NoteClip* clip = nullptr) noexcept;

// Visits every track (main tree depth-first, then returns, then master): f(const Track&, const Track* parent).
template <class F>
void forEachTrack(const Project& p, F&& f) {
  struct Walk {
    F& f;
    void operator()(const std::vector<TrackPtr>& list, const Track* parent) {
      for (const TrackPtr& t : list) {
        f(*t, parent);
        (*this)(t->children, t.get());
      }
    }
  } walk{f};
  walk(p.tracks, nullptr);
  walk(p.returns, nullptr);
  if (p.master) f(*p.master, static_cast<const Track*>(nullptr));
}

// T6.1: every clip slot of a track: its main lane, then its take lanes.
template <class F>
void forEachClipSlot(const Track& t, F&& f) {
  for (const ClipSlot& sl : t.clips) f(sl);
  for (const TakeLanePtr& l : t.takes)
    for (const ClipSlot& sl : l->clips) f(sl);
}

// Visits every device of the project: f(const Device&, const Track&).
template <class F>
void forEachDevice(const Project& p, F&& f) {
  forEachTrack(p, [&](const Track& t, const Track*) {
    forEachDeviceIn(t.devices, [&](const Device& d) { f(d, t); });
  });
}

}  // namespace pq::doc
