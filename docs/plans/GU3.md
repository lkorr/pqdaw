# GU3: groove mode (2026-12-22, user)

**Why.** With GU2 you could not tell which tracks play which groove, not even on one track (its sections had one colour), and a
selection holding two grooves showed the first and overwrote both. The user: like automation mode, for grooves. `G` opens and
closes it; dotted and faded where nothing is applied; several grooves in the selection are all in the window at once, each with
its tracks beside it, and warp independently; it must stay readable with ten of them; grooves copy and paste.

## Design
- **One mode.** The window and the lines on the rows open and close together (`GrooveStrip::mode()` = window open, or lines kept
  by View > Keep Groove Lines Visible). It and automation mode exclude each other; closing gives automation mode back.
- **Lines.** Dotted and faint where straight; the played warp in the groove's colour where one is; the picked groove's stretches
  are tinted. No dimming of other rows any more. Every section is labelled in the mode; closed, GU2's marks stay.
- **Colour = settings.** The same settings have the same colour on every track (12 colours, then they repeat).
- **Groups.** `GrooveGroup`: the stretches of the selection with equal settings, on any tracks and bars (`regroup`); stretches
  without a groove are the last group, "Straight". Two that are given the same settings become one group. One group has the focus:
  curve, circle and controls edit it, in all its stretches, one undo step (`groupEdit`, `ops::chainEdits`).
- **The window.** One groove: as GU2. Several: a row each (tracks, bars, small circle, name, swing) and the "All grooves" row
  (every swing by the same amount; Make All the Same). It opens as the list alone, so the tracks stay in view; a click on a row
  opens its other controls under the list, another click closes them. Four rows show, the rest scroll.
- **On the rows.** A click on a section picks its groove in the open window, or opens the window on its bars. Its points drag.
- **Copy and paste.** In the mode Ctrl+C / X / V and Delete work on grooves, over-time curves included: one copied track goes
  onto every selected track, several from the first selected one down; pasting again continues after the last paste.
- **G with nothing selected**: every track, the whole song.

## Open
- Over-time curves still change once per pattern repeat (GL.7). A track added later plays straight (Q?-GU2.1-a).
