# PB: plugin browser polish, Tab menu plugins, scanner fixes (user 2026-12-05)
"The plugins page could look better, the 'vst3' highlighted bubble format is too big and bubbly … I want tab menu to make
it work so there's a vst/plugins section when you hit tab. Also some vsts aren't being found; st4b for instance just says
cannot load."
Cache evidence (%LOCALAPPDATA%\pqdaw\plugins\cache.json, 2026-12-05): st4b in Program Files scans OK (VST3 + CLAP); the
failing st4b / st1b entries are the linux-x64 / linux-arm64 builds inside an unzipped download on E:; 32-bit builds fail
with error 193; dearVR MICRO is a nested bundle (X.vst3\X.vst3\Contents\x86_64-win\X.vst3) the scanner doesn't descend
into; Blackhole Immersive's bundle is empty (broken install, not ours).

## PB.1 Scanner: only real Windows x64 candidates, nested bundles, clear reasons, one entry per plugin (src/plugins)
- Before loading anything, check the binary: PE file, machine x64 (else reason "32-bit build" / "not a Windows build"),
  and skip linux-* / macos* / *-arm64 folders and non-PE files without spawning the child scanner. Those aren't failures:
  list them as "skipped" with that reason (not shown as errors).
- A .vst3 directory without Contents\x86_64-win\<name>.vst3 but holding a nested .vst3 bundle: descend into it (dearVR).
- The same plugin found in several places / formats (same uid, or same vendor + name across VST3 / CLAP): the cache keeps
  every copy, and the data the browser gets says which copies exist so it can show one row (PB.2).
- Failure reasons in plain words (missing DLL, empty bundle, timed out, crashed while scanning).
- Tests: fixtures for a Linux ELF .clap, a 32-bit PE, a nested bundle, an empty bundle; none of the first two reaches the
  child process. Verification: the plugins test exe default tier (+ -Affected if shared headers change).

## PB.2 Plugin browser look + Tab menu plugins section (views) 👁
- Browser: the format pill goes. One row per plugin; its formats as small flat muted text tags (no fill, no rounded
  bubble, the row's text size or smaller), the default one marked. Default when both exist: CLAP (per-note tuning),
  else VST3; clicking a tag places that format. Failed plugins in a collapsed "Couldn't load (n)" group at the bottom
  with the reason on hover; skipped (Linux / 32-bit) ones not listed. Overall row density / spacing to match the rest
  of the browser.
- Tab menu: a Plugins section (Instruments / Effects, vendor as secondary text), filtered by what you type like the
  other sections, placing the plugin device exactly as dropping it from the browser does (same op, same undo step).
- Tests through real window events (Tab, type, pick, place; tag click picks the format); goldens for the browser rows
  and the Tab menu section. Verification: pq_tests_views default tier.

## PB.3 Plugin editors inside circuit nodes don't take input (user 2026-12-05) 👁
"The vsts aren't actually appearing inside of the daw cable menu proper like they should, it's an uninteractable menu
unless I press the button to make it a pop up window." VP.6 projects a plugin's editor into its circuit node (hidden
window, captured, zoomable, input forwarded); in the user's app the projected editor doesn't react; only the pop-out
window works. Reproduce with real plugins in a pqdaw the worker launches (Pigments, ST4b, Lucid, Serum2 if installed),
at several zooms; find why clicks / drags / wheel / keys don't reach the plugin (coordinate mapping at zoom / DPI, the
hidden window's placement / activation, focus, capture timing, a node overlay swallowing hits); fix it so the node editor
is fully usable (click, drag, wheel, text entry), and make the editor look right in the node (no stale / black frames).
Tests: input forwarding through real window events into the test plugin's editor (hits land at the right plugin coords
at three zooms); a live check list in PROGRESS of which real plugins work. Verification: the touched test exes + views
tier; no playback suites unless the host path changes.

## PB.7 Plugin parameter strip, Configure, last-touched automation (user 2026-12-05) 👁
User: "the param slider that's being modulated should then be shown in an external box below the vst … like how in
ableton modulated params become their own sliders that you enable via the configure control … a list of every
enabled/configured control should appear below the vst as a slider, that way the cables that modulate will connect to
there"; "vst controls aren't being added to the automation lane … the last clicked vst control will be the active
automation lane shown, then actually drawing automation populates the config sliders … like how it's done in ableton".
Decided with the user (Configure button, Ableton-like):
- Document: `Device::configured` (ordered list of plugin param ids, undoable command, saved). The strip shows configured ∪
  automated ∪ wired ∪ mapped params (in configured order, then the others by id). A plugin gesture no longer counts as
  configuring: `exposedPluginParams` keeps feeding the lowering (values still sync), the STRIP list is separate.
- Node editor face (editor_face.cpp): a strip under the picture, one horizontal slider per listed param (name, value
  text, depth ring via depth_arcs.h, a cable drop target like PluginFace::paramAt → faceParamAt), rows grow the node;
  right-click → Remove (un-configure; automated / wired ones stay). The plugin face (editor Off) shows the same list first.
- Configure toggle in the title strip: while on, a gesture (beginEdit / CLAP gesture) on a param adds it to `configured`
  (one undo step per param). No new strip entries from gestures while off.
- Last touched: plugin gestures reach the UI (PluginPool → ProjectLink → ViewContext "last touched param" for the
  device's track; also strip slider presses and in-app knobs). The track's automation lane chooser selection follows it
  (arrangement automation.cpp / openChooser state), without creating a lane. Drawing on it creates the lane (existing
  path), and the param then shows in the strip.
Tests: views (real dispatch): Configure on + fake gesture adds; off doesn't; cable dropped on a strip slider wires the
param (Depth); last-touched switches the lane; drawing adds to the strip; Remove. app: a VST3 / CLAP test plugin gesture
reaches the last-touched state. Verification: -Affected (document model changes).
