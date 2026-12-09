# CB — cables

## CB.1 · orthogonal cables for signal wires

User 2026-12-08: "add an alternative cable / change the cabling system; not-modulating wires will just be normal
run-of-the-mill Max/MSP-like cables / wires with right angles and such, no physics, and a clean easy intuitive way to
shuffle and order the cabling around. Modulation wires can for now continue to be the physics cables." "Alternative" =
the two kinds coexist by what a wire connects to; there is no preference and no switch.

### Signal vs modulation, in code terms
`project_patch::Edge` (model.cpp `route()`): an edge with `cable` (isCable: everything but the bus structure — routes,
sends, a mixer's output) is

- a **modulation cable** when its target port is a parameter: `Port::param`, or `Port::anchored` (the cable lands on a
  control of a face / panel — also a closed group's main input drawn onto the control it is added to, TX.cable-look).
  Unchanged: the hanging rope of `circuit/cables.h` (`CableSim`: rest catenary, Verlet swing, sleep).
- a **signal cable** otherwise (`Builder::signalCable`): notes, chain links, audio / lane cables into inputs, jacks,
  group frame sockets, a band's input socket, an Audio In, a lane's notes into its tuning block. `Edge::ortho`, and in
  the scene `SceneWire::ortho` (with `cable` still set: it is drawn over the blocks, hit, plugged, lit and keyed as a
  cable).

No rule names a module type: the test is on the port the wire ends on.

### The path function (`pq/views/circuit/ortho.h`, `src/circuit/ortho.cpp`)
`orthoPath(OrthoEnds, OrthoRoute) → OrthoPath`: pure, no allocation, ≤ 6 points.

- `OrthoEnds`: a, b; the direction it leaves (`da`) and the direction it travels on arrival (`db`); the two blocks'
  boxes; `scale` (the smaller of the two blocks' scales, ≤ 1: every length below is × scale); `wide` (a lane ribbon).
  Directions: a port on a block's side → Right; an orbiting port → the axis nearest the outline's normal where it sits
  (`orbitDir`); a lane's tap on its top edge → Up; a tuning block's bottom input → Up.
- Worked out in the frame where it leaves to the right (8 symmetries), then mapped back:
  - **Straight** — same line, target ahead.
  - **Z** — target ahead by ≥ 2 min stubs: H, V at the midpoint, H. Free: `Mid`.
  - **S** — target behind (feedback): out a stub, V, back along a rail, V, in. The rail runs through the gap between
    the two blocks when they leave one (≥ 2 clearances), else below or above both by a clearance, whichever is the
    shorter way round (ties: below). Free: `First`, `Rail`, `Last`.
  - **U** — the target is entered travelling back: out past both, V, in. Free: `Mid`.
  - **L** / **N** — entered at a right angle: one corner when it lies ahead, else out, V, across, in. Free (N): `First`,
    `Last`.
  - No routing round other blocks (confirmed: simple path + manual tidying).
- Constants (world units at scale 1): stub 14, min stub 8, clearance 14, lane 7 (ribbon 12), corner radius 5.
- `OrthoPath::free[slot]`: the segment, whether it is vertical, its place now (`pos`), its automatic place (`base`), its
  clamp (`lo`, `hi`: the first / last stub keeps the min stub), and `key` (order among equals, below).

### The stored offset
`doc::Wire::route` — `std::vector<WireRoute>` (`mid`, `first`, `rail`, `last`), one per stretch the wire is drawn in (a
wire across opened groups' frames is drawn socket to socket: `Edge::hop`). Each value is an offset **from the automatic
place** of that free segment along the world axis it moves on, in world units ÷ scale — so it survives moving the
blocks, and a cable that turns from a Z into an S and back keeps both. View only: `SetWireRoute{wires}` is a Meta
change (never a compile), one command for several wires = one undo step; saved as `"route": [mid, first, rail, last,
…]` on the wire; cleared when a wire is re-plugged (`setFrom` / `setTo`), left out of the frozen-content comparison as
the tap is.

### Bundles (lanes)
`orthoLanes(ends, manual, lanes, scratch, pinned)`: free segments of different cables that want (nearly) the same line
over a common stretch form a group (union-find over the sorted places: nearer than a lane, overlapping by more than a
touch); each group is spread by a minimum-separation pass (pooled neighbours, the pool's mean place kept; a `pinned`
segment — the one being dragged — keeps its place exactly and the rest make room). Order: by wanted place, then `key`
(Z: going down, the one from further down turns first; mirrored going up; nested turns: the longer one outside) so
auto bundles do not cross needlessly. Segments already a lane apart are left alone, so an arranged bundle is stable.
Run when a scene is built (`routeOrthoWires`: the scene's points for the far chunks and the grid), when the canvas
takes a scene, and on each move of a segment drag. Not while blocks are lifted (their cables keep their lanes until
the drop's scene), and never per frame.

### Canvas (`CircuitCanvas`)
- `CableSim` holds both kinds, so drawing, hit tests, bounds, damage, glow and the hit grid stay one code path: an
  orthogonal cable's points are its path's corners, placed by `setOrtho` only when its ends / directions / boxes /
  offsets differ, never awake (no step, no frame). `orthoPlaces()` counts paths computed, `cableLanePasses()` the
  bundle passes: a test asserts both stand still on a still canvas, through paints and frames.
- Drawing: the corners rounded in device space (`orthoRounded`: exact normals; a corner too tight to round is a mitre),
  the tube's 7-lane ribbon with a symmetric "lead" profile (it turns corners: no side is up), the same shadow, glow,
  flow light, arrow (half way by arc length), lane grooves + count badge (a third of the way), plugs.
- Orbiting ports: a port with a signal cable keeps its default side (input left, output right) unless the user pinned
  it; modulation ropes alone turn a port. A pinned port's cable leaves along the axis nearest its normal.
- Gestures (host: `ProjectCanvas`): hover lights the segment and shows ResizeEW / ResizeNS; a drag
  (`beginCableRoute` / `dragCableRoute` / `endCableRoute`) moves it, snapping (5 px; Alt: off) to a lane beside the
  other segments and to its automatic place; on release the dragged cable's offset and those of the segments that made
  room are stored (`ProjectPatchView::routeCables`, "Route Cable"). Double-click: that segment automatic. Context
  menu on a cable: Automatic Route, Tidy (Selected) Cables; on a band / the rack: Tidy Cables.
- Everything else on a cable goes through the same points as before (select, Delete, X-cut and re-plug, Tab / Z
  insert, Shift-drag splice, z⁻¹ / "!" badges, readouts).

### Not in CB.1
- The cable being drawn out on the pointer stays a rope until it is dropped (what it is going to be is not known
  before it lands).
- Routing round blocks.

## CB.2 · thinner, three arrows, modules over cables, arrangement pan, `z5` in the node menu

User 2026-12-09: "make the orthogonal cables a bit thinner"; "the arrows always happen directly in the center which
looks weird since that's the inflection point; there should probably be two arrows in the 1/3 and 2/3 point as well as
the halfway point"; "cables that move OVER modules; if you drag a module on top of the cable it should just sit on top
of the cabling so you can choose to cover up or hide cabling if you want"; "in arrangement view, clicking the mouse
button should let you drag the view around like you can in circuit view"; "typing in 'zX' in tab menu while hovering
over a cable should give you the option to just append a z-x delay to that cable".

### Look
- Tube: `kOrthoTube` = 0.7 of a rope's width (4.5 → 3.15 world units at scale 1; never under 1 device px). Shadow, glow,
  halo, twin-lead groove and lane grooves are in units of the tube, so they follow. Ribbon: × 1.7 as before. Lanes of a
  bundle: `kOrthoLane` 7 → 5.5, `kOrthoLaneWide` 12 → 9.5 (the same gap between tubes). Plugs keep their size. The hit
  width is the rope's (`cableReach`: ≥ 4 px each side). Ropes unchanged.
- Level-of-detail thresholds (shadow from 3 px, grooves, badge) go by the width before the thinning (`CableDraw::ref`),
  the lane grooves by the real ribbon width (≥ 4 px).

### Arrows (`orthoArrows`, ortho.h — pure, unit-tested)
- Three, at 1/3, 1/2, 2/3 of the path length; arrow half-width = tube/2 + 2.5 px, length 1.7 × that.
- Only on straight stretches: at least the corner's radius + half an arrow from every bend, and clear of the plugs.
- An arrow that lands on a bend slides to the nearest straight place (own segment or just past the corner; equally
  near → away from the middle, so symmetric paths stay symmetric); if its segment has no straight stretch (a short
  jog) it would go to the middle of the longer neighbour. A slid arrow is dropped when it lands on a segment that
  already carries one or nearer than 3 arrow lengths to another: a Z with a short jog shows two (1/3, 2/3), an L two.
- Shorter than 30 arrow lengths (≈ 200 px at zoom 1): one, in the middle of the longest straight stretch. Shorter than
  7: none (as before).
- A lane cable's count badge is placed by the same rule at 1/3 (`orthoStraightAt`) and replaces the arrow under it.
- Arrows are static (they carry no state); the flow light runs through the whole tube as before.

### Modules over cables
- Paint order per nesting level (`SceneNode::level`; 0 = the canvas, + 1 inside a Math module's circuit area):
  underlay (bands, opened group frames) → traces → **signal cables of the level** → bodies / faces of the level → …
  next level … → ropes, loose cable, the under-cables' plugs → ports → overlays.
- A signal cable's plugs are drawn after the blocks, on their ports; a plug whose port another block covers is left out.
  A cable into a jack that sits inside its own block's face has that last stretch drawn over the face.
- On top while held: the cable whose segment is being dragged; the cables of blocks being dragged (they go under at
  the drop).
- Hit test = picture: a covered stretch does not take the pointer (the block does); hover, selection, Tab / Z insert,
  X-cut and the segment drag all go through `hitTest` / `cableAt`. A lifted block does not cover (Shift-drag splice
  still finds the cable under it).
- Selection / hover halo: part of the cable, so hidden under blocks too.
- Modulation ropes: unchanged, over the blocks (they end on controls on the faces).
- Opened group frames are backdrops: cables inside show on them, under the blocks inside; a cable merely crossing an
  opened frame shows too (it is not a block). Closed groups / panels are blocks: they cover.
- Cost: one cable batch per level in view + one plug batch; nothing per block. Far level of detail: unchanged (cables
  are in the cached wire chunks, already under the node chunks and faces).

### Arrangement pan
- The circuit canvas pans with a middle-button drag (and Alt + left drag; cursor Move, no inertia). The arrangement
  takes the middle-button drag: `ArrangementView::panPointer`, called first by `LaneCanvas`, `BottomLanes` and the
  arrangement's own `Ruler` — horizontal through `scrollByPx` (the shared time window), vertical through the track
  scroll view; whole device px, 1:1; the handled press captures the pointer; cursor Move while it runs; capture loss
  ends it. No selection, no edit, no undo entry. Alt + left drag is NOT added there (Alt-drag copies clips).
- Piano roll / clip editors: their own widgets (`NoteAreaWidget` …), no shared timeline base — not done here.

### `z5` in the node menu
- `NodeMenuOptions::typed / onTyped`: a query the opener understands is offered as the first row (unless an entry's
  name is exactly the query, TM.1). The project patch view: `delayQuery` — `z5`, `z-5`, `z^-5`, `z⁻5` (superscript
  digits too), 1 … `kMathMaxDelay`; row "Delay z^-5 (5 samples)", chip DELAY.
- Chosen: a Math module added and `setMathEquation("A[-n]")` in the same composed step (`NodeChoice::equation`), then
  exactly the menu's usual path — over a cable `insertOnEdge` (splice: one undo step; signal, lane and modulation
  cables, inside groups / areas as any insert; not offered on a notes cable), else `spawnNode` at the pointer.
