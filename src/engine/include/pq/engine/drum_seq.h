#pragma once

// DR.3 (docs/plans/DR.md "Shape in pqdaw"): the DRUM SEQUENCER note stage — notes in, drum notes out. A held note is
// its GATE; while one is held it plays the pattern the kernel (pq/engine/drum_pattern.h drumBar) makes for each bar,
// as notes on the keys of a drum kit's pads (the Drum Sampler's role tags, pq/document/drum_kit.h).
//
// ---- The gate --------------------------------------------------------------------------------------------------------
// Any held note (up to kDrumSeqMaxGate; more are ignored). The gate STARTS with the first one: that bar is bar 0 of the
// phrase (fills end and crashes start phrases counted from there), and what is left of that bar's pattern plays. The
// velocity of the newest held note scales Density (velocity kDrumGateFullVelocity = a drawn note's default plays the
// knob's value; harder is busier — the counts only: whether the Hat or the Ride keeps time is the knob's alone,
// DrumParams::gate). Releasing the last note stops new drum notes at once (one-shots ring out). The gate notes
// themselves are not passed on; AllNotesOff / AllSoundOff are.
//   A gate that starts up to kDrumGateGraceMs before a bar line starts with that next bar (nothing plays until the
//   line); one that starts up to kDrumGateGraceMs after a step still plays that step, at once — so a key pressed a
//   little early or late keeps its downbeat.
//
// ---- The cycle and its figure ----------------------------------------------------------------------------------------
// The pattern is decided on STEPS; the track's groove decides when they sound.
//   Song clock   the cycle is the BAR at the playhead's written tick (StageClock::signatures; R⁻¹ of the played tick).
//                Its steps are the divisions of the track's groove section there (DrumSeqImage::sections: a section's
//                period cut in its n divisions, each with its length class):
//                  the period divides the bar and the bar starts a period   the periods tiled over the bar
//                  the period is k bars and the bar starts on its bar grid  the cycle is the whole PERIOD (k bars, its
//                                                                           beats k × the bar's; counted as one bar
//                                                                           of the phrase)
//                  anything else, or no section there                       straight 16ths of the bar
//                (more than kDrumMaxSteps steps or kDrumMaxBeats beats: straight 16ths too; "no section there"
//                includes a bar a section starts in the middle of: a section counts from the first bar it holds the
//                start of). A step's written tick u sounds at song tick R(u) — StageClock::warp, the track's region
//                warp, real-valued on its piece: the one place the groove is applied (with its amount) — and the
//                DrumFigure handed to drumBar carries those PLAYED phases, so the kernel's short / long gaps are what
//                is heard. The straight 16ths are NOT the groove's steps, so they are played unwarped (u sounds at u:
//                no 16th is interpolated between the nodes of a groove it is not a division of).
//                GL.6: the groove is the section's metric grid (pq/document/groove.h "Layers": the bar layer's N beats,
//                each cut in the beat layer's n sub-beats); the steps are its N · n (doc::grooveLayersFigure), the
//                figure's played phases are through both layers (StageClock::warp), and each drum SOUNDS through the
//                layers its Follow names (DrumSeqParams::follow: StageClock::warpOf — defaults Kick, Snare = Bar, every
//                other drum Both).
//                The frame's beats are the SECTION's N (tiled periods: N per period; a lone beat layer: 1 per beat) —
//                else the bar's from its signature — halved while even and above kDrumMaxBeats (an odd count above it
//                is capped: DrumCycleShape::capped, the panel says so).
// ---- Grouping (GL.6) ---------------------------------------------------------------------------------------------------
// The frame's beat groups come from the table of its beat count (pq/core/meter_grouping.h) by the Grouping param:
// Auto the conventional grouping (a bar of x/8, x a multiple of 3, in threes), Vary a seeded item of the list per
// phrase (the phrase index floor(barInPhrase / Phrase), the Seed: drumGroupingIndex), else the list's item. An UNEQUAL
// grouping (2+2+3) is an additive metre: DrumAccent::Starts (kick and snare alternate over the group starts). The
// sub steps inside each beat (DrumCycleShape::sub > 1) are grouped too — the count's inner default (the jati: 5 =
// 3+2, 7 = 3+2+2), varied with the bar's under Vary — and an unequal inner grouping accents its later starts
// (DrumFrame::subGroups).
//   Free clock   (transport stopped) bars of StageClock::beatsPerBar at StageClock::bpm from the gate's start, straight
//                16ths.
// An event of the bar sounds at its step's played time (an ornament: between its step's played ends, by its
// parentFrac) + its offsetMs (humanise, flams). Offsets may be negative, so a bar is built kDrumSeqLookaheadMs BEFORE
// it starts; the first bar of a gate is built at the gate's start. drumBar runs once per bar on the audio thread (bench
// "drum/…": ≈ 11 µs a typical bar, ≈ 80 µs the worst), into storage the stage owns — plus once per live change.
// ---- Live changes (DF.1) ---------------------------------------------------------------------------------------------
// Every change is heard at once: when anything a queued bar was built from differs at a block — a param as the bar
// reads it (a mapped slot or cable: knob, automation, modulation; a slot that moves without changing the param is no
// change), the gate's velocity (the newest held note), a new image (kit, sections: the mailbox, or an adopted chain's
// other image), the region warps (a groove edit: StageClock::warp / warpBar / warpBeat views of another pool) — the
// running bar is built again (and the bar built ahead, if there is one) with the SAME bar of the phrase and carry, so
// the same seed: what did not change plays as it would have. Of the rebuilt bar only the events that sound at or after
// the playhead are queued, minus every note already handed out (a flam or a negative Nudge sounds ahead of its step:
// each note-on of the two bars is recorded and matched once — bar, key, step, place); what was queued and is not in
// the new bar is withdrawn (the queue holds only notes not yet sounded). Cost: at most one rebuild per block, and
// under a control that keeps moving at most one per kDrumSeqLiveMs (the last value is always built; a bar due in the
// block is built on current values regardless); an unmoved block costs one load + compare per mapped slot.
// (A tempo / signature edit is the retime below, not a rebuild.)
// A locate, a stop or a start while the gate is held restarts the phrase there (as a new gate). A LOOP WRAP
// (ClockSegment::wrap) does not: the bar at the loop start is the next bar of the phrase and takes what the last bar
// tells it (DrumCarry: a fill lands, an anticipated crash is held through the 1), so a loop shorter than the Phrase
// still reaches its fills (a wrap in the middle of a bar: the next bar of the phrase too, with nothing carried). A
// tempo or signature edit while playing (StageClock::remapped) RE-TIMES what is queued — the rest of the running bar
// and the bar built ahead keep their pattern and move to the new map; what has sounded is not played again, what has
// not is not lost. (A bar whose steps the edit changed — a new signature — is built again from the playhead on.)
//
// ---- Output ----------------------------------------------------------------------------------------------------------
// One NoteOn per event whose role has a pad (DrumSeqKit: Tom high → low by tomIndex, Perc / Perc2 the first / second
// Perc pad, every other role its first pad; a role without a pad is dropped: no kit = silence): key = the pad's key
// (NoteEvent::key → voice.key), hz = that key's 12-TET pitch, velocity = the event's; its NoteOff kDrumSeqGateMs later
// (a key that is struck again first is released at that frame). Ids: stageNoteId(index, n). Hat choke is the
// sampler's choke group.
//
// ---- Realtime --------------------------------------------------------------------------------------------------------
// process: no allocation, no lock; bounded work — per block the due events and the live check (one compare per mapped
// slot), once per bar drumBar plus one pass over its ≤ kDrumMaxEvents events (an insertion into the time-ordered
// queue), a live rebuild ≤ 2 of those plus the fired-note match. An idle stage (no gate, nothing pending) returns
// after two loads. Every buffer is in the stage object (≈ 150 KiB), allocated when the chain is built.

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "pq/core/note_stage_status.h"
#include "pq/core/time.h"
#include "pq/core/time_warp.h"
#include "pq/engine/drum_pattern.h"
#include "pq/engine/note_events.h"
#include "pq/engine/note_stage.h"
#include "pq/engine/stage_mailbox.h"

