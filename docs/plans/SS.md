# SS · Song space: zoom out past Master into the folder of songs

The user's wish and plan of 2026-12-25. SS.1 is on main; the rest is a plan. Islands can be placed and moved by hand, and laid out by name or by date if one so
chooses. Numbers marked *measured* were measured for this plan or stand in `bench/RESULTS.md`; *worked out* and *guess* say what they are.

Live Sets are shown too, in grey, with a switch: a user who comes from Live has hardly any pqdaw songs on the first day (question 1, not answered yet).

## 1. How it feels

**The folder.** Preferences → Library gets "Songs Folder", next to the Samples Folder. Until it is set, the first Q past Master
shows the song's island alone with a card: "Choose the folder your songs are in", and a button that offers the folder around
this song. A folder with a `project.pqd` in it is a song; nothing inside it is looked at.

**Out.** Today Q (or Zoom out, or Esc with nothing selected) stops at Master. With a Songs Folder it goes on:

`Keys → Synths → Night drive → 2026 → Songs`

- The path bar shows the same: `Songs › 2026 › Night drive › Synths › Keys`. The song's name takes the place of "Master" there.
  On the ground the Master row keeps its name.
- The wheel goes the same way: the zoom-out limit becomes half the fit of the Songs island instead of half the fit of the song.
- A step's arrow in the path bar lists what is in it, as it lists tracks today; over 20 entries the list has a search field.

**In.** One rule, the one NV.1 has: a click goes one layer in, a double click all the way.
- On a folder: the camera goes into it.
- On a song: the camera flies there and the song opens (section 2).
- With the wheel: looking closely at a song does not open it (SS.1: only a click does). Later it could open when it becomes the level under
  the camera and the wheel has rested 250 ms, so rolling past ten songs loads nothing.

**What things look like**

| | From far | Near |
|---|---|---|
| Folder | outline, name, number of songs; the songs in it as small shapes | large calm outline; its songs with names |
| Song | its own silhouette with its colours in it | its picture, sharp up to a full window, name on the line |
| The song that is open | yellow outline, play mark while it plays | the live circuit itself |
| Open in another tab | small plate "in a tab" | the same |
| Changes not saved | "not saved" | the same |
| Loading | its outline fills yellow, round the island | the same, and after 2 s "Loading… 4 s" |
| Would not open | red outline | red outline, the reason, "Try again" |
| Empty folder | small outline, name, "empty" | the same |

- **Names** scale with their island and stay on its line. Too long: cut in the middle at a word ("The long…(new mix)"), because
  the end is often what tells two versions apart. The full name shows on hover. Real names here: half have 34 characters or more,
  the longest is 89 (*measured*). Below 5 px they fade out, as track names do.
- **Hundreds of songs**: section 4. The largest real folder has 185.
- **Songs never saved**, and open songs that lie outside the Songs Folder, are loose islands beside the outermost island, with a
  dashed line. When one is saved into the folder, its island flies to its place.
- **Live Sets**: grey islands without a picture, shown by default (one constant, `SongMap::kShowLiveSets`). "Show Live Sets" in the folder's menu
  switches them off; their places are kept. Going to one imports it into a new tab, as the import does today.

## 2. Going to another song

1. **Click.** If the open song has unsaved changes, the card comes now, before anything moves. The target's file is already
   being read meanwhile, on a worker.
2. **Flight**, 0.6 to 0.9 s by distance, on the path `flight()` in `view.cpp` already uses between islands. Everything on the way
   is a picture. The old song plays on.
3. **Landing.** The camera stands still on the picture of the song, framed as the song would be. Only now comes the part that
   must run on the UI thread: making the tab (22–61 ms *measured*) and its first circuit (82 ms for 23 tracks, about 0.9 s for
   the 134-track set, *measured*). A still picture hides that; during the flight it would be a visible hitch.
4. **Take-over.** The new tab is shown with the camera worked out so that its Master lies exactly where the picture's did, then
   the picture fades over 120 ms. The old song stops here, with the 5 ms fade a tab switch has.

**Why there is no jump.** The picture file keeps the Master's rectangle in the song's own coordinates (`M`). The space knows
where the picture lies: `space = o + k · world`. So the tab's camera is `zoom' = zoom · k`, `x' = (x − o.x) / k`, `y' = (y − o.y) / k`.
If the live Master `M'` differs (saved by an older version, a missing plugin has another size), the camera is fitted so that the
centre and width of `M'` match `M`, and the fade covers the rest.

