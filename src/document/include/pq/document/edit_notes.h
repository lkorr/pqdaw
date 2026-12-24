#pragma once

// Edit builders (BS.4: one part of the edit operations; what they are, their rules: edit_core.h).

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/tuning/tuning.h"

namespace pq::doc::ops {

// ---- Notes -----------------------------------------------------------------------------------------------------

// The JI structure copied notes come from (T7.13): the groups and written identities of the source clip, or of a
// clipboard that kept them.
struct JiSource {
  std::span<const JiGroup> groups;
  std::span<const NoteWritten> written;
};
// Adds notes (fresh ids are assigned). Returns their keys. `curves` (a paste): the curves of the SOURCE notes,
// matched by the `id` each given note still carries (any order; the id is otherwise ignored): the new note gets a copy.
// T7.13 `ji` (a paste): a given note anchored to another GIVEN note (by the ids they carry) is anchored to its copy; a
// source group whose anchor and at least one member are among the given notes is copied (fresh id, same index and
// warps; Edit::jiGroups), and a copied member keeps its written identity. VP.1: a note that does not fit the clip's mode
// (a paste from a clip of the other mode, a degree drawn in a MIDI clip) is converted to it first (clip_mode.h
// notesForClip: into a MIDI clip the nearest key + residual, out of one the key's identity).
EditResult addNotes(const Project& p, IdSource& ids, ClipRef clip, std::span<const Note> notes,
                    std::span<const NoteCurves> curves = {}, const JiSource& ji = {});
EditResult deleteNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes);

// Identity-aware pitch steps (SPEC §6.1 microtonal Up/Down, T3.6).
enum class StepUnit : uint8_t {
  Grid,    // Up/Down: one display-grid step
  Equave,  // Shift+Up/Down: one equave
};
struct GroupStepFundamental {
  NoteId anchor;
  tuning::Rational fundamental{1};  // 1 / (index · m): doc::groupFundamental
};
// Every group of the clip (whose anchor is in it), sorted by anchor. O(groups · notes).
std::vector<GroupStepFundamental> groupStepFundamentals(const NoteClip& clip);
struct PitchStepContext {
  const tuning::Tuning* tuning = nullptr;     // the clip's effective tuning (required for Degree/Cents/Ratio-equave)
  const tuning::Edo* displayGrid = nullptr;   // optional EDO overlay (SPEC §3.2): Cents notes step on its lines
  // Reference-anchored Ratio notes: the clip's virtual fundamental (doc::virtualFundamental, T3.6-fix1); nullopt =
  // each note's own fundamental 1/d.
  std::optional<tuning::Rational> fundamental;
  // T7.13: the members of JI groups step on their group's harmonics: each group's fundamental as a ratio to its
  // anchor (groupStepFundamentals(clip)), sorted by anchor. A Ratio anchored to a note that is no group's anchor
  // steps on its own fundamental 1/d.
  std::span<const GroupStepFundamental> groups;
};
// One note's pitch after `steps` steps (negative = down). nullopt = the note cannot move that way (left unchanged):
//   Degree   Grid: ±1 degree of the tuning (one EDO step / one scale or MOS degree), carrying into the equave.
//            Equave: equave ± 1.
//   Cents    Grid: to the next display-grid line above/below (a line within 1e-6 ¢ counts as "on" it). The lines
//            are every degree of the tuning in every equave (degree d of equave e at centsOf(d, e), stretch
//            included), or the displayGrid EDO's steps if one is given. Equave: ± the tuning's equave in cents.
//   Ratio    Grid: next harmonic of the fundamental F' = gcd(n/d, F) (the largest fundamental the note and F are both
//            harmonics of; F = 1/D gives 1/lcm(d, D); without F: 1/d): n/d = m·F' → (m ± 1)·F', so on F = 1/4
//            5/4 → 6/4 (= 3/2) → 7/4. Fails below the first harmonic (m ± steps < 1).
//            Equave: × / ÷ the tuning's equave ratio (exact for EDO ratio equaves and Scala ratio equaves; a cents
//            equave within 0.001 ¢ of a ratio p/q with p, q ≤ 64 uses that ratio; otherwise fails).
//            A member of a JI group (anchored to its anchor; ctx.groups): F = the group's fundamental, so Up / Down is
//            the next / previous harmonic of the group (4:5:6, Up on the 6 → 7).
//   Key      (VP.1, a Midi clip) Grid: ±1 key; Equave: ±12 keys; the detune kept; fails outside 0 … 127.
std::optional<tuning::PitchId> stepPitch(const tuning::PitchId& pitch, int32_t steps, StepUnit unit,
                                         const PitchStepContext& ctx);

