# ZW · Sample window: the audio clip panel, magnified under the clip (user 2026-12-22)

The popup around a selected audio clip covers its neighbours and is confusing. Wanted: a window that opens under the clip,
with a clear link to it (the clip's four corners run to the window's, like a magnifying glass), holding everything the clip
panel at the bottom has. Optional, a preference. "We're effectively going to be copying [Ableton] just with a different GUI."

## Decided with the user
- Preferences → Display → Windows → **Sample Editor: Docked | Zoom**. Docked (default) is today's panel and popup. In Zoom
  the popup is off and the detail view keeps the device chain.
- The waveform is for **one** clip. Several clips: the shared settings only, no picture of the group.
- A highlight over part of a clip shows that part; the rest is dimmed; edits are the whole clip's.
- It never covers what is highlighted, and opens in a consistent place under the press.
- No keys to keep it closed (no Esc, no Ctrl+Space). × closes it; pressing the clip opens it again.

## What Live does (manual, "Clip View", "Arrangement View", "Audio Clips, Tempo, and Warping")
- Several clips: only the properties they have in common; a range is shown and adjusted as one; dragged to its absolute
  minimum or maximum, all become equal; the title says how many clips.
- Time selected on a clip in the Arrangement: the Clip View zooms in on it.
- Warp markers of several clips: only for clips of the same length. Not done here (ZW.3).
- The manual does not say what a typed value does to differing clips: here it sets all of them.

## Design
- `SampleWindow` holds the docked `AudioClipView` itself (as the floating clip editor holds the ClipView), in a stacked
  layout: waveform over one row of cards. One panel, one set of edits (`clip_edits`), no second copy to keep in step.
- `clip_edits` takes one or several clips and sends one command per change. A knob drag moves each clip from where the
  gesture found it, so clips pushed to the end of the range part again on the way back.
- `sampleWindowPlace`: below, lower if need be, above, beside; nowhere: the panel is docked for that selection (it does not
  flip back while the selection lasts). It stays put until the clip comes under it or a drag ends.
- `SampleLens` in the shell's cable layer: only the faces that turn away from the clip, so it covers none of it. The frame
  grows for 0.12 s; after that nothing runs.

## Tasks
- **ZW.1** the window, the lens, the preference, part of a clip.
- **ZW.2** several clips.
- **ZW.3** (open, only if asked) warp markers of several clips of the same length.