**Loading takes 10 s.** The camera waits at the picture, the outline fills, "Loading… 4 s" stands under the name. The old song
plays on and stays the open one. Q or Esc goes back. The outline shows real progress only while the file is read (bytes); after
that it moves on without a claim.
One thing this cannot hide: while the UI-thread part runs (about 2 s for the very large set, 0.2 s for one of 23 tracks, *measured* with SS.3,
where the parts are listed) the window does not react. Sound goes on. Splitting that part up is work of its own and not in these slices.

**It fails.** Nothing was closed yet, so nothing is lost: the camera goes back out to the folder, the island gets the red line
and the reason in words (`openFailureHint`). The old song never stopped.

**Changing one's mind.** Another click turns the flight from where it is; the newest target wins and a file no longer wanted is
dropped when its read ends. Q, Esc or moving by hand cancels. After the take-over the way back is instant (next point).

**The old song.**
- *Unchanged*: it stays open, stopped, until a third song is opened; then it closes. That makes the way back instant with its
  undo history, for at most one extra tab (about 101 MB *measured*).
- *Changed*: the card asks. **Save and go** (Enter) · **Keep it open** · **Don't save** · Esc stays.
  "Keep it open" leaves the song in its tab, unsaved, with undo. It is the third answer because it is the only one that decides
  nothing: right for "I only want to look at how I did it in the other song". Save stays the default because the user asked
  to be asked, and because kept tabs pile up at about 100 MB each.
- "Don't save" is carried out only once the new song is open. "Save and go" on a song that has no place yet opens Save As; giving
  that up means staying.
- *Recording*: a click ends the take first, as closing a tab does today.

The new song does not start to play by itself.

## 3. Where the picture comes from

**Both ways**, because each fails alone: at save it is free and exact but old songs have none; from the document it works for all
but costs work and cannot show plugin windows.

1. **At save.** After `saveProjectAs` has written the file, the app draws the Master island once into an off-screen image when the
   UI is idle, reads it back, and a worker packs it. It is the real renderer, so it is what the circuit looks like. Written to
   `<song>/cache/island.pqi` (tmp + rename). `cache/` may be deleted at any time and the browser already skips it.