// Moves notes in time by `dt` and in pitch by `steps` display-grid steps (stepPitch). A note whose pitch cannot
// step keeps its pitch (it still moves in time).
// Both step reference-anchored Ratio notes on the clip's virtual fundamental (doc::virtualFundamental) and record in
// the same Batch (SetClipFundamental) the fundamental each stepped note was on when that is finer than its new
// reduced denominator (a HarmonicStep), so 5/4 → 3/2 → 7/4 keeps 1/4 (T3.6-fix1, Q40). T7.16a (M7 review H2 / M4):
// JI groups move as chords — a member whose anchor moves too keeps its ratio (it follows the anchor) and its written
// identity steps by the same amount, as does an anchor's own and those of its members that were not selected (they
// follow it in JI); a member stepped without its anchor goes to the next
// harmonic of its group and is re-written as the tuning's nearest step to its new pitch (a group Back to Tuning: it
// is the tempered note it sounds as, its written identity stepped, and leaves the group). SetNotesWritten in the same
// Batch. bug-ji-input: a group's ANCHOR moved without every member of its group moves alone, as a member: in pitch the
// group is first re-anchored (reanchorJiGroup, same Batch) onto its lowest staying member with that member's number —
// every staying note keeps its pitch, number and group, the fundamental stays — and the moved note then steps as a
// member does (the next harmonics; Back to Tuning: rows, out of the group); in time alone the group's warps stay where
// they are in the clip (shiftedWarps). InvalidArgument when no staying member has a number to carry the group.
EditResult moveNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes, Ticks dt, int32_t steps = 0,
                     const tuning::Edo* displayGrid = nullptr);
// Up/Down (unit Grid) and Shift+Up/Down (unit Equave), using the clip's effective tuning.
EditResult transposeNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes, int32_t steps,
                          StepUnit unit, const tuning::Edo* displayGrid = nullptr);
enum class NoteEdge : uint8_t { Start, End };
// Moves one edge of each note by `delta`; the other edge stays (length ≥ 1 tick).
EditResult resizeNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes, NoteEdge edge, Ticks delta);
// Sets a property on every note (value clamped to the property's range: velocity [1, 127], release [0, 127],
// chance [0, 1], velocity range [−127, 127]; Enabled: ≠ 0 enables).
EditResult setNotesProperty(const Project& p, ClipRef clip, std::span<const NoteKey> notes, NoteProperty prop,
                            float value);
// Adds `delta` to the property of every note (clamped per note), e.g. a velocity drag over a selection.
EditResult offsetNotesProperty(const Project& p, ClipRef clip, std::span<const NoteKey> notes, NoteProperty prop,
                               float delta);
// Ctrl+U: quantizes note starts (and ends in StartEnd mode) to `grid` (pq::quantize). The grid is evaluated at
// content tick + gridOrigin (0 = the clip's own bar grid; clip.start − clip.contentStart = the arrangement grid).
// An empty `notes` span quantizes every note of the clip.
EditResult quantizeNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes, const Grid& grid,
                         Ticks gridOrigin = 0, int amountPercent = 100, QuantizeMode mode = QuantizeMode::StartOnly);
