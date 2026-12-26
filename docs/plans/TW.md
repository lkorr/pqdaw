# TW: Ways to tune (plan, revised 2026-12-25 after the user's answers)

The user: "multiple different ways to tune: importing Scala files, drawing just intonation lattices, as well as the existing
MOS circle thing, or selecting EDOs. Those will all be integrated." And: "the main things that I really want RIGHT NOW is the
primodal / harmonic series segment tuning generation, and a couple of the other simple quintessential just intonation tuning stuff."

**In short.** First two steps: **TW.1** notes keep their pitch when a tuning gets another number of notes; **TW.2** a **JI pane** in the
wheel window that exists: harmonic and subharmonic segments, primodal, fifths, 5-limit, tonality diamond, typed ratios, with a ring that shows
the scale (today a scale shows an empty wheel). Then the reference pitch, `.kbm` import, and the window with all its ways. The lattice picture
waits for the user's research. The glide between any two tunings is a yes, and comes last. Nothing needs the audio engine before TW.11.

Status: from reading code (pqdaw `main` 72088cf91, lattice 284fc4b5). Nothing built, run or measured; TW.2's examples were calculated by a script.

**Decided by the user:** a real way to set the reference pitch; glide between any two tunings, later; no library of known scales until much later;
the lattice drawing is open; notes keeping their pitch was proposed and not objected to, so it counts as agreed.

## 1. What to take from the lattice project

It is **the user's own older project**, and porting from it is the point: code may be copied and translated. Only what came from others needs its
own check first: npm packages, the scale data taken from cited books, and anything derived from the CompMusic Saraga set
(noted there as CC BY-NC-SA, so not usable here). `B/` = `packages/time/src/build/`; everything below is TypeScript, in the app, with tests.

| Part | Where | For us |
|---|---|---|
| Harmonic segment, one denominator, pin, new denominator | `B/tuning.ts` `buildTuning`, `denominatorLeaves`, `toggleGraft`, `regraftDenominator` | **Port in TW.2** (about 60 lines), with exact ratios instead of rounded cents |
| Banyan drawing (denominator as a tree of overtones) | `packages/view-builder/src/page.ts` `banyanBody` | **Port in TW.2** (about 30 lines) |
| Reference pitch in the ring's centre | `view-builder/src/ref-centre.ts`, `reference.ts` | **Port the behaviour in TW.3** |
| Fit: which equal system holds a scale | `B/fit.ts` `fitScale` | Port in TW.8 |
| Hand edits on the ring (move, add, remove) | `B/edits.ts` `applyEdits` | Port in TW.6 |
| Pairing notes of two tunings for a morph | `docs/rfc/021`, `022`, `ui-shell/src/diagrams/tuning-braff.ts` | Take the rules and the picture in TW.12 |
| "The result is what counts, the recipe is kept" | `docs/rfc/022` | Take the rule in TW.2 |
| MOS map, Scala parser, ratio parser | `page.ts`, `B/tuning.ts` | No: ours do more and stay exact |
| Find a set, subsets for keys, fill to 12 keys, stretch curves, ring warps, rhythm logics as tunings | `B/*` | Not now |

It has **no JI lattice diagram** despite its name; the JI trainer and mos-explorer have none either.

## 2. What pqdaw has today

**Works.** `TuningDef` = `Edo | MosParams | ScaleDef` plus `referenceHz` (Hz of degree 0). Tunings are shared project objects (clip → track →
group → default). The wheel (`views/mos_wheel`) edits EDO and MOS live, one undo step per gesture (`TuningEdit`). Generator, period, stretch,
equave and reference can be automated per sample for EDO and MOS. `.scl` loads, `.scl` + `.kbm` export. Scale ratios are stored exact.

**Missing or not used**
1. **Changing the number of notes moves the notes.** `SetTuningDef` leaves each note its *number*: step 7 of 12-EDO (700 ¢) becomes step 7
   of 31-EDO (271 ¢).
