# DF · Drum Sequencer: live regeneration, panel below, warped grid, fills rebuilt (user 2026-12-14)

Source: the user's request of 2026-12-14 evening and ticket `bug_reports/2026-12-14_23-48-34` ("changing from 2
sub-beats to 7 doesn't change the generated rhythms at all"). Main at `a4b9e26d`.

## DF.1 · Live regeneration (w1)
Today a knob, automation, figure, kit or groove change reaches the pattern only from the next bar
(`src/engine/include/pq/engine/drum_seq.h` header comment near line 55; the image mailbox at `drum_seq.cpp` ~791).
The user wants every change heard at once.
- When anything that feeds the bar changes while playing, rebuild the current bar with the same seed and keep only
  the events at or after the playhead. Inputs: params, figure image, kit, groove / layers, time signature.
- The bar's random draws stay seeded per bar, so an unchanged input gives the same notes.
- Events already handed out inside the lookahead window must not double-fire. Notes that were scheduled but no
  longer exist must be withdrawn if they have not sounded yet.
- Cost: rebuild at most once per audio block. A continuously moving automation lane must not rebuild every block
  if the rebuilt bar would be identical. Compare the quantised inputs that change the bar, or rate-limit to a few ms.
  Measure the per-rebuild cost and put the number in the PROGRESS entry.
- Ticket 23-48-34: reproduce with its `project.pqd` if there is one. Find out whether sub-beats 2→7 only waited for
  the next bar or never reaches the generator at all, and fix whichever it is. A test covers both cases.
- Update the `drum_seq.h` contract comment and the matching ARCHITECTURE section.
- Verification row: engine / RT code → `-Affected -Slow`. The live-change path needs an `RtScope` test and a
  chaos-pool scenario.

## DF.2 · 👁 Panel below + groove-warped grid (w2)
- The collapsible per-element sliders from DS.3 (Density, Level, Nudge, Chance … for the selected drum) open
  **below** the step grid instead of beside it. The Device view height and the closed state stay as they are.
- The sequencer's step grid and division lines are drawn where the bar actually plays them: through the track's
  composed groove (bar ∘ beat layers, GL.6 nested grid, GL.7 automated hardness / swing at the displayed cycle).
  Reuse the composed-warp code GL.4 draws in the arrangement; don't write a second warp.
- Straight groove / groove Off: the drawing must not change.
- Verification: views exe default tier plus the drum-sequencer goldens that should move. 👁 → REVIEW.md entry.

## DF.3 · Fills rebuilt (w1, after DF.1)
### What is wrong now (`makeFill`, `drum_pattern.cpp` ~1000–1133)
- Fill points are the figure's steps plus points "grown" at golden-ratio splits of the widest gaps. They are not
  metrical subdivisions, so the rhythm smears and doesn't read as a drummer's figure.
- Points are thinned at random one by one. The result is broken 16ths, not a phrase.
- The fill clears every drum and cymbal in its span, kick and hat-foot included, so even a one-beat fill drops the
  time.
- Drum choice is a coin per hand group (60 % tom), and kicks land at random under group starts. That gives the
  "spams snares and kicks" sound.
- There are only four styles (Down, Build, Call, Unison), with one crescendo shape.

### The model: a fill is a short phrase, not a cloud of points
1. **Units.** The fill's span is cut into beat units. Odd beat counts use GL.6's additive groupings (3+2, 2+2+3 …),
   and each unit has the groove's sub-beat count n. Everything below sits on unit fractions, so it warps with the
   groove for free.