// Ctrl+D in the clip view: copies the notes `offset` ticks later (0 = the selection's span, max end − min start).
// A copy has its source's curves. T7.13: a copied member whose anchor is copied too is anchored to the copy, and the
// group is copied with them (fresh id; Edit::jiGroups); a member copied without its anchor stays in its group.
EditResult duplicateNotes(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                          Ticks offset = 0);
// BR.AK (Live's Legato / ×2 / ÷2 and an Arpeggiate). Each acts on `notes`, or on every note of the clip when `notes` is
// empty, and is one undo step.
// Legato: each note ends where the next LATER start of the set is (the notes of a chord end together); the notes that
// start last keep their length.
EditResult legatoNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes);
// Time × num / den (1 … kMaxTimeScale each) from the set's earliest start (the whole clip: from the earlier of that and
// the loop start — the content start when the clip does not loop). Starts and ends are scaled (exact integer rounding,
// half up; a length stays ≥ 1 tick), and so is everything counted in ticks on the notes: their drawn pitch / pressure /
// timbre curves, bend lengths, vibrato onset / fades / end (a Beats-rate vibrato's rate by den / num, clamped), and the
// warps of the JI groups whose anchor is in the set. The whole clip: its loop start and end too. ×2 then ÷2 is exact.
inline constexpr int32_t kMaxTimeScale = 64;
EditResult scaleNotesTime(const Project& p, ClipRef clip, std::span<const NoteKey> notes, int32_t num, int32_t den);
// Arpeggiate: every CHORD of the set (≥ 2 notes with one start) becomes one voice over the chord's span [start, its
// latest end): slots at the chord's start and then every `step.ticks` (> 0), or — step.ticks == 0 — at the lines of
// `step.grid` (evaluated at content tick + step.gridOrigin; an Off grid: InvalidArgument) inside the span; each slot
// plays the chord's notes in pitch order (`order`, cycling) and lasts to the next slot. A chord's notes are reused for
// their first slot (moved; a JI group's warps whose anchor moves stay where they are in the clip), later slots are
// copies (curves and JI as duplicateNotes), notes left without a slot are deleted (as deleteNotes). At most
// kMaxArpNotes notes made. Single notes are left alone.
enum class ArpOrder : uint8_t { Up, Down };
struct ArpStep {
  Ticks ticks = 0;           // > 0: a fixed step (e.g. kPpq / 5); 0: the grid's lines
  const Grid* grid = nullptr;
  Ticks gridOrigin = 0;
};
inline constexpr size_t kMaxArpNotes = 1u << 16;
EditResult arpeggiateNotes(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                           const ArpStep& step, ArpOrder order = ArpOrder::Up);

// SPEC §3.1 explicit identity conversions. Degree and Ratio (reference-anchored) → Cents: the exact same pitch
// ("freeze"). Ratio/Cents → Degree: the nearest degree of the clip's tuning ("snap"). Degree/Cents → Ratio (T3.19):
// the simplest ratio (smallest denominator, the Stern–Brocot node nearest the root) within ratioSnapTolerance of the
// pitch, reference-anchored, so Degree → Ratio → Degree returns the same degree. Notes anchored to other notes (the
// members of JI groups: ops::removeJiGroup / untuneJiGroup detach them) are left alone. Curves stay (ids do not change).
EditResult convertNotes(const Project& p, ClipRef clip, std::span<const NoteKey> notes, tuning::PitchKind to);
// VP.1 (model.h "MIDI clip mode"): switches a note clip between Hz and MIDI, one undo step (SetClipMode; nothing when
// it already is in `to`): clip_mode.h clipInMode — Hz → MIDI the nearest key + residual, the originals kept; MIDI → Hz
// the originals back for untouched notes. `clamped` (optional): the notes put on an edge key (for the status line).
EditResult convertClipMode(const Project& p, ClipRef clip, NoteClipMode to, uint32_t* clamped = nullptr);
// Sets every note's pitch identity to `pitch` (a type-in, T3.19). A Ratio must be positive. A note whose pitch changes
// loses its written identity (T7.13).
EditResult setNotesPitch(const Project& p, ClipRef clip, std::span<const NoteKey> notes, const tuning::PitchId& pitch);

// The simplest positive ratio in [lo, hi] (smallest denominator, then numerator: the first Stern–Brocot node inside
// the interval), or nullopt (lo ≤ 0, hi < lo, or terms beyond 2^40). Exact integer arithmetic on the continued-fraction
// terms of the interval's ends; at most 64 terms. 2^(385/1200) … 2^(415/1200) → 5/4.
std::optional<tuning::Rational> simplestRatioBetween(double lo, double hi) noexcept;
// The simplest ratio within ±toleranceCents of `cents` (above the reference).
std::optional<tuning::Rational> simplestRatioNear(double cents, double toleranceCents) noexcept;
// How far a ratio snapped from a pitch may lie from it (T3.19): 0.45 × the smaller step to the neighbouring degrees of
// the tuning (so it stays nearer its degree than any other), clamped to [kRatioSnapMinCents, kRatioSnapMaxCents].
inline constexpr double kRatioSnapMinCents = 0.05;
inline constexpr double kRatioSnapMaxCents = 20.0;  // 12-EDO's 900 ¢ → 5/3 (15.6 ¢ off), 300 ¢ → 6/5
double ratioSnapTolerance(const tuning::Tuning& t, double cents) noexcept;