2. **A scale cannot be seen.** `MosWheelPopover::showDraft` clears the chart and circle for a `ScaleDef`.
3. **The reference pitch is hidden.** The Tunings panel has a Reference knob (Hz of degree 0, `tunings_panel.cpp` ~404). The wheel keeps the value
   but never shows it, and nothing lets you say "1/1 = D" or "A = 440".
4. A `.kbm` is never read: `parseKbm` has no caller outside tests, though everything after it honours a mapping.
5. A scale has no tuning signal (`hasTuningSignal`), so automation of its reference does nothing.
6. Ready and unused: `harmonicSegment`, `subharmonicSegment`, `reduceToEquave`, `tenneyHeight` (`tuning/ji.h`), `interval_names.h`.

## 3. TW.1: Notes keep their pitch (M)

**Rule.** Comparing the tuning before and after:
- **Same number of notes per equave: a note keeps its number.** No note is touched. Hardness, mode and a retuned ratio morph as today.
- **Another number: each note goes to the nearest pitch** in the new tuning (ties: the lower). Pitches are compared as Hz, so a changed
  reference counts too. A pitch that still exists is hit exactly.
- **Browsing does not add up.** While a window or drag is open, each step is worked out from where the notes were when it began: 12 → 5 → 31 → 12
  ends where it started. The session begins again from the present notes when the user makes a change that keeps the number of notes (they retuned on
  purpose), or when the document holds another definition than the session wrote (undo, another view). A note edited meanwhile starts from its new place.

**Touched:** Degree notes in every clip that resolves to this tuning (`effectiveTuningRef`), in take lanes, and `NoteClip::written` identities of JI
group members. **Not touched:** Ratio and Cents notes, MIDI clips (they hold keys), and tracks whose instrument picks by key (drum pads, sampler
slices: key = 60 + number, `midi_key.h`): they keep numbers, or another drum would play.

**Files**
- New `src/document/include/pq/document/tuning_notes.h`, `src/tuning_notes.cpp`: `class TuningNotes` holds the starting definition and, per
  touched note (`ClipRef`, `NoteKey`), its first and its last written `PitchId`.
  `Result<EditResult> change(const Project& now, TuningId, const TuningDef& to, NotesRule rule)`, with
  `enum class NotesRule { KeepPitch, KeepNumber }` and `report()` → {moved, largest move in cents, notes that now share a pitch}.
  It returns one batch: `SetTuningDef` + `UpdateNotes` per clip + the written identities.
- `edit_notes.cpp`: move `DegreeLattice` to an internal header; both files use it. Fill one map old absolute degree → new pitch,
  so the search runs once per degree in use, not per note.
- `mos_wheel.cpp` `TuningEdit`: owns a `TuningNotes`; `apply` sends the batch when the number of notes changes, else the command it sends today
  (keep the `SetTuningParam` fast path). `finish` keeps the session, closing the window ends it.
- `library_load.cpp` (Hot-Swap onto a used tuning), `tunings_panel.cpp` (EDO steps), `tuning_face.cpp`: through the same class.
- Footer of the wheel: `Notes: [Keep pitch ▾]` (Keep pitch / Keep number; view state, kept between openings) and `12 notes moved, at most 14 ¢`.
**Tests.** `tests/document/test_tuning_notes.cpp`: 12 → 31 → 12 exact; 12 → 5 → 31 → 12 in one session; same size keeps numbers; harmonics
8…16 to 8…17 moves no old pitch; equave 3/1; a scale that is not in pitch order; takes; a group with written notes; a drum track untouched; a note
edited in between; undo in between. `tests/views/test_mos_wheel.cpp`: typing an EDO is one undo step, notes and tuning together; footer text.
Goldens: `mos-wheel-popover` moves (footer). Verification: `-Affected`.
**CPU.** Nothing on the audio thread. A clip without a Degree note is not copied. A drag sends notes only at whole-number changes.

## 4. TW.2: The JI pane (M–L; 2a the generator, 2b the pane and ring)

### What you see

