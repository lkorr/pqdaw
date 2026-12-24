# ZW · Sample window: the audio clip panel, magnified under the clip (user 2026-12-22)

The popup around a selected audio clip covers its neighbours and is confusing. Wanted: a window that opens under the clip,
with a clear link to it (the clip's four corners run to the window's, like a magnifying glass), holding everything the clip
panel at the bottom has. Optional, a preference. "We're effectively going to be copying [Ableton] just with a different GUI."

## Decided with the user
- Preferences → Display → Windows → **Sample Editor: Docked | Zoom**. Docked (default) is today's panel and popup. In Zoom
  the popup is off and the detail view keeps the device chain.
- Several clips on different tracks: the shared settings only, no picture (one track: ZW.5 below).
- A highlight over part of a clip shows that part; the rest is dimmed; edits are the whole clip's.
- It opens clear of what is highlighted, in a consistent place under the press, until the user moves it (below).
- Not Esc and not Ctrl+Space to close it (how it is closed: ZW.6 below).

## Decided 2026-12-23 (tickets 18-13-10 … 18-22-16 and the user in the session)
- **Its place is the user's.** Dragged anywhere, over the sample too, it stays there and opens there from then on. A
  double-click on its title gives the place up: by the clip again.
- **The piano roll's window and this one are one place**: same rule, same saved place and size, same lens; opening one closes
  the other and takes over where it was, the lens gliding from clip to clip. Only the experience is shared
  (`placeEditor`, `ViewContext::takeEditorPlace`), each keeps its own window class. A pinned piano roll stays.
- **A press in the sample is a press in the arrangement at that time**: marker, playing from there, time selection, Ctrl+E.
- **Several clips of one track are shown side by side** ("one track is enough"), a click works on one alone, All on every one.
  Clips on several tracks: the cards, every change on all of them.

## Decided 2026-12-23, evening (the user in the session: "I want the window to basically constantly stay up")
- **Open, it stays open**: no press, highlight, drag or selection hides it. It changes over once, when the button goes up. With no
  audio clip selected it keeps the sample it had; that one deleted: it is empty and says what to do.
- **Closed, it stays closed**: × or Ctrl+Alt+E (`view.toggleClipWindow`, View > Clip Editor Window), for the piano roll's window as
  well, kept in the settings. The key again or a double-click on a clip opens it.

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
- **ZW.4** the piano roll's lens and the shared place; the tickets: place kept, clicks and cuts in the sample, no blink on a
  change of clip, middle drag, warp markers on transients, wider clip edge grips, typed BPM.
- **ZW.5** the group: `AudioClipView::showClips(…, group)` with a `SampleDisplay` per unbroken stretch of each clip.
- **ZW.6** always up while it is open; one key to close it, keep it closed and open it.
- **ZW.3** (open, only if asked) warp markers of several clips of the same length.