namespace pq::engine {

inline constexpr uint32_t kDrumSeqMaxGate = 16;       // held gate notes tracked
inline constexpr uint32_t kDrumSeqMaxToms = 16;       // Tom pads of a kit
inline constexpr double kDrumSeqGateMs = 50.0;        // a drum note's length (pads are one-shots: it changes no sound)
inline constexpr double kDrumSeqLookaheadMs = 180.0;  // a bar is built this long before it starts (> the largest
                                                      // negative offset: a flam ≈ −78 ms, humanise ≈ −35 ms, DS.2's
                                                      // Nudge −50 ms)
inline constexpr double kDrumGateGraceMs = 40.0;      // a gate this close to a bar line / a step still gets it
inline constexpr double kDrumWrapSlackMs = 2.0;       // a loop end / start this close to a bar line is on it
inline constexpr double kDrumSeqLiveMs = 10.0;        // DF.1: live rebuilds under a moving control at most this often
inline constexpr float kDrumGateFullVelocity = 100.0f / 127.0f;  // the gate velocity that plays Density as set

// One groove section of the track (doc::GrooveSection → doc::grooveLayersFigure): [start, end) in written song ticks,
// its period (cycles anchored at start) and the period's n steps — written start ticks inside the period (src[0] = 0,
// ascending) and length classes (0 = L / the only class, 1 = s); GL.6: the period's beats (the groove's N; 0: the
// signature's, as before GL.6) and the steps per beat (n = beats · sub).
struct DrumSeqSection {
  Ticks start = 0, end = 0, period = 0;
  int32_t n = 0;
  int32_t beats = 0, sub = 1;
  std::array<Ticks, kDrumMaxSteps> src{};
  std::array<uint8_t, kDrumMaxSteps> cls{};
  friend bool operator==(const DrumSeqSection&, const DrumSeqSection&) = default;
};

// The kit: per DrumRole the key of its pad (−1: none; Perc2 = the second Perc pad), and the Tom pads high → low.
struct DrumSeqKit {
  std::array<int16_t, kDrumRoleCount> key;
  std::array<int16_t, kDrumSeqMaxToms> tomKey{};
  uint8_t toms = 0;
  constexpr DrumSeqKit() noexcept : key{} {
    for (int16_t& k : key) k = -1;
  }
  DrumKitShape shape() const noexcept;                 // what drumBar is told. RT-safe
  int16_t keyOf(const DrumEvent& e) const noexcept;   // −1: the role has no pad. RT-safe
  bool empty() const noexcept;                         // no pad at all. RT-safe
  friend bool operator==(const DrumSeqKit&, const DrumSeqKit&) = default;
};

// What the playback link publishes for a Drum Sequencer (built off the audio thread, read-only on it; a new one
// reaches a running stage through its DrumSeqMailbox and rebuilds its running bar: "Live changes").
struct DrumSeqImage {
  std::vector<DrumSeqSection> sections;  // by start, not overlapping
  DrumSeqKit kit;
  friend bool operator==(const DrumSeqImage&, const DrumSeqImage&) = default;
};
using DrumSeqMailbox = StageMailbox<DrumSeqImage>;

// The stage's settings: the kernel's params, the Grouping (GL.6: kDrumGroupingAuto / Vary / FirstItem + k) and (GL.1)
// per drum the groove layers it follows (DrumSeqParamId::FollowKick …).
struct DrumSeqParams {
  DrumParams pattern;
  int32_t grouping = kDrumGroupingAuto;
  std::array<WarpFollow, kDrumRoleCount> follow = [] {
    std::array<WarpFollow, kDrumRoleCount> f{};
    for (int32_t r = 0; r < kDrumRoleCount; ++r) f[static_cast<size_t>(r)] = drumDefaultFollow(static_cast<DrumRole>(r));
    return f;
  }();
  // DS.2: per DrumRole its Level (velocity × this, 0 … 2) and Nudge (ms added to its notes' times, ± kDrumNudgeMaxMs).
  std::array<float, kDrumRoleCount> level = drumFilled(1.0f);
  std::array<float, kDrumRoleCount> nudgeMs = drumFilled(0.0f);
  // DS.4: per DrumRole its pitch (cents on every note), variation (± cents, seeded), fill ramp (cents at a fill's end),
  // bend (cents a note glides by) and bend time (ms). All 0 (bend time aside): every note at drumKeyHz(key), no glide.
  std::array<float, kDrumRoleCount> pitchCents = drumFilled(0.0f);
  std::array<float, kDrumRoleCount> pitchVar = drumFilled(0.0f);
  std::array<float, kDrumRoleCount> fillCents = drumFilled(0.0f);
  std::array<float, kDrumRoleCount> bendCents = drumFilled(0.0f);
  std::array<float, kDrumRoleCount> bendMs = drumFilled(kDrumBendDefMs);
  friend bool operator==(const DrumSeqParams&, const DrumSeqParams&) = default;
};
// DS.4: the cents a note of the stage is played at (its drum's pitch, the seeded variation, the fill ramp): `role`'s
// values in `p`, the note's `index` among its drum's notes of the bar, `fillAt` its place in the bar's fill (0 at the
// fill's first note … 1 at the bar's end; < 0: not in a fill), the bar of the phrase and the Seed (`seed`). 0 exactly
// when the role's values are 0. RT-safe.
float drumNoteCents(const DrumSeqParams& p, DrumRole role, int32_t index, float fillAt, int32_t barInPhrase, int32_t seed) noexcept;
// One param by id (DrumSeqParamId::Grouping, the Follows, Levels and Nudges here, the rest setDrumSeqParam). RT-safe.
void setDrumSeqStageParam(DrumSeqParams& p, DrumSeqParamId id, float value) noexcept;

// The cycle at a written song tick: where it starts, how long it is, its steps (written ticks from its start, length
// classes) and its beats — the rule under "The cycle and its figure". `signatures` null: 4/4. RT-safe.
struct DrumCycleShape {
  Ticks start = 0, length = 0;
  int32_t n = 0, beats = 4;
  int32_t sub = 1;        // GL.6: steps per beat (n = beats · sub) when the steps are a section's grid; else 1
  std::array<Ticks, kDrumMaxSteps> src{};
  std::array<uint8_t, kDrumMaxSteps> cls{};
  bool straight = false;  // the straight 16ths (no section's steps): played unwarped
  bool compound = false;  // the bar is x/8 with x a multiple of 3: Groups Auto is threes
  bool capped = false;    // the bar has more beats than kDrumMaxBeats (after halving): the frame reads 16
};
void drumCycleAt(const DrumSeqImage& image, const TimeSigMap* signatures, Ticks tick, DrumCycleShape& out) noexcept;
// The straight default: 16ths of a bar of `length` ticks (straight set; compound, capped cleared). RT-safe.
void drumStraightCycle(Ticks start, Ticks length, int32_t beats, DrumCycleShape& out) noexcept;
// The frame's beats of a bar with `numerator` beats (halved while even and above kDrumMaxBeats, then capped:
// drumFrameBeatsCapped says whether the cap cut it). RT-safe.
int32_t drumFrameBeats(int64_t numerator) noexcept;
bool drumFrameBeatsCapped(int64_t numerator) noexcept;
// GL.6: which item of `count`'s grouping list Grouping value `grouping` plays in phrase `phrase` (`inner`: the
// grouping inside a beat; Auto: groupingDefault; Vary: a draw from Seed and phrase; an item past the list: Auto). RT-safe.
int32_t drumGroupingIndex(int32_t grouping, int32_t count, bool inner, bool compound, int32_t seed, int32_t phrase) noexcept;
// The kernel's frame groups of `beats` for item `index` of its list (pq::grouping; beats > kDrumMaxBeats: none fit,
// autoDrumGroups). RT-safe.
DrumGroups drumGroupsOf(int32_t beats, int32_t index) noexcept;
// GL.6: the frame drumSeqBar hands the kernel for a cycle of `beats` beats × `sub` steps per beat (`steps` steps;
// `compound`: a bar of x/8 in threes) at bar `barInPhrase` of the gate (its phrase: Vary's draw) — the beat groups and
// their DrumAccent, the grouping inside the beats ("Grouping" above), `barMs`. RT-safe.
DrumFrame drumSeqFrame(int32_t beats, int32_t sub, bool compound, int32_t steps, const DrumSeqParams& params,
                       int32_t barInPhrase, double barMs) noexcept;
// The played song tick of written tick `q` of `shape`: through `warp` (drumPlayedTick), or `q` itself for the
// straight 16ths. RT-safe.
double drumStepTick(const DrumCycleShape& shape, const TimeWarp& warp, Ticks q) noexcept;
// The played song tick (real-valued on R's linear piece, exact at its knots) of written tick `q` through region warp
// `warp` — where a step sounds. RT-safe.
double drumPlayedTick(const TimeWarp& warp, Ticks q) noexcept;
// ONE BAR as the stage plays it (the stage and the panel's pattern view both call this: DR.4): the figure of `shape`
// from its steps' played positions `stepAt` (shape.n + 1 values in any one unit — samples, ticks —, the last the
// cycle's end), the frame (shape.beats, the Groups preset, `barMs`), DrumParams::gate = gateVelocity /
// kDrumGateFullVelocity (the counts' scale; the Ride switch reads the knob), the kit's shape → drumBar into `out`
// (`fig`: the figure it used). False (nothing run, out.count 0): no kit, or the positions do not span time. RT-safe.
bool drumSeqBar(const DrumCycleShape& shape, const double* stepAt, double barMs, const DrumSeqParams& params,
                float gateVelocity, const DrumSeqKit& kit, int32_t barInPhrase, DrumCarry& carry, DrumFigure& fig,
                DrumBar& out) noexcept;
// The 12-TET pitch of a MIDI key (69 = 440 Hz). RT-safe.
float drumKeyHz(int32_t key) noexcept;

// One generated note-on (its id in the stage's id space), the gate note it plays under (the source's event id) and
// its key: OFFLINE ONLY (the roll preview, Flatten: pq/app/note_stage_render.h).
struct DrumTraceNote {
  uint32_t id = 0, source = 0;
  int16_t key = -1;
};

class DrumSeqStage final : public NoteStage {
public:
  struct Mapping {
    DrumSeqParamId id;
    uint32_t param;  // index into NoteStageBlock::params (out of range: ignored)
    // The slot's value v gives the field offset + scale · v (knob positions: scale = max − min, offset = min).
    float scale = 1.0f, offset = 0.0f;
    bool add = false;  // adds NoteStageBlock::mods[param] (a bus value, in the param's units) to the id's value
  };
  // Non-RT. `params`: the values of every param (DS.2: a mapped one is read from its slot while the gate is held — DF.1:
  // checked every block, a change rebuilds the running bar); `image`: the figures and kit it starts with (null: none — straight 16ths, no kit); `box`
  // (optional): where later ones arrive; `status` (optional): what the device panel reads (step fields: lane[0] the
  // bar in the phrase, position the step, pulsePhase the step's place in the bar; −1 idle).
  explicit DrumSeqStage(const DrumSeqParams& params = {}, std::vector<Mapping> map = {},
                        std::shared_ptr<const DrumSeqImage> image = {}, std::shared_ptr<DrumSeqMailbox> box = {},
                        std::shared_ptr<NoteStageStatus> status = {});
  ~DrumSeqStage() override;
  void setIndex(uint32_t index) override;