// ---- JI groups, warps and note curves (T7.13; model.h "JI groups, warps and note curves"; plan M7 R1–R4) -----------
// Every builder is one undo step. `Edit::jiGroups` names the group it made or changed; `Edit::notes` its notes.

// "Is Harmonic N": the note becomes the frozen anchor of a JI group with that index (1 … kMaxHarmonicIndex); its
// identity and pitch do not change. A note that already anchors a group: the group's index is set. Notes drawn on its
// guides are Ratio notes anchored to it (addGroupNote). Errors: NotFound (the note), InvalidArgument (the index).
EditResult makeJiGroup(const Project& p, IdSource& ids, ClipRef clip, NoteKey anchorNote, uint32_t index);
// T7.14 ("Is Harmonic N" on a note that already is a MEMBER; QUESTIONS Q297 b): `member` becomes the group's anchor
// with index `index`. Every note keeps the pitch it has in JI: the member is frozen at its JI pitch (the exact
// reference-anchored Ratio when the old anchor's pitch is one, else Cents; it keeps its written identity, which a
// group Back to Tuning plays: T7.16a M4), the old anchor becomes a member (the inverse ratio; what it was — Degree /
// Cents / reference Ratio — is remembered as its written identity, so Back to Tuning restores it) and the other
// members are re-expressed against the new anchor (ratio / the member's ratio). The group keeps its id and its warps
// (where they are in the clip: shifted to count from the new anchor); the numbers re-derive (groupHarmonics). Errors:
// NotFound (the group, the note), InvalidArgument (the index, the note is not a member of the group, a ratio out of
// range, a pitch that does not resolve).
EditResult reanchorJiGroup(const Project& p, ClipRef clip, JiGroupId group, NoteKey member, uint32_t index);
// Removes the group; its members keep sounding where they are: in JI (a tuned group) the exact reference-anchored
// Ratio when the anchor's pitch is one, else Cents; in a group Back to Tuning what they are written as (the anchor
// too). Their written identities are dropped.
EditResult removeJiGroup(const Project& p, ClipRef clip, JiGroupId group);
// T7.16a (M7 review M1 / M3): Tune to JI as a state the group keeps (model.h JiGroup::tuned). tuned = false ("Back
// to Tuning"): every note of the groups with a written identity sounds as written, exactly; a member without one
// (drawn on the guides, typed as a proportion, added at a ratio) is given the tuning's nearest step to its JI pitch as
// its written identity; the reading (the members' ratios, the index) and the warps stay. tuned = true: the same
// reading and warps sound again. Edit::jiGroups = the groups, Edit::notes = their notes. Errors: NotFound.
EditResult setJiGroupsTuned(const Project& p, ClipRef clip, std::span<const JiGroupId> groups, bool tuned);
// setJiGroupsTuned(p, clip, {group}, false).
EditResult untuneJiGroup(const Project& p, ClipRef clip, JiGroupId group);

