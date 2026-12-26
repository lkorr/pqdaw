# IS · Circuit view: islands and switchable layouts (design, 2026-12-24)

Pictures: `build/drafts/circuit-mockups/20-I1-Song.png` (whole song), `23-I4-Zoomed-voices.png` (one track, the final look),
`22-I3…` (superseded), B1–B4 of the first round (`list.txt`). User's words are quoted.

## Slices
| | What | State |
|---|---|---|
| places | what the user drags is in the project (`SetCircuitPlaces`, `circuit_places.h`), the arranger's homes are view state | done |
| LOD.1 | pictures of UI parts with mips in the renderer (`picture_atlas`, `renderer_pictures`) | done |
| IS.1 – IS.3 | the seam: arranger, ground, regions; no picture moved | done |
| IS.4 | islands on screen: track nodes, arranger, outlines | done |
| IS.5 | camera: levels, path bar, layout switch, all tracks in the model. **First version for the user** | done |
| LOD.2 – LOD.5 | one look at every zoom | with IS.4 / IS.5 |
| IS.7a | drags that change the circuit, blocks and tracks | done |
| IS.7b | saved places, undo, Reset Layout; tracks by their node, several at once; double click into a group | done; not: drags inside a device group as undo steps, opened groups in the file |
| IS.8 | an opened group's strip, buttons and name on its island | done |
| IS.8d | marks seen from afar (Classic too): dead ends, notes refused, refused cables, plugins that are not there, frozen blocks | done |
| IS.8c | groups opened in any order: nothing on another, the signal left to right (Classic too) | done |
| NV.1 | a click goes one island in, a double click all the way, Q one out (user, 2026-12-25); NV.2: `Shift+F` = the window as large as the app | done |
| PL.1 | tracks and groups that sound show it with their level, also with the whole song in view (user, 2026-12-25) | done, Islands only |
| PL.3 | … by contour lines that move away from them, "like it's something vibrating", rather than a glow of the edge (user, 2026-12-25) | done |
| IS.9, IS.10 | stacked modules, lanes switched on | |
| IS.11 – IS.13 | Free, Columns, Cards | dropped (user, 2026-12-25: "99% sure" that only Islands stays) |
| IS.14 | Islands as the app's default; Classic stays in the switch, nothing is refined there | done |
| IS.15 | the strips deleted: only after the user has worked with Islands and says so | |
| IS.16 | where the islands lie: Master and the groups' own rows inside the outline, right unless the user moves them (dragged, or Mixer Side), an order by name, age or size, a shuffle (user, 2026-12-25) | patch in four slices: the arranger, the sides and their menu; the drag; Order and Shuffle; today's columns removed |

