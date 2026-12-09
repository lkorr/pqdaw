# TI · Face type-ins behave like text fields (user 2026-12-08)

User: "the math entry box typing needs general keyboard functionality; ctrl arrows to jump quickly, click on a thing
and move the cursor, blinking cursor, etc. All the general functionality."

State before: face type-ins (`views::FaceTypeIn`, src/views/include/pq/views/face_type_in.h — the Math equation box,
panel knob / number type-ins, arp steps, tempo micro bar, rich knob values, sampler root / ratios) edit a
`ui::TextBuffer`, which already does Left/Right (Ctrl: by word), Home/End, Shift-extend, Backspace/Delete (Ctrl: word),
Ctrl+A/C/X/V. Missing: painting draws the caret as a literal '|' inserted into the string (text shifts, no blink), no
selection highlight, no pointer editing.

## TI.1 FaceTypeIn: real caret, selection, pointer, undo — once, for every face type-in 👁
- General, in FaceTypeIn (+ a paint helper beside it), not per element: every face type-in above gets it.
- Paint: text drawn unchanged; a thin caret bar (≈1.2 px, ink colour) at the caret x, blinking at `ui::TextEdit`'s
  rate (0.53 s, shared constant) and reset to visible on every key / click; selection as a filled highlight behind the
  glyphs (theme's text-selection colour as `ui::TextEdit` uses). Keep the scroll-to-caret behaviour. Blinking needs a
  repaint while typing: use the face/panel's existing animation / timer path (grep `animating`, how scopes request
  frames) — repaint only the type-in's element, and only while typing.
- Pointer: click inside a typing box places the caret at the nearest glyph boundary (textWidth hit test, UTF-8 whole);
  drag extends the selection; Shift+click extends; double-click selects a word (`TextBuffer::selectWordAt`),
  triple-click selects all. A click that OPENS typing (the Math box, knob type-ins) places the caret where clicked
  instead of at the end, where the element shows the same text it edits (Math: when the fitted display text equals the
  stored equation at the typing size; otherwise end — decide per element, keep it simple).
- Keys: verify Ctrl+Left/Right, Ctrl+Shift+Left/Right, Shift+Home/End, Ctrl+Backspace/Delete actually reach the box
  through real dispatch on the Math face (a shortcut layer above may eat them — fix there if so). Add Ctrl+Z / Ctrl+Y
  (Ctrl+Shift+Z) undo/redo inside the type-in session (coalesce consecutive typing into one step), Escape still
  cancels the whole edit.
- The `ui::TextEdit` control should share whatever is added (undo in TextBuffer, caret/selection hit test), not a
  second copy.
- Tests through real window dispatch (Math face): click-to-place, drag-select + type replaces, double-click word,
  Ctrl+arrows, undo/redo; one golden of a typing Math box with a selection and caret.
- Verification row: shared ui header + views → `-Affected`.