A `JI` button in the wheel's header (between the title and the EDO field) swaps the MOS chart for the pane; `MOS` swaps back. The circle at the right
becomes the plain ring whenever the tuning is a scale. **Pressing JI changes nothing you hear**; the first click in the pane does.

```
┌ Tuning B · Track "Bass"      [ MOS | JI ]   EDO [n]  [Scala…] [Export…]  [Temperament…]    – × ┐
│  [Harmonics] [Primodal] [Fifths] [5-limit] [Diamond] [Ratios]  │                               │
│                                                                │           1/1                 │
│  over / [ 17 ]   5 7 11 13 [17] 19 23 29 31                    │      32/17 ●─────● 18/17      │
│  notes [All | 12 ]      primes up to [any ▾]                   │  30/17  ●           ●  19/17  │
│      30 ●──────┐                                               │ 29/17 ●       /17      ● 20/17│
│                ├────── ● 29                                    │                               │
│      27 ◉──────┤          ○ 28      ● in   ○ not   ◉ pinned    │  27/17 ●            ● 21/17   │
│                ├────── ● 25                                    │      25/17 ●─────● 23/17      │
│      24 ●──────┤                                               │          24/17                │
│                ├────── ● 23                                    │   click a note to hear it     │
│  1/1 18/17 19/17 20/17 21/17 23/17 24/17 25/17 27/17 …         │   [▶ scale]                   │
└ Primodal /17 · 12 notes · at most 34 ¢ from equal         Notes: [Keep pitch ▾]        [Done] ─┘
```

| Chip | Controls | Result (1/1 first, inside one octave, sorted, each ratio once) |
|---|---|---|
| **Harmonics** | from a, to b, `Over / Under`, repeats at `2/1` or `b/a` | **Over:** h/a for h = a…b, each brought into the octave. **Under:** a/h, likewise. 8…16 gives 1/1 9/8 5/4 11/8 3/2 13/8 7/4 15/8; under gives 1/1 16/15 8/7 16/13 4/3 16/11 8/5 16/9. With `b/a` nothing is folded: a…b as it stands, repeating at b/a (under: b/h, h = b…a) |
| **Primodal** | D, notes, primes up to, the tree | overtones h/D, D ≤ h < 2D; rules below |
| **Fifths** (Pythagorean) | number of notes, how many of them below 1/1 | 3/2 stacked and folded. 7 notes, 1 below = 1/1 9/8 81/64 4/3 3/2 27/16 243/128 |
| **5-limit** | `7 major`, `7 minor`, `12` | 1/1 9/8 5/4 4/3 3/2 5/3 15/8; 1/1 9/8 6/5 4/3 3/2 8/5 9/5; 1/1 16/15 9/8 6/5 5/4 4/3 45/32 3/2 8/5 5/3 9/5 15/8 |
| **Diamond** | odd limit 5, 7, 9, 11, 13 | every a/b with a, b odd and ≤ the limit, folded: 7, 13, 19, 29, 41 notes |
| **Ratios** | the text line itself | what you type: `1/1 9/8 5/4`, or a chord `4:5:6:7` (each number over the first) |

Why these three classics: Pythagorean is the plainest chain and the parent of our MOS diatonic; 5-limit is what most people mean by "just"; the
diamond holds every consonance up to a limit. Hexany and other product sets come with the lattice (TW.7), where they can be understood.

**Exact primodal rules** (from lattice `B/tuning.ts`, defaults D 17, 12 notes, any prime):
1. Leaves: every whole h with D ≤ h < 2D. Its *prime* is the largest prime factor of h / gcd(h, D).
2. `All`: every leaf whose prime is allowed. For a prime D that is the whole primodal set, the same as harmonics D…2D. (`All` is ours; lattice has only counts.)
3. A count R (2…53): rung j (0…R−1) aims at j·1200/R cents. If the rung has a pin, it takes that leaf, whatever its prime. Else it takes the nearest leaf not
   yet used with an allowed prime; on a tie the lower one. The leaf D is always allowed.
