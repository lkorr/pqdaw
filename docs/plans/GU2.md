# GU2: the groove window (2026-12-21/22, user)

**Why.** The engine and model of grooves (GR.*, GL.*) are fine; the UI was confusing: diagonal curves over every row, a strip
under the ruler, a lane in the roll, the circuit's circle, a chip per header, and a Master groove that every track inherits,
so shaping one track warped the others. The user: keep what is implemented, change the UI: highlight a section, press Groove,
a window opens with the diagonal curve on top, the circle under it and the controls; no curves drawn on the lanes; no Master
needed (select the whole song instead); swing, hardness and mode stay automatable.

## Design
- **Apply to a selection.** Groove (control bar), `G` or the ruler's chip open the window on the selected tracks x time range
  (a clip: its track and extent; a track without a range: the whole song; a group: all inside it).
  Opening edits nothing: straight there, or the groove that plays there now. The window follows the selection while open.
- **Never moves an unselected track.** `ops::splitGrooves`: a target whose groove an unselected track also plays (always the
  Master, or Off) gets its own copy in the same undo step as the first edit (`withGrooveSplit`).
- **Nothing stacks.** Applying over part of a groove replaces that part; Remove Groove straightens the range (`clearGrooveRange`).
- **Marks, not curves.** A 4 px line in the groove's colour along the top of the row, with a label at its right end
  ("Swing 30%", "3L 5s"). Same groove = same colour. What more than half of the MIDI and audio tracks play alike is
  one line in the ruler instead; rows then show only where they differ ("Straight" where one has no groove there). A click on a label selects its tracks and range and opens the
  window; the ruler's line itself is not clickable, so the locators under it stay grabbable.
- **Vary Over Time.** The window's own envelope for swing / hardness / mode over the range (GL.7's lanes, in every target
  groove: `setGrooveAutomation`). Drawing over one section leaves the groove's others at their value (hold points), and a
  fader set where the lane is flat moves the flat part (`holdGrooveAutomation`). The lanes show on tracks only through Show
  Automation. The engine is GL.7's: a new value each time the pattern repeats (a beat, or the bar with a bar pattern).
- **After using it live (mouse and keyboard).** Dragging a point of a two-step pattern is its swing (`asSwing`), so fader and
  label follow; a drawn curve moves as a whole with the fader, and its label says "varies"; a range that starts inside a
  beat takes the whole beat (no straight scraps); Esc closes the window however it was opened.
- **Hidden, not deleted.** The curves on the rows: View > Groove Curves on Tracks (no key). The roll's Groove lane: no
  button. The circuit's groove block stays; its Create Groove makes the track's own groove. The Master groove has no UI.
  Removed: the strip under the ruler, the header's groove chip, the control bar's Master switch.

## Code
`src/views/src/arrangement/groove_strip.{h,cpp}` (state, edits, marks), `groove_window.{h,cpp}` (the window),
`src/document/src/edit_groove.cpp` (the ops above), `pq/document/edit_notes.h`.