2. **In the background**, for songs without one or with an old one: `loadProject` → `lower` → `buildProjectPatch` on a worker below
   normal priority, one song at a time, only for songs that were on screen, and never while the transport runs. No samples, no
   plugins, no engine. Kept under `%LOCALAPPDATA%\pqdaw\`, not in the user's folder: looking at a folder must not write into it.
3. **Until then**: a plain island with the name on it. Never a spinner per song.
4. **The open song** is not a file picture: it is the live canvas, and below half its fit a picture of that canvas made when the
   user zooms out past Master (far out, live faces cost 3.0 to 13.6 ms a full paint, *measured*).

**What is in the file**

| | |
|---|---|
| stamp | size and time of the `project.pqd` it was made from, format number, theme name |
| geometry | `M`, the Master's outline points, where its name stands |
| facts | name, length, tempo, number of tracks |
| small picture | 256 px wide: about 20 KB, 1 ms to unpack |
| large picture | 2048 px wide: 510–580 KB, 27 ms to unpack |

Sizes are *measured* on PNGs of two real circuits, with Python; the app's own PNG code was not timed. The ground is transparent and the outline is drawn live
from its points, so colour of ground, line widths and "open / loading / failed" need no new picture.

**How it stays true.** The stamp decides: another size or time of `project.pqd` means old. An old picture is still shown (a song
rarely changes its silhouette) and made anew in the background. Another theme: the same.

**What the hand-over needs that is not there yet:** which groups are open is not in the project file (left over from IS.7b). Until
it is, a song comes back with other groups open than in its picture. SS.2 starts with that.

## 4. Where songs lie

- **Grown, not a table.** A new song takes the nearest free spot round the middle of its folder, from an angle and with a gap that follow from its
  file id: the same each time, no overlaps. Its size follows from how much is in it. **What lies there already never moves for a new one.**
- **By hand.** A drag puts a song or a folder anywhere on its folder's ground. While it is held only it moves; when it is let go, those it lies on
  make room, each the shortest way. Ctrl+Z / Ctrl+Y (100 steps, not the song's own undo). Reset Layout grows one folder anew.
- **Arranged.** Per folder, in its menu and in the path bar's: My Places (default), By Name, By Date (newest first, headings per month and year),
  Shuffle. The orders are rows, read from the top left, with the islands' own sizes. They never touch the places by hand: My Places brings
  them back exactly. A drag while sorted makes what is seen the new places; undo gives the old ones back. The islands glide there (over 400
  in view: they jump).
- **Folders** have an outline that follows what is in them, as a group track's. What is in a folder is scaled to fit the box the folder has in the one
  around it, so **a folder that grows never pushes its neighbours**; its songs only look smaller from outside.
- No drag ever moves, renames or copies a file. One dropped over another folder stays in its own, whose outline goes with it.
- **Stored** in `songs.json` beside the browser's tags (app data), by NTFS file id with the path as the fallback, so a renamed or moved song or folder keeps
  its place. What is gone keeps its place unseen; an unplugged drive loses nothing, its islands stay, dimmed.

## 5. What it costs

**In normal work: nothing.** No scan, no picture in memory, no draw call until the camera goes past Master. One thing is added to
every save: the picture (one off-screen frame plus reading it back; not measured, target under 10 ms on the UI thread, packing
on a worker at about 90 ms).

**Reading the folder** (*measured* on the real song drive, warm, in Python, only directory listings):

| | |
|---|---|
| one folder with 185 songs | 10 ms |
| the whole tree: 965 songs, 10,238 directories listed, 229,000 entries | 0.84 s |

So: the folder around the open song is read first and shown at once, the others follow outwards, all on one worker. The last
result is kept in one index file together with a 64 px picture per song, so the next time everything is there before the
disk is asked. A cold or sleeping disk was not measured.

**By number of songs** (*worked out* from the sizes above)

| Songs | Index file | Small pictures read, if all are seen | Unpack on a worker | GPU, all in view at once |
|---|---|---|---|---|
| 20 | 0.1 MB | 0.4 MB | 20 ms | one shared page |
| 200 | 0.8 MB | 4 MB | 0.2 s | 2 pages of 256 px pictures, or 64 px ones on one page |
| 2,000 | 8 MB | only those larger than 64 px on screen: at most about 100 | 0.1 s | 64 px pictures, 1¼ pages (1,632 a page) |

- One page is 2048 × 2048 with halvings, 22 MB. Limit: three pages (67 MB), given back when the camera is in a song again.
- A large picture is loaded only for a song wider than 320 px on screen, two at most.
- Drawing: a song is one textured quad, plus outline and name when larger than about 60 px. 2,000 quads in one batch is small for the
  renderer (*guess*, bench in SS.2). Nothing is redrawn while the camera stands.
- Audio thread: untouched.

## 6. What stands in the way, and the simplest way round

| Today | Way round |
|---|---|
| The circuit view belongs to one tab's widget tree; so does its camera | The space is one shared object (`SongSpace`) lent to every tab through `AppServices`, as the clipboards are. The front tab's view draws it. At a switch the next tab's view takes over its camera. No view moves between trees |
| `readLevels` always starts at the song, `zoomOut` stops there, zoom ends at 0.02 or half the fit | Two new level kinds, `Songs` and `Folder`, before `Song`; the floor comes from the space when there is one |
| One coordinate system can not hold a module and 2,000 songs in float | A camera per layer: in the space it counts in the units of the folder it is in and is changed over when the level changes. The song keeps its own numbers |
| `ViewContext::openProject` reads and parses on the UI thread | An overload that takes a `LoadedProject`. `doc::loadProject` has no UI in it, so a worker can run it |
| `openTab` shows the tab as soon as it is made | A request that says when: open hidden, then show |
| "Save changes?" is a system message box: Save, Don't Save, Cancel | A card in the app (SS.4). Closing a tab and quitting can use it later |
| Pictures per module (LOD.2 and later) are not built | Not needed: the space has pictures of whole songs. Both would share the picture atlas, so its page limit has to be one budget |
| Only the Islands layout has levels (the default since IS.14; only it stays, says the user) | In Classic, Q stops at the song as now. "Songs…" in the File menu could open the space from anywhere later |
| The Circuit can float or be in place | A new tab takes over the old one's preferences already (`follow`); it must also open with the circuit shown |

## 7. Slices

Order: 1, 2, 3, 4 build on each other; 5 and 6 are free after 2. Each lands alone and is usable.

### SS.1 · The folder in space, plain islands
**Gives:** Q past Master shows the folder with all songs by name, further out the year folders; the camera flies to the one that is clicked and it opens in its
own tab. A song chooser inside the DAW, without pictures. Nothing is asked and nothing can be lost, because the old song stays in its tab and
plays on until the new one is shown. With places by hand, the orders and the Live Sets switch (section 4).

As built (headers say design and cost):
- `library/song_tree.*` the folder read; `library/song_map.*` the places, orders, undo, songs.json; `library/dir_list.h` the listing `scan.cpp` had, now shared.
- `views/song_space.*` one for all tabs: folder, worker, state. `project_patch/space_geo.*` geometry (pure), `space_layer.*` the levels beyond the song, camera, pointer,
  keys, menus, opening; `space_paint.cpp` drawing.
- Changed: `levels.cpp`, `view.cpp`, `canvas.cpp`, `lane_edit.cpp`, `circuit_canvas.*` (a zoom floor), `project_tabs.h` (`shows`), `view_context.h`, the app's services and settings,
  Preferences → Library.

**Not in it, though sections 1 and 2 say so:** the marks "in a tab", "not saved" and "+ 12 Live Sets"; loose islands for songs open in other tabs (only
the open one lies there when it is outside the folder); a search field in the path bar's list (60 names, then "… and n more"); a jump-free hand-over
(the new tab shows the whole song at once; that is SS.3).

### SS.2 · Pictures of the songs
**Gives:** every song saved from now on is recognisable from far by its shape and colours, and one can zoom in to look without opening it.

- First: open groups into `ViewState` and the file (IS.7b leftover).
- New `src/views/include/pq/views/song_picture.h`:
  ```cpp
  struct SongPictureHead { uint64_t bytes = 0; int64_t changed = 0; ui::Rect master; std::vector<graph::Point2> outline; std::string theme; float lengthBars = 0, bpm = 0; uint32_t tracks = 0; };
  Status writeSongPicture(const std::string& path, const SongPictureHead& head, const ui::Image& large);  // worker; makes the small one too
  Result<SongPictureHead> readSongPictureHead(const std::string& path);
  Result<ui::Image> readSongPicture(const std::string& path, bool large);
  ```
- Changed: `ViewContext::saveProjectAs` (announces "saved"), the app's idle step (draws and reads back), `song_space.cpp` (loads by size on screen), `space.cpp`.
- **Tests:** write and read back; a damaged or cut file is "no picture", never an error; stamp; the budget holds with 2,000 songs; a save on a full or
  read-only disk still succeeds; bench: save with and without picture, frame time with 20 / 200 / 2,000 songs.
- **Risks:** a save when the circuit was never opened has no canvas to draw from: the model must be made for it (82 ms, 0.9 s for the very large set), so
  such saves go to the background way of SS.5, or wait until the circuit is next shown. Reading back must not block the frame loop as F12's does.

### SS.3 · The flight
**Gives:** the wish itself: fly over, it loads meanwhile, and the picture turns into the song.

- `ViewContext`: `Status openProject(std::string_view dir, doc::LoadedProject&& loaded, std::vector<std::string> repairs);`
- `ProjectTabs`:
  ```cpp
  struct Arrival { double x = 0, y = 0, zoom = 1; ui::Rect master; };  // where the picture lies as the tab takes over
  virtual void flyTo(std::string dirUtf8, std::function<Arrival()> landed, std::function<void(Status)> done) = 0;
  virtual void cancelFlight() = 0;
  ```
- New `src/app/src/song_flight.h` and `.cpp`: the steps Reading → Flying → Waiting → Opening → Fading, with every way out of each. `shell_app.cpp` uses it.
- **Tests:** `tests/app/test_song_flight.cpp`: old song renders until the take-over and not after; a broken file leaves the old tab, its transport and undo as they were;
  a second click during each step; Esc in each step; closing the app in mid flight; Master's rectangle before and after within 0.5 px; a target that is open already
  (no loading); a recording ends as a tab close ends it.
- **Risks:** `ProjectTab::create` on the UI thread is the longest single step; the first frame of the new tab uploads its textures (34 ms worst *measured*), so the
  fade must start after it has been drawn once.

As built (without pictures: what one flies to is the plain island with its name):
- `app/src/song_flight.*` reads and parses the file on a thread of its own and knows nothing of the view; `space_layer.*` has the view's half (Asked → Flying → There, then
  the arrival in the other tab) and says when to land. The port is `ProjectTabs::flyTo(Flight)`, `flight()`, `land()`, `cancelFlight()`, not the `Arrival` above: where the
  island was seen goes from circuit to circuit in `SongSpace::Going::at`, in logical px, and the app never handles a camera.
- Stands still until the take-over: nothing of the old song. A recording ends with the click. A file saved again while the view was on its way is read again.
- Arrival: the song's Master is fitted into the island's place, the island lies over it until the song was drawn once, fades (120 ms, but no fewer than four frames), then
  the view goes the last bit to the whole song. Plugins load when it has come to rest (`SongSpace::arriving`), one per frame as after any opening.
- Under the name of the song waited for: "Loading... N s" after a second; of a large one (6 MB and more) "Opening..." from the moment the view is there, because the window shows nothing new until it is laid out.
- SS.2 puts its picture into `SpaceLayer::paintIsland`: the flight, the wait and the arrival all draw the island there.

*Measured* (check build, headless, copies of two songs; the machine was in use):

| On the UI thread | 23 tracks, 3 MB | 134 tracks, 27 MB |
|---|---|---|
| The longest turn of the loop before the take-over | 15 ms | 14 ms |
| Read and parse (now on its own thread) | 25 ms | 210 to 290 ms |
| The tab: link, document, views, first lowering | 50 ms | 400 to 790 ms |
| Its circuit laid out for the first time | 110 ms | 1,500 to 1,800 ms |
| Its first frame | 95 ms | 170 ms |
| **The window stands still, together** | **0.26 s** | **2 s** (1.8 to 2.8, by run) |

After that each plugin of the song still holds the window for as long as it takes to load (up to 5 s for one here), as it did before.
What would help most is a layout of the circuit off the UI thread; it is work of its own.

**Not in it:** a Live Set is not read ahead: it is imported on the UI thread after the flight, as before.

### SS.4 · The save card
**Gives:** the question in the app's look, before the flight, with "Keep it open". Until then SS.3 leaves a changed song in its tab without asking.

- New `src/views/include/pq/views/leave_card.h`: `enum class LeaveChoice : uint8_t { Save, KeepOpen, Discard, Stay }; void askLeave(ui::Overlay&, std::string song, std::string to, std::function<void(LeaveChoice)>);`
- Closes the old tab after the new one is up (`ShellApp::closeNow` without its question); keeps one unchanged song for the way back.
- **Tests:** each answer by key and by click; a save that fails stays; Save As given up stays; the target fails after "Don't save": the changes are still there.

As built (`leave_card.*`, `SpaceLayer::ask`, `ShellApp::flown` / `closeGone`):
- The card comes when the click has been heard and before the view moves; the other song is being read meanwhile. A take that was being recorded has ended by then and is part of
  the question. If the other song cannot be read, the card closes by itself and the reason is shown.
- Save and Go (Enter), Keep It Open, Don't Save, Esc stays; Left, Right and Tab choose another one for Enter. Nothing else in the window takes a press or a key meanwhile, but Space.
  The second press of a double click on the song is no answer.
- Don't Save is said of the song as it is at that moment: changed again on the way, it stays in its tab. It is closed once the other one is open and the view at rest.
- Without changes nothing is asked. The song that was left stays as the way back, and closes when a flight has come to a third one; not if it was changed since, renders
  something, or was shown by its tab since. Only flights close anything: New, Open and the tabs do as before.
- Closing a large song's tab stops the window for 1.2 to 1.9 s (*measured*, the 134-track one; its plugins go), as it always did. So a tab that is to go waits until nobody has
  touched mouse or keys for a second. Shown again before that it stays.

**Not in it:** closing a tab and quitting still ask in the system's box.

### SS.5 · Pictures for songs that have none
**Gives:** old songs and songs from another machine get their shapes a little after they are first seen.

- `song_space.cpp` worker: `loadProject` → `lower` → `buildProjectPatch` → a draw list → off-screen image. Pauses while the transport runs. Songs over 5 MB
  get outlines and cables only.
- **First check:** whether `buildProjectPatch` with the device library may run off the UI thread. It is a free function, but its options
  are callbacks of the view (`typePanel`, `controlAnchor`) and faces are widgets. If faces can not be made off-thread, the background picture
  shows islands, cables and flat blocks, and the real one comes at the next save.
- **Tests:** a picture for every project in the test fixtures; the same outline as the live one; no file written in the song's folder.

### SS.6 · Search
**Gives:** find a song by typing (placing by hand went into SS.1).

- Typing in the path bar's list; what matches is lit, the rest dimmed; Enter flies there. A song just saved into the folder is shown arriving.
- **Tests:** find among 2,000 while typing; nothing moves by it.

## 8. Questions for the user

1. **Show the Live Sets too?** Not answered. SS.1 shows
   them in grey, with a switch, so that you can see your real years on day one. Going to one imports it.
2. **"Keep it open" as third answer beside Save and Don't save: good?** Recommended: yes, with Enter = Save and go.
3. **When does the old song stop?** Recommended: it plays through the whole flight and stops when the new one is there. The alternative is that it plays on
   until you press play in the new song; that needs two engines running at once.
4. **Dragging a song onto another folder: should that ever move the files?** Recommended: no. If you want it, then only with a question, as its own piece.
5. **Keep the last song open for the way back?** Recommended: yes, one song, about 100 MB.

My choices, easy to reverse: the song's name replaces "Master" in the path bar; places are grown until something else is chosen; folders come
before songs in both orders; in SS.1 the wheel never opens a song; a long name is broken into two or three lines, then cut at its end.