4. `/17`, 12 notes: 17 18 19 20 21 23 24 25 27 29 30 32. Leaf 22 pinned: it replaces 21.
5. **Click a leaf** at c cents: it is pinned to rung j = round(c·R/1200); clicking a pinned leaf frees it. **Double-click**: that overtone becomes the new D
   and the pins are cleared. Changing R clears them too, as they belong to rungs.

Three deliberate differences from lattice, each for a flaw there: rung 0 is always 1/1 and j is held within 1…R−1 (there, a leaf just under the
octave can be pinned over 1/1); pinned leaves are taken first, so no rung uses one twice; a rung with no leaf left stays empty (there it doubles 1/1).

**Limits:** a 1…512; b from a to a + 128; D 2…512 (`All`: D ≤ 128); 1…53 fifths. An overflow of the exact ratio shows a message and changes nothing.

### Gestures and state
- Every number is a `DragBox`: drag, wheel, arrows, type. Each whole-number step is `setDraft(def, MosGesture::Live)`, the release is
  `Commit`, Esc is `Cancel`: heard at once, one undo step per gesture. A chip click is one step.
- **Hearing it:** held and playing notes retune as they do for a scale now, with TW.1 keeping them near. Click a ring note or a tree leaf to hear it (also
  one that is not in the scale). `▶ scale` plays up one octave with `auditionHz` on a UI timer and picks up changes while it runs.
- Hover: ratio, cents, name (`findJiInterval`) in the info view; ring and tree light the same note.
- Editing the text line turns the chip to `Ratios`. The other chips keep their settings, so going back loses nothing.
- **State:** `ScaleDef` gets `std::optional<tuning::JiRecipe> recipe`: the chosen chip and the settings of all chips. The scale is what plays; the recipe
  is only there to reopen the pane as it was. Any other edit of the scale drops it. Without one the pane opens on `Ratios` if every pitch is a ratio,
  else with no chip chosen. The scale's description is set to e.g. "Primodal /17, 12 notes", so chips and panels name it with no new code.

### Files
- **2a** `src/tuning/include/pq/tuning/ji_generate.h`, `src/ji_generate.cpp`: `struct JiRecipe`, `struct JiLeaf {h, cents, prime, picked, pinned}`,
  `std::vector<JiLeaf> primodalLeaves(const JiPrimodal&)`, `Result<ScalaScale> generateJi(const JiRecipe&)`, `togglePin`, `setDenominator`,
  `parseRatioList`. Uses `ji.h` (`reduceToEquave`) and `Rational`; compares ratios exactly, never by cents.
  `model.h` (`ScaleDef::recipe`), `serialize.cpp` (write, read, strict key list ~2612), `src/tuning/CMakeLists.txt`.
- **2b** `src/views/src/mos_wheel/tuning_ring.{h,cpp}`: `TuningRing : Widget`, `setTuning(const tuning::Tuning&, centre text)`; 1/1 at the top in the tonic
  colour; dot and spoke per note, slices by step size, with the helpers of `circle_paint.h`. Outer labels are ratios (else cents); above 24 notes only for
  hovered and sounding ones. `ji_pane.{h,cpp}`: chips, controls, tree, text line; `std::function<void(TuningDef, MosGesture)> onChange`.
  `circle_notes.*`: takes a small interface (`noteOn`, `noteOff`) that `MosCircle` and `TuningRing` both implement. `mos_wheel.{h,cpp}`:
  header switch, `showDraft` shows the ring for a scale, `arrangeBody` and the folded window too. `sources.cmake`.
  The window stays 920 × 606; it opens on JI for a scale, on MOS otherwise.

### Tests
- `tests/tuning/test_ji_generate.cpp`: every example above; pin, unpin, a leaf just under the octave; primes up to 5 at /17 gives 8 notes; D 7 with 12
  notes gives 7; all counts D 2…64 × R 2…53 start at 1/1, ascend and have no doubles; overflow; parse errors.