  // One block (what the chain calls). RT-safe.
  bool process(const NoteStageBlock& block, const EventList& in, EventBuffer& out) noexcept;
  // OFFLINE ONLY: every generated note-on appends its DrumTraceNote (allocates). Null: nothing is recorded.
  void setTrace(std::vector<DrumTraceNote>* trace) noexcept;
  const DrumSeqParams& params() const noexcept { return params_; }
  uint32_t heldCount() const noexcept;     // RT-safe
  uint64_t barsBuilt() const noexcept;     // drumBar runs so far. RT-safe
  uint64_t liveRebuilds() const noexcept;  // DF.1: live rebuilds so far ("Live changes"). RT-safe

private:
  struct State;
  static bool processStage(void* self, const NoteStageBlock& block, const EventList& in, EventBuffer& out) noexcept;
  static void flushStage(void* self, uint32_t frame, EventBuffer& out, EventBuffer& held) noexcept;
  static void adoptStage(void* self, void* old) noexcept;
  DrumSeqParams params_;
  std::vector<Mapping> map_;
  std::shared_ptr<const DrumSeqImage> first_;  // (kept for the stage's life)
  std::shared_ptr<DrumSeqMailbox> box_;
  std::shared_ptr<NoteStageStatus> status_;
  std::unique_ptr<State> s_;
};

}  // namespace pq::engine