// A reading of a chord as a proportion: one term per distinct pitch, ascending (the lowest first), in lowest terms.
struct JiCandidate {
  std::vector<int64_t> terms;
  double error = 0.0;  // cents: the sum over the pitches of how far the proportion is from what is written
  double worst = 0.0;  // cents: the largest of them
  double score = 0.0;  // what the list is ranked by (lower first): the mean error per pitch + kTuneToJiSimplicity ·
                       // the mean Tenney height log2(n · d) of the intervals between every two terms
  friend bool operator==(const JiCandidate&, const JiCandidate&) noexcept = default;
};
// A term may lie this far from the written pitch: admits the septimal readings of 12-EDO (7/4 is 31.2 ¢ from its
// minor seventh, 7/6 33.1 ¢ from its minor third) and nothing coarser.
inline constexpr double kTuneToJiToleranceCents = 34.0;
// Cents of mean error one doubling of the mean interval height is worth. Above 5.5 a 12-EDO dominant seventh reads
// 4:5:6:7 before 20:25:30:36 (nearer, but 36/25 and 9/5 are taller than 7/5 and 7/4), a minor triad 10:12:15 before
// 16:19:24 (nearer, prime 19) and 6:7:9; small enough that a clearly nearer reading still wins.
inline constexpr double kTuneToJiSimplicity = 12.0;
inline constexpr size_t kMaxJiCandidates = 8;
inline constexpr int64_t kMaxJiCandidateBase = 128;  // the lowest term of a proportion that is searched for
struct TuneToJiOptions {
  // The proportion to use (one term per distinct pitch of the notes, ascending, as a chooser lists them; it need not
  // be in lowest terms: 8:10:12 declares the anchor harmonic 8). Empty: the best candidate.
  std::vector<int64_t> proportion;
};
// The readings of the notes as a chord, best first (at most kMaxJiCandidates): the lowest note is the anchor (term
// a₀), every other distinct pitch the nearest whole term a₀ · 2^(cents / 1200) within kTuneToJiToleranceCents; a note
// that already is an exact ratio to the lowest (a Ratio anchored to it, or both exact ratios of the reference) keeps
// that ratio in every reading. A note that was tuned before (it has a written identity) is read as it was written, so
// the list is the same before and after tuning. 12-EDO C–E–G–B♭: 4:5:6:7, 20:25:30:36, …; a minor triad: 10:12:15,
// 6:7:9, 16:19:24. Empty: no reading within the tolerance. Errors: NotFound, no notes, an unresolvable note.
Result<std::vector<JiCandidate>> tuneToJiCandidates(const Project& p, ClipRef clip, std::span<const NoteKey> notes);
// "Tune to JI": the notes become ONE JI group. Its anchor is the lowest note (lowest pitch as written, then earliest):
// it keeps its identity and its Hz (a note that was a member of another group gets back what it was written as, else
// its exact pitch). Every other note becomes a Ratio member anchored to it — the proportion's term over the anchor's —
// and remembers what it was written as (NoteClip::written; a note that already had a written identity keeps it, a
// note that already was an exact ratio to the anchor has none and stays as it is). The group's index is the anchor's
// term. The lowest note's own group, when it has one, is the group (its id and warps are kept: choosing another
// proportion re-tunes it; it is tuned again, T7.16a). Without options.proportion: the best candidate, else each
// note's simplest ratio within ratioSnapTolerance. Two notes on one chain of note anchors keep their exact ratio (M9).
// Errors: NotFound, InvalidArgument (no notes, a proportion of another size or not ascending, a lowest term beyond
// kMaxHarmonicIndex, no proportion found).
EditResult tuneToJi(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                    const TuneToJiOptions& options = {});
// T7.16a (M7 review M6): several chords at once (Ctrl+A over a progression), one undo step. Each chord of two or more
// notes that are not all of one group is tuned as tuneToJi with its best reading; a chord whose notes all belong to
// one group Back to Tuning tunes that group again (its own reading and warps, setJiGroupsTuned); one whose notes all
// belong to one tuned group stays as it is. The chords' notes must be distinct.
EditResult tuneChordsToJi(const Project& p, IdSource& ids, ClipRef clip, std::span<const std::vector<NoteKey>> chords);

// Where a new member goes: an exact ratio to the anchor, or (harmonic > 0) that harmonic of the group as it is
// numbered now (groupHarmonics: harmonic / the anchor's number).
struct GroupNotePitch {
  tuning::Rational ratio{1};
  int64_t harmonic = 0;
};
// "Add Note at Ratio…" / drawing on a guide: one new Ratio note anchored to the group's anchor. Edit::notes = it.
EditResult addGroupNote(const Project& p, IdSource& ids, ClipRef clip, JiGroupId group, const GroupNotePitch& pitch,
                        Ticks start, Ticks length, float velocity = 100.0f);
