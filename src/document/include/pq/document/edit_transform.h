#pragma once

// TF.1: note transformations (Live 12's MIDI Transformations, tuning-aware; SPEC §9.4). Pure builders like edit_ops.h:
// each reads a snapshot, a clip and its notes (empty: every note of the clip) and returns ONE Edit (one undo step) and
// the notes to select afterwards. The transform menu (pq/views/transform_menu.h) rebuilds one from the snapshot at its
// open on every change of a setting (live preview: DocumentStore::dispatchReplacing inside one gesture).
//
// Pitch is tuning-aware: a pitch move is a number of STEPS, a step being what Up / Down moves the note by
// (ops::stepPitch: a degree of the clip's tuning for a Degree note, the next degree line for a Cents note, the next
// harmonic for a Ratio, a key for a MIDI clip's Key note), so identities stay exact (a Degree stays a Degree, a Ratio an
// exact Ratio). The members of JI groups (Ratios anchored to a note) never take another note's pitch: they keep their
// ratio to their anchor and follow it, so a group keeps its ratios whatever happens to its anchor. Times are content
// ticks; every duration derives from pq::kPpq (a "16th" = kPpq / 4). Randomness is a splitmix64 stream from an explicit
// seed: the same seed and notes give the same result on every machine.
//
// Copies (arpeggio slots, flams, grace and passing notes) carry their source's curves and JI structure as
// duplicateNotes; notes an op drops are deleted as deleteNotes (their members re-anchored); a JI anchor moved in time
// keeps its group's warps where they are in the clip (as arpeggiateNotes).

#include <cstdint>
#include <span>
#include <string_view>

#include "pq/core/grid.h"
#include "pq/document/edit_ops.h"

