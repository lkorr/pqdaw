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
- With the wheel (SS.7): as far as all of a song in view it is only looked at; closer, so that its outline leaves the view, and it opens from where the view is, once the
  wheel has come to rest: rolling past ten songs opens none.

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

As built (SS.2, SS.5, 2026-12-25). The first plan was: at save from the open window, in the background from the document alone, with flat blocks. Neither is
needed: **a second pqdaw without a window** (`pqdaw --song-pictures`) opens the song as this one would, lays out its real circuit view and draws it. One way for all songs, old and new,
Live Sets too, and it is the real thing. What it cannot do is load plugins: they are plates with their names, as large as their editors were when they were last open
(`app/editor_sizes.h`).

- **When:** a song somebody looks at on the map (40 px wide or more) that has no picture, or one of an older file, in another theme or order, or for a window of
  quite another shape. The largest first. Back in the song nothing more is begun. The helper runs below normal priority and goes after 20 s without work.
- **Where:** `<library data dir>/song-pictures`, one file a song, named after the file id of its folder. Never in the user's folder. One that belongs to no
  song of the map goes after 30 days.
- **What is in the file:** a stamp (size and time of the `project.pqd`), the look it was drawn in, the Master's outline, the shape of the canvas, and the
  picture at its own size and at every half of that down to 32 px, the smallest first. The halves are drawn as they are, not made from the large one, whose lines
  would fade.
- **Until it is there:** a plain island with the name in it. An old picture is shown until the new one comes.
- **The open song** is drawn as it is while it is large, and by its picture when it is smaller than a quarter of the canvas and the picture still has its shape.
- **The hand-over:** the song comes up laid out for the canvas its picture was drawn for, so nothing on it moves. Which groups are open is kept
  in the project file since IS.7b.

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

**In normal work: nothing.** No scan, no picture in memory, no draw call until the camera goes past Master, and nothing at a save.

**Reading the folder** (*measured* on the real song drive, warm, in Python, only directory listings):

| | |
|---|---|
| one folder with 185 songs | 10 ms |
| the whole tree: 965 songs, 10,238 directories listed, 229,000 entries | 0.84 s |

So: all on one worker, once the view goes past the song.

**The pictures** (SS.2). Of each song in sight a small copy (128 px and its halves) on one of four shared pages; one that is larger on the screen has the half of its picture
that fits as a texture of its own: 32 of them and 80 MB at most, 8 MB handed over in a frame. Back in the song only the small ones stay. Nothing is redrawn while the
camera stands.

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
**Gives:** the song map shows every song as its own circuit, islands and all, and going out of one and into another is one zoom.

As built (headers say design and cost): `views/song_picture.*` the file, `views/song_painter.cpp` a song drawn without a window, `views/song_pictures.*` the pictures in
sight (what is read, kept and asked for), `app/song_picture_maker.*` the helper process and `app/song_picture_child.cpp` its inside, `app/editor_sizes.*`;
`space_geo` gives an island its picture's shape, `space_paint.cpp` draws it, `SpaceLayer::laidOutFor` hands the canvas' shape over.

**Left:** a song that is saved gets its new picture when it is next looked at, not at the save.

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
Done with SS.2: they are drawn the same way.

### SS.7 · Into another song by the zoom alone
**Gives:** the wheel goes on: past a song's full view it opens, as a click on it does; with the card (SS.4) if this one has changes. Built (`SpaceLayer::zooming`): the
view neither flies nor returns to the whole song, one is in it as close as one was. Zooming back out before it is there ends it. A Live Set takes a click.

### SS.8 · A large song opens faster
**Gives:** "Opening…" is hardly seen. Sampled 2026-12-25, 134 tracks: 1.5 s of the UI thread, of it `CablePlans::of` 0.46 s, `viewLowering` 0.34 s, the rest of
`buildProjectPatch` about 0.5 s, `ProjectTab::create` 0.3 s. The first two are functions of the document alone: `SongFlight` makes
them on the thread that reads (`ReadProject::giveTo`), with the one `DeviceLibrary` of the process. Built 2026-12-25: 1.4 → 0.8 s.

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
before songs in both orders; a long name is broken into two or three lines, then cut at its end.