// Walk: every member's harmonic number and the anchor's shift by `steps` with the anchor's pitch fixed (22:26:30, −1 →
// 21:25:29: the index becomes 21, the members 25/21 and 29/21). Written identities and warps stay. Refused
// (InvalidArgument) when a number would fall below 1, the anchor's beyond kMaxHarmonicIndex, or a member has no number.
EditResult walkJiGroup(const Project& p, ClipRef clip, JiGroupId group, int32_t steps);
// A typed proportion as regular notes: one note per term over [start, start + length), the lowest the anchor at
// `bottomPitch` (any identity a note may have), the others Ratio members term / terms[0]; one group with index
// terms[0]. Terms: 1 … kMaxProportionTerms of them, strictly ascending, each ≥ 1, terms[0] ≤ kMaxHarmonicIndex.
// Edit::notes in term order, Edit::jiGroups = the group.
inline constexpr size_t kMaxProportionTerms = 64;
EditResult proportionNotes(const Project& p, IdSource& ids, ClipRef clip, Ticks start, Ticks length,
                           const tuning::PitchId& bottomPitch, std::span<const int64_t> terms, float velocity = 100.0f);
// Replaces the group's warps (model.h JiWarp: group ticks from the anchor's start, strictly ascending, alternating,
// glides not overlapping).
EditResult setJiWarps(const Project& p, ClipRef clip, JiGroupId group, std::vector<JiWarp> warps);

// Sets (empty: removes) a note's pitch curve: cents offsets over ticks from the note's start (NoteCurves).
EditResult setNoteCurve(const Project& p, ClipRef clip, NoteKey note, std::vector<Breakpoint> pitch);
// T7.11a (Q289 b; model.h NoteBend): the note glides in from (edge Start: NoteCurves::bendIn) or out to (edge End:
// bendOut) the pitch of note `other` of the same clip over `length` ticks (clamped to [1, the note's length]) with
// `shape`. The far end is derived from the two notes' current pitches wherever the curve is read, so nothing needs
// re-doing when either note moves. An invalid `other` (or length ≤ 0) removes that edge's bend. The free curve
// (NoteCurves::pitch) is untouched. Errors: NotFound (the note, `other`), InvalidArgument (`other` is the note itself,
// an invalid shape).
EditResult setNoteBend(const Project& p, ClipRef clip, NoteKey note, NoteEdge edge, Ticks length, GlideShape shape,
                       NoteId other);
// bug-bend-shape: the length and shape of bends that are there (the roll's bend shape node), on any number of notes:
// each keeps its neighbour (`other`); the length is clamped to [1, the note's length]. An edit of a note with no bend
// on that edge does nothing; both edges of one note may be named (one record). One SetNoteCurves: one undo step.
// Edit::notes = the notes named. Errors: NotFound (a note), InvalidArgument (an invalid shape, a note + edge named
// twice).
struct NoteBendShapeEdit {
  NoteKey note;
  NoteEdge edge = NoteEdge::End;
  Ticks length = 1;
  GlideShape shape;
};
EditResult shapeNoteBends(const Project& p, ClipRef clip, std::span<const NoteBendShapeEdit> edits);
// T7.14 (model.h NoteVibrato): sets each note's vibrato (depth 0: removes it); the free curve and the bends are
// untouched. Values are clamped to their ranges (depth to ±kMaxVibratoCents, negative = inverted; the rate to its unit's range, the
// onset to [0, the note's length − 1], an end at or beyond the note's end is stored as 0 = "the note's end", the
// fades to the vibrato's span). One SetNoteCurves: one undo step for any number of notes. Edit::notes = the notes.
// Errors: NotFound (a note), InvalidArgument (a value that is not finite, two entries for one note).
struct NoteVibratoEdit {
  NoteKey note;
  NoteVibrato vibrato;
};
EditResult setNoteVibrato(const Project& p, ClipRef clip, std::span<const NoteVibratoEdit> edits);
// Removes both bends of each note (the free curves and vibratos stay). Notes without bends are skipped; one undo step.
EditResult clearNoteBends(const Project& p, ClipRef clip, std::span<const NoteKey> notes);
// A copy of a note clip with fresh clip, note and JI group ids, whatever names a note re-pointed to its copy (note
// anchors, group anchors, written identities, harmonic steps, curves and bends): what every clip copy / paste /
// duplicate uses.
NoteClip cloneNoteClip(const NoteClip& c, IdSource& ids);