namespace pq::doc::ops {

enum class TransformKind : uint8_t {
  Arpeggiate,  // each chord becomes a run over its span
  Strum,       // each chord's starts spread from low to high (or high to low)
  Ornament,    // a flam or grace notes before each note
  Recombine,   // pitch / rhythm / length / velocity rotated, shuffled or mirrored between the notes
  Quantize,    // starts (and ends) to a grid
  Span,        // lengths: legato, staccato, fixed, scaled
  Connect,     // passing notes walking step by step from each note of the line to the next
  Velocity,    // ramp, random spread, compress / expand
  Humanize,    // seeded random timing, velocity and length
  Reverse,     // the notes in reverse time order
  Invert,      // pitches mirrored in tuning steps
  Time,        // × 2, ÷ 2, × 3/2, × 2/3 (scaleNotesTime)
  // TF.2 generators (Live 12's Generate): new notes over the TARGET RANGE — the selected notes' span [earliest start,
  // latest end), else the clip's loop brace [loop.start, loop.end) — replacing every note of the clip that starts in it
  // (TransformParams::generateReplace; off: added to them).
  Rhythm,  // a Euclidean pattern on one pitch
  Seed,    // random notes in a degree range
  Stacks,  // chords of the tuning's own degree stacks
};
inline constexpr int32_t kTransformCount = 15;
constexpr bool isGenerator(TransformKind k) noexcept { return k >= TransformKind::Rhythm; }
std::string_view transformName(TransformKind k) noexcept;  // "Arpeggiate", …

// A rate or grid in divisions per beat (quarter note): 0 = the editor's grid (TransformContext::grid), else kPpq / N
// (N = 1, 2, 3, 4, 6, 8, 12, 16 are exact: kPpq = 2^6 · 3^2 · 5 · 7 · 11). 2 = 1/8, 3 = 1/8T, 4 = 1/16, 6 = 1/16T.
inline constexpr int32_t kMaxPerBeat = 64;

struct ArpeggiateParams {
  enum class Style : uint8_t { Up, Down, UpDown, Random };
  Style style = Style::Up;
  int32_t rate = 4;      // per beat (0: the grid)
  int32_t gate = 100;    // % of a slot each note lasts (5 … 100)
  int32_t distance = 0;  // steps each pass through the chord moves (−24 … 24)
  uint32_t seed = 1;     // Random
};
struct StrumParams {
  int32_t amount = 50;   // % of a 16th between neighbouring notes (−400 … 400; < 0: from the highest note down)
  int32_t tension = 0;   // −100 … 100: > 0 the gaps grow towards the last note, < 0 they shrink
};
struct OrnamentParams {
  enum class Mode : uint8_t { Flam, Grace };
  Mode mode = Mode::Flam;
  int32_t position = 50;  // % of a 16th: how far before the note a flam / each grace note sits (and lasts; 5 … 200)
  int32_t velocity = 70;  // % of the note's velocity
  int32_t count = 1;      // grace notes (1 … 4)
  int32_t pitch = 1;      // steps from the note to the first grace note (−12 … 12, ≠ 0); later ones approach the note
  int32_t chance = 100;   // % of the notes that get one
  uint32_t seed = 1;
};
struct RecombineParams {
  enum class Mode : uint8_t { Rotate, Shuffle, Mirror };
  enum class Dim : uint8_t { Pitch, Rhythm, Length, Velocity };
  Mode mode = Mode::Rotate;
  Dim dim = Dim::Pitch;
  int32_t rotate = 1;  // places (−16 … 16)
  uint32_t seed = 1;   // Shuffle
};
struct QuantizeParams {
  int32_t grid = 0;      // per beat (0: the editor's grid)
  int32_t amount = 100;  // %
  bool ends = false;     // the ends too
};
struct SpanParams {
  enum class Mode : uint8_t { Legato, Staccato, Fixed, Scale };
  Mode mode = Mode::Legato;
  int32_t gap = 0;        // Legato: % of the distance to the next start left free (0 … 90)
  int32_t staccato = 50;  // Staccato: % of the distance to the next start (of its own length for the last; 5 … 100)
  int32_t fixed = 2;      // Fixed: 16ths (1 … 64)
  int32_t scale = 100;    // Scale: % of the length (10 … 400)
};
struct ConnectParams {
  int32_t rate = 4;       // per beat (0: the grid): the passing notes' slots
  int32_t density = 100;  // % chance of each passing note
  uint32_t seed = 1;
};
struct VelocityParams {
  enum class Mode : uint8_t { Ramp, Random, Compress };
  Mode mode = Mode::Ramp;
  int32_t from = 40, to = 120;  // Ramp: the first / last note's velocity (1 … 127)
  int32_t curve = 0;            // Ramp: −100 … 100 (0 linear)
  int32_t range = 20;           // Random: ± velocity
  int32_t amount = 50;          // Compress: % towards the mean (−100: twice as far from it)
  uint32_t seed = 1;
};
struct HumanizeParams {
  int32_t timing = 20;    // % of a 16th, ± (0 … 100)
  int32_t velocity = 10;  // ±
  int32_t length = 10;    // ± %
  uint32_t seed = 1;
};
struct InvertParams {
  enum class Axis : uint8_t { Middle, Lowest, Highest };
  Axis axis = Axis::Middle;
};
struct TimeParams {
  int32_t num = 2, den = 1;  // scaleNotesTime
};
// The generators' pitch: steps of the clip's tuning (Degree identities; a MIDI clip's keys) above the BASE — the lowest
// selected note (a Degree / Key note itself, any other the tuning's nearest degree to it), else degree 0 (key 60).
struct RhythmParams {
  int32_t rate = 4;               // per beat (0: the grid): one step
  int32_t steps = 16, pulses = 5;  // the Euclidean pattern (1 … 32 steps, 0 … steps pulses), repeated over the range
  int32_t rotation = 0;           // steps the pattern turns (−32 … 32)
  int32_t length = 50;            // % of a step each note lasts (5 … 400)
  int32_t velocity = 90;          // 1 … 127
  int32_t accent = 20;            // added to the first pulse of each turn of the pattern (0 … 127)
};
struct SeedParams {
  int32_t rate = 4;                         // per beat (0: the grid): the slots
  int32_t density = 50;                     // % chance of a note on each slot
  int32_t low = 0, high = 7;                // steps above the base (−48 … 48)
  int32_t minLength = 1, maxLength = 2;     // 16ths (1 … 64)
  int32_t minVelocity = 60, maxVelocity = 110;
  uint32_t seed = 1;
};
struct StacksParams {
  // Triad / Seventh are the tuning's own: in a scale or MOS every other degree (0 2 4 [6]: its own thirds, major or
  // minor by where the root is); in an EDO (and a MIDI clip's keys) the degrees nearest 5/4 and 3/2 [and 7/4]: 4:5:6[:7].
  // Custom: the root and the degrees `a`, `b`, `c` above it (0: none).
  enum class Stack : uint8_t { Triad, Seventh, Custom };
  Stack stack = Stack::Triad;
  int32_t a = 2, b = 4, c = 0;
  int32_t rate = 1;       // chords per beat (0: the grid)
  int32_t walk = 0;       // steps each chord's root moves from the last (−12 … 12)
  int32_t inversion = 0;  // the lowest notes moved up an equave (0 … 3)
  bool spread = false;    // open voicing: the second note up an equave
  int32_t gate = 100;     // % of a step (5 … 100)
  int32_t velocity = 90;
};

// Every transform's settings (the menu remembers them for the session); `kind` picks the one transformNotes runs.
struct TransformParams {
  TransformKind kind = TransformKind::Arpeggiate;
  ArpeggiateParams arpeggiate;
  StrumParams strum;
  OrnamentParams ornament;
  RecombineParams recombine;
  QuantizeParams quantize;
  SpanParams span;
  ConnectParams connect;
  VelocityParams velocity;
  HumanizeParams humanize;
  InvertParams invert;
  TimeParams time;
  RhythmParams rhythm;
  SeedParams seed;
  StacksParams stacks;
  bool generateReplace = true;  // the generators replace the notes starting in their range (false: add)
};

// The editor's grid (rate / grid 0), evaluated at content tick + gridOrigin (0: the clip's own grid, as the clip view's;
// clip.start − clip.contentStart: the arrangement's). nullptr or an Off grid: a rate of 0 fails (InvalidArgument).
struct TransformContext {
  const Grid* grid = nullptr;
  Ticks gridOrigin = 0;
};

EditResult transformNotes(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                          const TransformParams& t, const TransformContext& c = {});

// The transforms one by one (transformNotes dispatches to them). Each acts on `notes` (empty: the whole clip).
//   arpeggiate  every chord (≥ 2 notes with one start) becomes one voice over [start, latest end): slots every rate,
//               its notes in pitch order by style (Up-Down turns without repeating the ends), each pass `distance`
//               steps further, each note gate % of its slot. A chord note's first slot moves it, later slots copy it,
//               a note without a slot (Random) is deleted. Single notes stay.
//   strum       every chord's notes start one after another in pitch order (amount > 0 low to high), the gaps shaped
//               by tension; each note keeps its end (≥ 1 tick long).
//   ornament    Flam: a copy `position` before each note (as long, velocity %); Grace: `count` notes before it, each
//               `position` long, the first `pitch` steps away and the others approaching (steps rounded).
//   recombine   the notes in time order (then pitch) exchange one property: Rotate by `rotate` places, Shuffle
//               (seeded), Mirror (first ↔ last). Pitch skips the JI members; Rhythm exchanges starts.
//   quantize    quantizeNotes on the editor's grid, or on a fixed grid of kPpq / grid (amount %, ends).
//   span        lengths (the next start = the next LATER start of the set; the last notes: their own length).
//   connect     the line (each start's highest note): between a note and the next, passing notes on the slots before
//               the next one, walking from it towards the next by steps (never reaching it); the note ends where its
//               passing notes begin. Each passing note has `density` % chance.
//   velocity    Ramp from → to over the set's time (curve), Random ± range, Compress towards the mean.
//   humanize    each note's start, velocity and length moved by seeded random amounts within ±.
//   reverse     each note to lo + hi − its end ([lo, hi): the set's span); pitch, length, velocity stay.
//   invert      every note mirrored in steps within its kind (Degree: degrees, Key: keys, Cents: cents, reference
//               Ratio: exactly, r → lo · hi / r): around the middle of the lowest and highest, or the lowest / highest
//               itself. JI members keep their ratio to their anchor; a mirrored Key outside 0 … 127 stays.
//   time        scaleNotesTime(num, den).
EditResult arpeggiateTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                               const ArpeggiateParams& a, const TransformContext& c = {});
EditResult strumTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes, const StrumParams& s);
EditResult ornamentTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                             const OrnamentParams& o);
EditResult recombineTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                              const RecombineParams& r);
EditResult quantizeTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                             const QuantizeParams& q, const TransformContext& c = {});
EditResult spanTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes, const SpanParams& s);
EditResult connectTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                            const ConnectParams& k, const TransformContext& c = {});
EditResult velocityTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                             const VelocityParams& v);
EditResult humanizeTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                             const HumanizeParams& h);
EditResult reverseTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes);
EditResult invertTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes, const InvertParams& i);
// TF.2: `notes` give the range and the base (empty: the loop brace, degree 0); `replace` as generateReplace. The made
// notes are the edit's selection.
EditResult rhythmGenerate(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes, const RhythmParams& r,
                          bool replace = true, const TransformContext& c = {});
EditResult seedGenerate(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes, const SeedParams& s,
                        bool replace = true, const TransformContext& c = {});
EditResult stacksGenerate(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes, const StacksParams& s,
                          bool replace = true, const TransformContext& c = {});

// One transform over several clips (the arrangement's selected MIDI clips): one Edit whose batch holds each clip's,
// labelled with the transform's name; `notes`/`noteClip` are the first clip's. A clip whose transform fails fails all.
struct TransformTarget {
  ClipRef clip;
  std::span<const NoteKey> notes;  // empty: the whole clip
  Ticks gridOrigin = 0;            // TransformContext::gridOrigin for this clip
};
EditResult transformClips(const Project& p, IdSource& ids, std::span<const TransformTarget> targets, const TransformParams& t,
                          const Grid* grid);

}  // namespace pq::doc::ops
