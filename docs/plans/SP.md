# SP: sample picker on Tab in the arrangement (user 2026-12-06)
"Sample folder and being able to find samples and place them on the timeline via tab should be a thing; so I can just
tab, type in kick and it'll show kicks, and can set it to sort by most used."

What exists (survey 2026-12-06): the library indexes the user's sample folders (`views::Library` places, saved in user
settings; `library::Indexer`, persisted `index.pqi`), `library::Searcher` does async fuzzy search over the whole index
(a newer submit cancels the one in flight; `SearchFilter.kinds` restricts to samples), the browser auditions through
`PreviewPort`, and `BrowserPanel::loadSelection()` (browser_panel.cpp) already does "probe → `sampleDropTargetFor` →
`dropSamples`" at the insert marker. Missing: Tab does nothing in the arrangement (`ArrangementView::onKey` handles only
Esc), nothing counts how often a sample is used, and `circuit::NodeMenu` searches a ~300-entry node catalogue
synchronously (`searchNodes`), which does not scale to a sample index of 100k+ files.

## SP.1 Tab in the arrangement: type, hear, place; sort by most used (library + views) 👁
- **Open.** Tab with the arrangement focused (not while a text field / popup has focus: plain Tab moves focus there)
  opens the picker at the pointer. It looks and behaves like the Tab menu of the circuit / patch views (same panel
  look, type to filter, arrows, Enter, Esc, click). Reuse `circuit::NodeMenu` if a Samples catalogue can be fed from
  `library::Searcher` results without a synchronous scan per keystroke; otherwise a sibling widget sharing its drawing
  parts. One look, no second menu style.
- **Search.** `library::Searcher` with the filter restricted to samples; results arrive async, the list never blocks
  the UI thread. Each row: name, and muted secondary text for the folder and length (bpm / key when probed). Empty
  query: the most-used samples (then nothing-used-yet falls back to the index order the browser shows).
- **Audition.** Moving the selection plays the sample through `PreviewPort` exactly as the browser does (same preview
  on / off setting, same cue bus); Esc / close stops it.
- **Place.** Enter / click places the sample through the same path as the browser's Enter (`dropSamples`, one undo
  step, new audio track when needed). Where: if the picker was opened with the pointer over a track lane, that track at
  the pointer's time (snapped like a drop there); otherwise the selected track at the insert marker (`startMarker`),
  as `loadSelection()` does today. Share the code with `loadSelection()` instead of copying it.
- **Use counts.** A per-file count, incremented every time a sample is placed in a project by any route (picker,
  browser Enter, drag onto the arrangement, drop into a Sampler): count where the placement happens (`dropSamples` and
  the Sampler's load), not in the picker. Undo does not decrement. Stored beside the tags
  (`%LOCALAPPDATA%\pqdaw\library\usage.json`), keyed like tags (volume + file id, path + size fallback) so counts
  survive renames; loaded once, written off the UI thread (debounced), never on the audio thread.
- **Sort.** A sort control in the picker's header: Relevance (the Searcher's order) / Most used (count descending,
  then the Searcher's order); persisted in user settings. The same sort choice is offered in the browser's sample
  list if that is a small addition; if not, leave it out and say so.
- **CPU.** No per-keystroke work proportional to the index on the UI thread; the Most-used re-sort works on the
  Searcher's hit list (≤ 1000), with counts looked up through a hash map. Idle picker repaints nothing.
- **Tests** through real window events (ui-tests-real-dispatch): Tab over a lane → type "kick" → rows are the kicks of
  a fixture index → arrow (preview port sees select / play) → Enter → the clip is on that lane at the pointer's time,
  one undo step; Tab with a text field focused does not open it; Most used reorders two equally matching samples after
  one was placed twice; counts round-trip through usage.json and follow a rename by file id. One golden of the open
  picker. Verification: `-Affected` (library + views), default tier. No playback / render suites.
- Not in this task: a Samples tab in the circuit / patch Tab menus (picking a sample there would have to mean "make a
  Sampler"; file a question if it looks cheap), tag editing in the picker.