// ---- Grooves (GR.2 / GR.12 / GL.4 / GL.5; model.h "Grooves", docs/plans/BR14.md "GL.5") ------------------------
// A groove is a named project groove (GrooveSlot); tracks use it by assignment (Inherit → parent group → Master).
// Section edits target GROOVES (every track using one plays the edit).
// Adds `section` (layers normalised) to groove `g`: the range is snapped to whole section periods from range.start (the
// end to the nearest whole period, at least one) and replaces what it covers — a section it partly covers keeps its
// WHOLE cycles outside the new range, in their phase (a cycle the new range cuts is dropped: identity there), one it
// covers entirely goes. DF.1 (ticket 2026-12-14_23-48-34): a disabled groove is switched ON in the same step — a
// groove edited where it cannot be heard was never the intent (the Master starts disabled). One SetGroove. Errors: no
// layer with period ≥ 2 and ≥ 2 divisions, start < 0, no such groove.
EditResult addGrooveSection(const Project& p, GrooveId g, GrooveSection section);
// Removes groove `g`'s section starting at `start`. NotFound when there is none.
EditResult deleteGrooveSection(const Project& p, GrooveId g, Ticks start);
// The same section written to several grooves in ONE step (the strip's set): each groove's section at `removeStart`
// goes (the one being replaced; nullopt: none), then `tmpl` is added by addGrooveSection's rules (a disabled groove is
// switched on). One SetGroove per
// groove that changes, labelled `label` (an empty edit when nothing changes). The first refusal is returned as is.
EditResult setGrooveSections(const Project& p, std::span<const GrooveId> grooves, std::optional<Ticks> removeStart,
                             const GrooveSection& tmpl, std::string label);
// GL.4: THE write path of every groove editor (the arrangement's strip and rows, the circuit's groove block, the piano
// roll's Groove lane): `section` as the editor shows it (stored in each of `grooves` at section.range.start, or a draft
// not in the document yet) with its layer `layer` set to `groove` (grooveSectionWithLayer: one re-snap rule) replaces
// the grooves' sections there (setGrooveSections). A layer with period < 2 or < 2 divisions turns that layer OFF; when
// neither layer is left the sections there go (a draft: an empty edit).
EditResult setGrooveLayer(const Project& p, std::span<const GrooveId> grooves, const GrooveSection& section, GrooveLayer layer,
                          const Groove& groove, std::string label);
// `cur` with layer `layer` set to `g` (normalised; period < 2 or < 2 divisions: that layer off), the layers normalised
// and the range re-snapped when the section period changes: same start, the same length in whole section periods.
GrooveSection grooveSectionWithLayer(const GrooveSection& cur, GrooveLayer layer, const Groove& g);
// GL.5: the tracks (any kind; a group's members that Inherit follow it) assigned `a` in ONE step (one SetTrackGroove
// per track that changes). Edit::tracks = the tracks.
EditResult assignGroove(const Project& p, std::span<const TrackId> tracks, GrooveAssignment a, std::string label = "Track Groove");
// A new named groove ("Groove A", "Groove B", …), empty and enabled — or (`from`) an independent copy of a groove
// (its sections; enabled; "<name> Copy", a copy of the Master gets the next free name) — assigned to `assignTo` (Main),
// in ONE step. A copy of one of p's grooves takes its over-time curves along, on the first of `assignTo` (none: it has
// none). Edit::grooves = its id.
EditResult newGroove(const Project& p, IdSource& ids, const GrooveSlot* from, std::span<const TrackId> assignTo,
                     std::string label = "New Groove");