2. **Rhythm cells.** Each unit gets one cell from a fixed table, stored as onsets in fractions of the unit.
   - Straight family: rest, 1, 1 &, 1 e & a, 1 & a, 1 e &, e & a, 1 a, 1 (e) & (a).
   - Triplet family: 3, 6, and their gapped forms.
   - Drags and ruffs, flams, and a buzz roll.
   - For n = 5 and 7, the cells come from the unit's additive split.
   The cell sequence follows a small grammar, so the phrase holds together:
   - **Motif + answer:** a cell repeated, with the last unit changed.
   - **Build:** density rises unit by unit.
   - **Space + burst:** rest first, then a dense ending.
   - **Over-the-bar 3s:** groups of three 16ths across the beats.
   - **Push:** the figure ends on the "a" before the 1, and the crash anticipates.
3. **Orchestration paths.** One path per fill. The drum changes only at sticking boundaries, mostly to the next drum
   along.
   - Snare only (accents and ghosts)
   - Around the kit, high → low
   - Pairs (two notes per drum)
   - Call and answer (snare ↔ tom)
   - Floor + snare unison
   - Linear (hand-hand-kick, RLK / RRLK)
   - Cymbal stabs with kick
   - Tom groove (the groove stays, the snare moves to a tom)
   - Kick fill (double-kick feels)
   - Open-hat / electronic variants
4. **Sticking.** Hands alternate, with doubles allowed (RRLL). The leading hand takes the moves. Flams go on accents.
   Sticking rules out impossible moves, such as floor tom → high tom within one 16th on the same hand.
5. **Dynamics.** Cell starts and beats are accented and inner notes are ghosted. Contour types are crescendo, flat
   loud, decrescendo into the last accent, and accents only. The last note is accented. Velocities are humanised.
6. **Feet and time.** Before the fill's span, the groove plays on untouched. Inside the span:
   - The hat-foot keeps the beats.
   - The kick plays under the accents and the unison hits, never on every group start.
   - Linear paths use the kick as one of their voices.
   - A fill of ≤ 1 beat keeps the groove's kick pattern.
7. **Ending.** The existing landing / crash logic stays (crash + kick on the landing step, the anticipated crash for
   pushes). Add an occasional no-crash ending and a choked crash.
8. **Song shape.** Phrase-end fills are longer and denser than inner-boundary fills, which already happens. Later
   phrases may reuse an earlier fill's motif with a different orchestration (seeded). This replaces the four-style
   `DrumFillStyle` with families picked by feel weights. A Fill Style choice (Auto, or one family) replaces nothing
   else.

### Calibration from Addictive Drums 2
- The user's AD2 library is in encrypted `.xpak` archives. We **don't decrypt** them. AD2 exports any beat or fill
  as a plain MIDI file by drag-and-drop (it writes `Documents/Addictive Drums 2/<id>/Settings/AD2Beat.mid`; the
  exported MIDI uses the GM drum map: 36 kick, 37/38 snare, 49/55/57 crashes, 50/48/47/45/43 toms …). The user drops
  exported MIDI into `reference/inspiration/ad2_midi/` (git-ignored, not committed: XLN's licensed content).
- `tools/fixtures/drum_fill_stats.py` reads that folder (every AD2 entry × variant the user can access, exported through AD2's own drag-export by an automated host; fills are the entries named `…Fill…`, the beats are useful for what the fills sit in) and writes **statistics only** to
  `tests/engine/fixtures/fill_stats.json`. It never writes the notes. The statistics:
  - length in beats, notes per beat, cell histogram per unit
  - voice-change count, path classes, share of fills with toms
  - kick-under-accent rate, hat-foot presence
  - velocity contour class, ghost share, flam / drag share, landing type
- The feel weights and cell / path probabilities are set from those statistics. A test generates many fills per
  feel and checks the generated statistics against the targets within tolerances.
- If the folder is empty when DF.3 starts, build the model with hand-set weights and the same stats test against
  hand-set targets. Calibrate once the corpus is there.
- Cost: cell / path tables are `constexpr`, generation is per bar with no allocation, and it costs no more than
  today's `makeFill`. Measure it.
- Verification row: DSP / engine → `-Affected -Slow`. Renders of a few fills per feel go to `bug_reports` for the
  user to hear.