- `tests/document`: recipe saved and loaded, in `.pqtuning` too; undo brings the recipe back.
- `tests/views/test_ji_pane.cpp`, through window events: pressing JI dispatches nothing; dragging b is one undo step and Esc restores; leaf click and
  double-click; a typed list; scale → EDO → undo; the ring lights a playing note; folded window; an imported `.scl` shows on the ring.
- Goldens: new `ji-pane-harmonics`, `ji-pane-primodal`, `tuning-ring-cents`; `mos-wheel-popover` moves (header).
- 2a `-Affected`; 2b `pq_tests_views` default tier. `REVIEW.md` entry. By hand in an own process: ms per step while dragging b in a big song. A scale change counts as
  `Structural` (`apply.cpp` `continuousDiff`); patches should come out the same, but if a step costs over ~10 ms, treat it like a parameter change there.

## 5. TW.3: The reference pitch (M)

```
        1/1                    centre, in every way (circle, ring, EDO):
    ●───────●                    1/1 = D3        ← click: type D, D3 or 293.66; or drag
  ●     1/1 = D3    ●            293.66 Hz
  ●   A3 = 440 Hz   ●  ← tuned   A3 = 440 Hz     ← shown when another note is the tuned one
    ●───────●                  right-click a note: [Tune this note to…]  [Make this 1/1]
```
- **Two separate choices.** *Which key is 1/1* (`rootKey`, default 60 = C3), and *which note is tuned to what* (`anchor {degree, hz}`, default degree 0 at
  261.626 Hz). `TuningDef` stores both; `referenceHz` (Hz of degree 0) is worked out from the anchor, so engine, panel knob and lane stay as they are.
