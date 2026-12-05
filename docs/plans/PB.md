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