## IS.16: where the islands lie (2026-12-25)
The user: "Right now, the master out is always in the same position. And most of the project files have the same kind of weird jutting out shape. And every group always seems to have a cable coming out of the right."
After the variants: "Let's just default to idk on the right similar to how it is now (doesn't jut out though) when you load a new project but if the user moves the master it's remembered there so E own character".
- So a song gets its character from what the user moved, never from a number: Right for every song and group; the side, and the place, are in the project. A row moved by hand moves nothing but what is in its way.
- Order is an app setting (all songs look alike), Shuffle is the project's (`shuffles`, one undo step). Neither moves an island the user has put somewhere, nor a row to another side; but where on that side a row stands, a shuffle, another order and Reset Layout decide with the rest (kept at the very spot the 23-track song was 3 to 10 % looser: Q?-IS.16-a).
- A shuffle may go through the order backwards or start at another track in Track Order only; by name, age or size the order is what was asked for.
- By age = by track id: of the tracks that are there, a later one always has the larger id (one that was deleted, saved and opened can give its number to the next; the order stays right). A copy is as old as the copying.
- The outline of the whole song leaves out only an empty corner of more than a fifth of it (a group's: 4.5 %): with a few tracks it is one calm shape.
- No Left: a row reads left to right, its mixer would point into the song.
- Plans are not made again for a new track: it goes beside its neighbour in the order. Shuffle, another order and Reset Layout make one.

## Decided by the user
0. 2026-12-25: "99% sure we're just going to commit to only doing the islands look for the circuit view. So don't stress about refining details on the other views". So 1 is
   history: no Free, Columns or Cards; Classic is not refined, Islands is the default.
1. The Circuit window has four layouts to switch between, "users can just choose which one they like most":
   Free (B1; one track) which becomes Columns (B2, a console) when several tracks are selected; Cards (B3, track cards left);
   Islands (B4).
2. Islands: "everything is just nested groups". The master is the largest island; a group track is an island around its tracks;
   a track is an island; a device group (instrument, effect group) is an island in it, at any depth; sends are small islands.
   "I want more islands": no dash-dot frames inside a track island.
3. The whole song is always there. Selecting a track and opening it opens the view zoomed in on that track; scrolling out
   works at any time; a button zooms out one layer and one can jump to the groups around (path bar: Zoom out, Master › Synths › Keys).
4. The stacked-edges look (A6) belongs to MODULES that run in several copies (a Spread, a lane cable), not to the instrument group.
   In the code: `Node::maskLanes > 0` (doc::LaneWidths::on). It follows the cable: every module up to the Merge is a stack.
   Note polyphony is something else (`Node::voices`): text beside the instrument's name ("16 notes at once"), no stack.
5. The track in the circuit is a small track node, not a lane under the circuit; lanes can be switched on.

## Told to the user, no objection
- The app arranges until the user drags something; each layout keeps its own arrangement; the inside of device groups is shared.
- Modules look the same at every zoom: the real face, only smaller (user 2026-12-24). NO symbols, no flat far picture, no visible switch. Today's layout stays available until the user has tried the new ones.

## My choices (say so when it lands; easy to reverse)
- Groups in Free / Columns / Cards are drawn with the A1 frame (dash-dot, IN / OUT flags, title block), which the user picked first; one
  switch (`GroupLook { Frame, Island }`) picks the painter, so islands can be used there too.
- The layout is an app setting; the arrangements are saved in the project.
- The lane tabs of a stacked module (All, 1 … N: edit one lane) stay; the cards behind it are drawn as in I4 (offset up-right, up to 5).

## Rules for the outlines
- An island's outline is the iso-line of a smooth distance field round its members' rects. A member that is an island counts with its
  FINISHED outline (or a set of rects that contains it), so no inner island ever pokes out of the outer one (this went wrong in a mock-up).
- An island is always ONE closed shape: the cables between its members count as thin members (Dub Space split in two without that, I3).
- Outlines are view geometry only, computed when the scene is rebuilt or a member is dragged (that island and the ones around it),
  cached, never per frame. Idle costs nothing. Zoomed out they are simplified.
- Colours: the track's colour; a device group inside: instruments amber (`accent.primary`), effect groups `circuit.wireAudio`; deeper = lighter fill.

## Settled from PLAN.md's questions (my picks, obvious defaults; tell the user with the first version)
- Ctrl+wheel zooms, the wheel pans, as everywhere in the circuit today.
- Many tracks wrap into columns that fit the window.
- A track island dragged into a group island moves the track into that group (one undo step).
- Lane tabs of a stack show on hover / selection.
- A block dropped on the ground of an island AROUND its own stays in its track (the island stretches); in a foreign island it moves there.

## From the arranger draft (`arrange/`, accepted; the columns are gone since IS.16, the homes are as here)
- A track inserted mid-column goes right under its predecessor and the rest of the column moves down (track order wins over "nearest free spot").
- A wider island pushes the whole next column, not single islands.
- A stored home = id, x, y, user, parent, band; each sum row has a home of its own. The place store (P8) saves these.

## From the track node / path bar draft (`trackface/`, accepted)
- M is lit while the track sounds, as in the track header. Between clips the node shows the next one, after the last clip the last.
- Automation is not in the miniature.
- `lane_window.patch` must be pixel-identical: the lane goldens decide.

## From the outline draft (`outline/`, accepted; picture sent to the user 2026-12-24)
- `gap` must exceed the spacing of stacked rows; `distance` > 2 x `tolerance`.
- To do in IS.4: the outermost line stays within the arranger's `pad` (40): test it.

## User's decisions 2026-12-24, after seeing the outline preview and the symbols
- "I don't really want this different icon at different distances thing": one look at every distance; detail levels only as a hidden economy (draft: `lod/`).
- The islands look like I1 and I4: soft shapes, not straight runs with arcs. Reference with real modules at every size: `../circuit-mockups/24-Zoom-whole-song.png`,
  `24-Zoom-track.png`, clip `24-Zoom-clip.mp4` (script zoom_song.py: distance to the exact union, inner corners rounded, then softened).
- Names of islands are part of the drawing and scale with it: the larger the island, the larger its name.
- IS.6 is now "one look at every zoom" instead of symbols, arrow tags and dials; the track node keeps its face when small, too.

## One look at every zoom (`lod/DESIGN-LOD.md`, accepted 2026-12-24)
- Below 0.75 device px a unit a block is a picture of its real face (GPU, mips), above 1.0 the live face, between them a mix by the zoom alone.
- Its four open questions, my picks: live from 1.0; names shrink with their island; text always at its exact size; small meters refresh 6 to 30 times a second.
- Slices LOD.1 (renderer, needs nothing) .. LOD.5; they replace IS.6. LOD.2 after circuit2, LOD.3 / LOD.4 with IS.4 / IS.5.
- To watch: zooming over the whole imported set is 1.3-2.4 ms a frame by upper bounds, island outlines not included (budget 2 ms). Measure in IS.4.

## The soft outline (outline/, second version, accepted 2026-12-24)
- Looks like the zoom pictures the user chose (outline/side_by_side.png). Values: k = 16 instrument, 30 track, 42 group, 64 master; `distance` 24 / 44 / 44 / 74, `smoothing` 2.2 k, `ease` 2.33 k, `cable` 44.
- `distance` holds along straight runs only; at round bends a line comes as near as 0.37 of it. IS.4 leaves room for that (names, chips and handles stand on straight runs).
- `tolerance` = 0.15 px / zoom, worked out per zoom step, not per frame. Whole song 5 to 6 ms once: at opening and after a re-arrangement, off the frame if it shows; a dragged module 0.4 to 0.7 ms.
- Close up only the islands in sight are rebuilt (IS.4; not measured). A curved cable is one curve with `IslandCable::handle` (the two halves are not needed any more).

## Saved places (places/, accepted 2026-12-24 with its picks)
- places/DESIGN-PLACES.md replaces PLAN.md's `ViewState::circuitPlaces[4]`: what the user dragged is in the project (command `SetCircuitPlaces`, Meta, one undo step); what the arranger placed is view state (`circuitHomes`), never an edit.
- IS.7 also: drags inside a device group become undoable (a fifth set), and the groups the user opened or closed are saved in `ViewState`.
- Never built with the app: first run after landing is `-Affected` (document model), default tier. Lands before IS.4; touches no project_patch file.