std::string nextGrooveName(const Project& p);
// A groove switched on / off (off: it plays straight, its sections kept).
EditResult setGrooveEnabled(const Project& p, GrooveId g, bool on);
// A groove deleted; the tracks assigned it inherit again (one step). Not the Master.
EditResult removeGroove(const Project& p, GrooveId g);
// GU2.1 (docs/plans/GU2.md): grooves edited BY SELECTION. An edit made on a selection of tracks must not move a track
// outside it, so a selected track whose groove others play too gets one of its own first. GrooveSplit says how: `grooves`
// are the grooves to edit for the selection (once each), `commands` what makes them (empty: every one is already played by
// the selection alone). Per groove G the selection plays: the Master (always: tracks added later inherit it), one an
// unselected track also plays, one that is switched off, and "Off" are replaced by a new groove assigned to the selected
// tracks that played it. The new one starts as G was heard: G's sections and copies of its automation lanes when it is
// enabled, else empty; everything that starts empty shares ONE new groove. A selected track inside a selected group that
// inherits keeps inheriting (tracks added to the group follow). Draws ids, changes nothing itself.
struct GrooveSplit {
  std::vector<GrooveId> grooves;
  std::vector<Command> commands;
};
Result<GrooveSplit> splitGrooves(const Project& p, IdSource& ids, std::span<const TrackId> tracks);
// `split` and then what `edit` makes of the project with it done, in ONE step with `edit`'s label (an empty edit of
// `edit`: empty as a whole). `edit` sees split.grooves in the project it is given.
EditResult withGrooveSplit(const Snapshot& p, const GrooveSplit& split, const std::function<EditResult(const Project&)>& edit);
// GU3: `step(0) … step(n - 1)`, each on the project the one before it left, as ONE edit (the first one's label). A step
// that fails fails the whole; an empty one is skipped.
EditResult chainEdits(const Project& p, size_t n, const std::function<EditResult(size_t, const Project&)>& step);
// Straight time over `range` in every groove of `grooves`: sections there go, one partly inside keeps its whole cycles
// outside it. One step.
EditResult clearGrooveRange(const Project& p, std::span<const GrooveId> grooves, TickRange range, std::string label = "Remove Groove");
// The static value of an automatable groove parameter (GrooveHardness / Swing / Mode) in `g`.
double grooveParamValue(const Groove& g, ParamKind kind) noexcept;
// The envelope of one groove parameter over `range` in every groove of `grooves`: its lane's points in [range.start,
// range.end) become `points` (sorted by tick; ids ignored; clamped into the range and the parameter's). A lane that does not
// exist is made (on the first track that plays the groove), and the groove's sections outside the range hold their own
// value in it, so drawing here changes nothing there. `points` empty: the range plays its sections' value again; a lane
// that then only repeats them, and has no point where no section is, is removed. The sections beside the range go on as they were: a segment that crosses its edge
// is cut there. One step.
EditResult setGrooveAutomation(const Project& p, IdSource& ids, std::span<const GrooveId> grooves, ParamKind kind, GrooveLayer layer,
                               TickRange range, std::span<const Breakpoint> points, std::string label = "Draw Groove Automation");
// What the lane of one parameter of `g` plays over `range`, where the section `s` plays: its points there and one at each
// end, segments cut at the ends bent as they were (ids 0). Empty: no lane, the layer is off, or the lane only repeats what
// `s` says. For setGrooveAutomation over a copy of `s`.
std::vector<Breakpoint> grooveCurve(const Project& p, GrooveId g, ParamKind kind, GrooveLayer layer, const GrooveSection& s, TickRange range);
// `e` (an edit that gives the sections in `range` the groove `g` in `layer`), with the lanes of `grooves` kept in step, so that a
// value set is the one heard. Only the parameters whose value `e` changes: where the lane is level over the range it takes g's
// value; a curve heard there, also a segment that only passes through, moves as a whole by the value's change. A layer that was
// off: g's value, except where points were drawn in the range. What other sections play stays (as setGrooveAutomation). `p`: the
// project `e` was made from.
void holdGrooveAutomation(const Project& p, IdSource& ids, std::span<const GrooveId> grooves, GrooveLayer layer, TickRange range,
                          const Groove& g, Edit& e);
// setGrooveLayer, then holdGrooveAutomation over the section as stored: what one section's editor stores is what is heard. `p`: in a
// gesture whose steps replace each other, the document it began on (the lane edits name its points).
EditResult setGrooveLayerHeard(const Project& p, IdSource& ids, std::span<const GrooveId> grooves, const GrooveSection& section, GrooveLayer layer,
                               const Groove& groove, std::string label);

}  // namespace pq::doc::ops