- **Typing a note name** on 1/1 (`D`, `D3`; Live's octaves, A3 = key 69 = 440 Hz) sets the root key and its 12-tone pitch. **Typing Hz** or dragging changes the pitch only.
  *Tune this note to* `A` or `440` pins that note; hardness, mode or a new ratio then move 1/1, not the pinned note.
- *Make this 1/1* changes nothing you hear: ratios are divided by it, a MOS turns its mode, notes and root key are renumbered. A generated scale becomes `Ratios`.

| What | Happens |
|---|---|
| Degree 0 | is always 1/1; it sounds at `referenceHz` |
| Key 60 | plays 1/1 only while the root key is 60; with 1/1 = D3, key 62 does. One number, used by `input_map`, `midiKeyOf`, MTS and export |
| Row labels | 12-note EDOs name rows from the root key (`row_model.cpp` assumes degree 0 = C today); numbers and ratios unchanged |
| Existing notes | new **root by name**: they keep their pitch (nearest, TW.1). New **Hz**: they all move with it, as the panel's knob does. The footer's `Notes` choice changes either |
| Ratio notes on the reference | belong to 1/1 and move with it (exact in *Make this 1/1*); Cents notes are rewritten when notes keep their pitch |
| Drum pads, slices | keep their key: numbers are shifted against the root key |
| `.kbm` | a mapping's middle key, reference key and Hz *are* root key and anchor: importing sets them, editing them here rewrites the mapping |
| Automation | the lane still moves the Hz of degree 0. A generator lane moves notes around 1/1, not around a pinned note; the centre then shows the live value |

Files: `model.h`, `apply.cpp` (one place derives `referenceHz`), `serialize.cpp`, `input_map`, `midi_key`, `scala_export`, `mts_tables`, `row_model.cpp`,
`mos_circle.cpp` (centre, below the temperament name), `tuning_ring`, `tunings_panel.cpp` (root and anchor beside the knob). Tests: each table row; `D3`, A 440 and
A 432 on MOS, EDO, scale; export then import; a pinned note under a hardness drag.

## 6. The other ways, shortly

- **The window (TW.5).** `[MOS | JI]` grows to `Circle | EDO | JI | List`, later `Lattice`. A click on a way changes nothing you hear. The last
  definition of each kind is kept in the tuning (`TuningSlot::kept`), and the footer's `[Last: 5L 2s]` brings it back whole. Automation lanes the change would delete
  (`dropTuningLanes`) are named before the first edit.
- **EDO.** Steps, equave, common sizes to click, and bars showing how far 3/2, 5/4, 7/4, 11/8 are off (`patentVal`). TW.8 adds "nearest to what
  you had" from lattice's `fitScale`: for the 5-limit 12, 53-EDO is off by 1.5 ¢, 31 by 11 ¢, 12 by 18 ¢.
- **List.** Rows of ratio, cents or `7\12`; drag a value or its dot on the ring; Delete removes. The table for any Scala file, exact ratios kept.
- **`.kbm` (TW.4).** Read with a `.scl` of the same name, alone, or dropped on the window. It sets the root key and reference pitch, and the footer says so.

## 7. Lattices: a start for your research

**The logic does not depend on the picture.** A ratio's place is its prime exponents (`toMonzo`): 15/8 is one step of 3 and one of 5. A flat drawing is
then only *one arrow per prime*; square, triangle, rhombus and Wilson's are different arrows, so they can share one view. Only a true 3D grid needs more: turning and depth.
TW.7 builds the logic now; TW.10, the view, waits for you.

*The rest of this section is from general knowledge, not checked against sources.* With octaves left out, count the primes from 3: 5-limit is 2D, 7-limit 3D, 11-limit 4D, 13-limit 5D.

| Picture | How it looks | Good for | Limit |
|---|---|---|---|
| **Tenney** (harmonic space) | square grid, one axis per prime; cubes with 7 | reading a ratio; walking distance = how complex it is (`tenneyHeight`) | 5 flat, 7 as cubes |
| **Euler / Tonnetz** | triangles: 3 to the right, 5 slanted; a rhombus grid with one diagonal added | chords: a major triad is one triangle, a minor triad the other; common tones | 5; 7 as a second layer |
| **Triangles in 3D** (tetrahedra and octahedra) | the Tonnetz with 7 as height | 4:5:6:7 is one tetrahedron, a hexany one octahedron; needs turning | 7 |
| **Erv Wilson's** | flat, each prime its own chosen direction and length, few crossings | big structures on paper, symmetry | 7 to 13 and up |
| **CPS** (hexany, dekany, eikosany) | a *set* of notes: products of some of the factors; hexany = 2 of {1, 3, 5, 7} | harmony with no centre; drawn on Wilson's or in 3D | 7: 6 notes; 11: eikosany, 20 notes |
| **Partch's diamond** | a rhombus: rows share the upper, columns the lower number | otonal and utonal chords side by side | 11 classic, any |
| **Fokker blocks** | a tile cut from any lattice, edges are commas | why 7, 12, 31 notes; the bridge to EDO and MOS | mostly 5 and 7 |

Words to search: James Tenney "harmonic space", Euler and Riemann Tonnetz, Adriaan Fokker "periodicity block", Erv Wilson "combination product sets", Ben
Johnston, Harry Partch. While reading, notice: do you want to *read* chords, *pick* scales, or *see* commas? The answer picks the drawing. Primodal scales over 17 or 19 make poor lattice pictures
(each overtone brings its own prime), which is why they have the tree.

## 8. TW.12: Glide between any two tunings (L, last)

**What it is.** A new kind of tuning, `GlideDef {a, b, amount}`: two other tunings by id and 0…100 %. MOS to JI, JI to 31-EDO, anything but another glide.
Tuning menu: `Glide to ▸`. At first its ends stand still: lanes on A or B themselves do not reach it.

**How notes pair up**, worked out once, off the audio thread:
1. The same number of notes: by number, 1/1 to 1/1.
2. Else the glide has as many **lines** as the *larger* tuning. 1/1 is fixed; every note of the smaller gets one partner, in order, with the
   smallest sum of squared cents (a small table, 128 × 128 at most). No two lines cross.
3. The notes left over in the larger start from, or end in, the nearer of their two paired neighbours in the smaller. So 5 → 7 notes: two lines split off.
4. Notes in clips are renumbered to lines when the glide is made (TW.1's class), and sound the same at 0 %. A note on a line that ends in another goes on
   with it, with no jump. Keys play lines in order. The equave blends too. (Lattice's rules, except that it matches by line name first; own pairings by hand: later.)
**Control.** One parameter, `ParamKind::TuningGlide`: slider under the ring, row in the Tunings panel, an automation lane and a MIDI mapping like the
Generator. The ring moves; under it a small diagram of the lines from A (left) to B (right), splits visible, after `tuning-braff.ts`.

**Engine, reusing the hardness signal.** The MOS kernel computes `cents = K·g − M·P`, then one `exp2`. A line is `cents = a + (b − a)·t`: the same
multiply-add with other numbers, no boundary search. New `TuningTableKind::Glide` with two arrays (a, b − a); `t` arrives where the generator does (kernel input and
`TuningLiveInputs::generator`), so patches get no new input. Kept as is: table slots, reference lane, node choice, pass-through.

| Glide is | Expected cost (to be measured) |
|---|---|
| at rest, at the stored value | a copy, bit-identical to the static tuning |
| moved by hand or MIDI | one pitch per voice per block |
| drawn as a lane | one multiply-add and one `exp2` per voice per sample, at most what a MOS hardness lane costs |

**TW.11 comes first and is of use alone:** the same table with b = a gives every scale a signal, so its reference pitch can be automated at last.
Files: `dsp/tuning_table.h`, `kernels_tuning.cpp`, `engine/tuning_signal.*`, `lower.cpp` (`addTuningParams` takes everything but EDO for a MOS), `project_link.cpp`, `mts_tables.*`
(per block), `model.h`. `-Affected -Slow`, a parallel scenario, a benchmark, the `ship` link.

## 9. Steps

| Step | What | Size | Needs |
|---|---|---|---|
| **TW.1** | Notes keep their pitch (section 3) | M | – |
| **TW.2a / 2b** | JI generator / JI pane and ring (section 4) | S / M | – / 2a, TW.1 |
| **TW.3** | Reference pitch (section 5) | M | TW.1, TW.2b |
| **TW.4** | `.kbm` import: `mos_wheel.cpp`, `library_load.cpp`, file dialog in `shell_app.cpp` | S | TW.3 |
| **TW.5** | Window with ways, EDO page, `kept` | M | TW.2b |
| **TW.6** | List: `mos_wheel/list_way.*` | M | TW.5 |
| **TW.7** | Lattice logic and product sets: `src/tuning/lattice.{h,cpp}` | S | TW.2a |
| **TW.8** | EDO suggestions: `src/tuning/edo_fit.{h,cpp}` | S | TW.5 |
| **TW.9** | The ring in the circuit's tuning block, "Edit…" in the Tunings panel | S | TW.2b |
| **TW.10** | Lattice view | L | TW.7, **your research** |
| **TW.11** | Scales get a signal; reference lane for scales | M | – |
| **TW.12** | Glide between two tunings (section 8; "TW.9" in the first version) | L | TW.1, TW.11 |

**In parallel:** TW.1 and TW.2a at once; TW.2b after both. Then TW.3 with TW.7 or TW.11. TW.3, TW.4 and TW.5 share `mos_wheel.cpp`: one after the
other. **Start** after `task/OPT-swarm` is on main: it changes `model.h`, `apply.cpp` and `lower.cpp`.
Docs with the code: ARCHITECTURE "MOS wheel circle and popover", "Main tunings, resolution". SPEC 3.2's `JI` kind is never needed.
**Left out:** a JI box in the piano roll (rejected; JI there stays notes tied to an anchor), a second window, stretch curves.

## 10. Questions

1. **1/1 = D: should the keyboard's D then play 1/1?** *Recommended: yes when you type a note name, no when you type Hz.* Otherwise C plays 1/1 and sounds a D.
2. **When you name a new 1/1 in a song that has notes, should they stay where they are or move along?** *Recommended: stay at the nearest pitch
   for a note name, move along for Hz;* the footer has the switch either way.
