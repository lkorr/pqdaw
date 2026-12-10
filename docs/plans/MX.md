# MX: the Math module and the radial menu

User 2026-11-18: "a boolean / combining / math meta module, that receives two inputs, you change the sign in the
middle of the module by clicking on it to open up a nested popup menu of boolean values (< > == etc) or general math
functions … all of the important sound related functions one would possibly want in patching … two input functions,
oscilloscopes to show the input audio and an oscilloscope to show the outputting audio … clicking on the symbol should
open up options like a sims bubble text thing, where options open in a circle around (boolean, math etc) which open up
more options … one should be able to just manually enter values as well in an enterable value right below inputs."

Decisions (asked 2026-11-18):
- **A group preset** (one hierarchy, SPEC §15 2026-11-07; like the VCA, `pq/document/modules.h`): `ModuleKind::Math`,
  catalogue item `module:math`, name "Math". No new container, no meta type.
- **Op change swaps atoms**: picking an op rewrites the group's op subgraph (one undo step, recompile + click-free
  hot-swap). Zero runtime cost for the ops not chosen; the opened circuit shows the real op. Not automatable.
- **Categories in v1**: Compare, Logic, Arithmetic, Range, Geometry. (Audio / mod — ring mod, AM, crossfade, S&H,
  gate-by — left out by the user; don't add them.)
- **Oversampling** Off / 2× / 4× on the face, off by default: the group's own `oversample` setting
  (`kGroupOversample`, TX.group-oversample), not a new mechanism.
- **Layout** (user's sketch):
  ```
    (A)      [~ out scope ~]      (B)        ← In terminals A, B top corners
    [0.50]                      [0.00]       ← value entry boxes right below the inputs
   [~ A ~]     (    >    )      [~ B ~]      ← input scopes left / right, the op symbol in a big circle
                   (out)                     ← Out bottom centre
  ```

## Semantics (defaults chosen by the orchestrator; the most reversible choice — note any change as a Q)
- **Inputs**: A = In terminal A + value block "A"; B = second input + value block "B". A wire ADDS to the typed value
  (the wire law, PATCH_LANGUAGE §3.2), so unwired B with 0.5 typed is "compare against 0.5". Defaults A 0, B 0.
- **Truth on audio**: logic ops read a signal > 0 as true (±1 squares and 0/1 gates both work).
- **Compare and Logic output gates** (bool; reaching a real input it is 0 / 1 through the existing `gate_to_real`).
- **== is equal within a Tolerance**: |A − B| ≤ Tolerance, a third value block shown only while == or ≠ is the op
  (default 1e-3; 0 = exact, useful on stepped / integer control signals). ≠ is its negation.
- **Ops** (two-input unless marked; the symbol drawn in the circle in brackets):
  - Compare: A < B, A > B, A ≤ B, A ≥ B, A == B, A ≠ B (== / ≠ with tolerance)
  - Logic: and, or, xor, nand, nor, xnor, not A (unary)
  - Arithmetic: +, −, ×, ÷, mod, pow, average (A+B)/2, |A − B|
  - Range: min, max, clip A to ±|B|, wrap A into ±|B|, fold A into ±|B|
  - Geometry: atan2(A, B), hypot(A, B)
- **No NaN / Inf out** (an audio module must not blow up a mix): ÷ by |B| < 1e-9 → 0; mod by 0 → A; mod is floored
  (result has B's sign; `mod` atom semantics if they match, else built from `floor`); pow = sign(A)·|A|^B, and 0^negative → 0;
  wrap / fold / clip with B = 0 → 0. Write the rule into the module's header comment.
- **Ops are subgraphs of existing atoms** wherever possible (`gt lt ge le and or xor nand nor not add sub mul div mod pow
  abs sign floor frac clip min max sqrt select`); hypot = sqrt(A² + B²). **atan2 is a new stateless atom** (DSP kernel,
  JIT codegen, silence info: None; fast polynomial approximation, ≤ 1e-5 rad error, both backends), added to
  PATCH_LANGUAGE and the atom tables.
- **Op identity**: the group stores the op key as a setting (`math.op`, a string key like "gt", "hypot"); picking an op
  rebuilds the op subgraph from that key. If a user hand-edits the circuit inside, the face shows the stored op
  (no recognition pass); record that as a Q.
- **Scopes**: three oscilloscopes — A (after the value is added), B, Out — sharing ONE trigger (from A) and ONE timebase,
  so the three line up in time. Reuse the existing oscilloscope engine/face code (`pq/meta/oscilloscope.h`,
  `views/src/meta/scope_face.cpp`), reshaped: the input scopes small, the output scope the wide top box. How to share
  the trigger is the worker's call (a sync input on the scope engine, or one tap with three channels); no
  per-instance special case in the scope code that another module couldn't use. A closed / off-screen face must cost
  what an off-screen Oscilloscope costs today (measure the module with its face hidden vs a bare op).

## MX.1 Radial menu widget (ui) 👁
A general nested radial ("bubble") menu in `ui` (`pq/ui/radial_menu.h`), not Math-specific: any face can open it with a
tree of items (label, optional glyph, children).
- Opens centred on an anchor point (the clicked symbol). Level 1: category bubbles in a ring around the anchor. Hovering
  (or clicking) a category opens its children as a second ring / arc outward from that category; the open category
  stays highlighted. Clicking a leaf picks it and closes the menu. Esc, a click outside, or right-click closes it (Esc
  in a sub-ring first goes back one level).
- Typing filters: typed text (">", "max", "hyp") highlights matching leaves across all categories; Enter picks the
  best; Backspace edits. The current item is marked when opened.
- Rings stay on screen: clamp / rotate the arc at window edges. Text legible at the views' scales; colours from the theme
  tokens; a short open animation (≤ 120 ms, none while reduced-motion is set if that exists).
- Keyboard: arrows move around a ring, Right/Enter go in, Left/Esc go out.
- Tests through **real event dispatch** (window → overlay → widget), every path: hover-open, click-pick, type-pick,
  Esc out, click outside, the menu destroying itself and the scene rebuilding inside the pick handler (the TX.node-menu
  Tab-place crash came from exactly this). Goldens: closed / level 1 / level 2 / filtered, 1× and 2×.
- CPU: no allocation per frame while open (build the layout once per open / per level change); paint only while open.

## MX.2 Math module: preset, ops, atan2 (document + dsp + jit)
`ModuleKind::Math` in `pq/document/modules.h` / `modules.cpp`: `mathBlocks(ids, MathOptions, MathRoles*)` building the
group (In A, In B, value blocks A / B / Tolerance, the op subgraph, the three scope engines, Out), `mathOpInfos()` (key,
category, symbol, display name, arity, output is gate), and the edit that swaps the op subgraph (one undo step; keeps
the value blocks, wires into A / B and from Out). Spawned everywhere the VCA is (node menu, Add Free Device, browser,
`library_load`). The atan2 atom. Tests: every op against a C++ reference over a sweep incl. the edge cases above (0,
±tiny, ±huge, NaN-free), on both backends; op swap round-trips through save / load and undo; oversample setting lowers
to the region. **Does not do the face** (MX.3).

## MX.3 Math face 👁 (after MX.1 and MX.2)
The closed panel per the layout above: two value entry boxes (typed numbers; drag-to-adjust if the panel's number
element already supports it), the op circle (the symbol large, centred; click opens the MX.1 radial menu with the five
categories; picking applies the MX.2 op swap), the three scopes, the Off / 2× / 4× selector, the Tolerance box only
while == or ≠. Gate-output ops draw the output scope as a 0/1 trace. Real-dispatch tests: click symbol → pick op through the
menu → the circuit changed and undo restores it; type a value → it lowers. Goldens for a few ops; REVIEW entry.

## Lanes
- Lane w1: MX.1 → MX.3. Lane w2: MX.2 (MX.3 starts after both have merged).

---

# MX.6 / MX.7: typed equations, N inputs (user 2026-12-07)

User: "you should be able to click on the math symbol and just type entire math equations, letters a b c d etc that you
type will be the input nodes … make many variables if you so choose that then spawn more input nodes for each. so when
making a sidechain … I'd have it be A*(1-B) and B will be the envelope follower."

Decisions (asked 2026-12-07, the user said yes to the restated design):
- **The equation is the only truth.** The fixed op list, `MathOpInfo` codes, `kMathOpSetting` and `ops::setMathOp` are
  deleted (rule 6: no second path, no load conversion). One edit, `ops::setMathEquation(p, ids, group, text)` (one undo
  step), parses the text and rebuilds the atom subgraph. Default on spawn: `A*B`.
- **Variables are single letters A–Z**, case-insensitive (shown upper case). Anything longer is a function or constant.
  Each letter used gets what A and B have today (MX.5): a pass-through child group whose main input is the jack, a value
  block that is its normal (typed value until a cable arrives; default 0), a role. Inputs are ordered alphabetically.
- **A is the chain input**: when the equation uses A, the group's In terminal feeds A (as today). Other letters are
  jacks only. An equation without A leaves the group's In unread.
- **Changing the equation**: a new letter adds its side; a letter no longer used loses its side and the cables into it
  (same undo step); surviving letters keep child group, value, cables, Depth cables (ids unchanged). The wire from Out
  is kept.
- **Face**: equation in a text field across the top (click → type; Enter / focus loss commits, Esc cancels);
  right-click opens the MX.1 radial whose leaves WRITE an equation (`fold(A, B)`). Left column: one row per variable
  (jack, letter, value box, a tiny scope strip); the face grows taller with the variable count. The Out scope the big
  box on the right, Out jack, Oversample; Tolerance only while the equation has `==` / `!=`.
- **A bad equation** changes nothing: the field stays open showing the error (message + position).

## Grammar (MX.6)
Precedence low → high: `or` `xor` → `and` → comparisons `< > <= >= == !=` (also `=`, `≤ ≥ ≠`) → `+ -` → `* / %`
→ unary `- not !` → `^` (right-assoc) → call / primary. `&&` `||` accepted for and / or. Primary: number (`1`, `.5`,
`1e-3`), letter, `pi`, `(expr)`, `name(args)`. **Implicit multiply**: number·letter, number·`(`, letter·`(`, `)`·`(`,
`)`·letter, number·function (`2A`, `A(1-B)`, `2sin(A)`); two adjacent letters (`AB`) are an error naming the fix
(`A*B`), so a typo is not silently a product.
Functions (arity): `sin cos tan tanh exp log sqrt abs sign floor ceil round frac` (1), `min max` (2+), `mod pow
atan2 hypot avg absdiff wrap fold` (2), `clip` (2: ±|b|; 3: lo, hi), `softclip` (1), `lerp(a, b, t)`,
`if(c, x, y)`, `not(x)`, `nand nor xnor` (2), `db(x)` = db_to_gain, `todb(x)` = gain_to_db. sin / cos / tan in radians.
Semantics, unchanged from "Semantics" above: a value > 0 is true; comparisons and logic give 0 / 1 as a real wherever
arithmetic reads them (`A*(B>0.5)`), and stay a gate when they are the whole output (the Out scope's 0 / 1 scale);
`==` / `!=` use the Tolerance block; no NaN / Inf out (÷ |b| < 1e-9 → 0, mod 0 → a, pow = sign(a)·|a|^b with
0^negative → 0, log(x ≤ 0) and sqrt(x < 0) → 0, wrap / fold / clip by 0 → 0). The reference evaluator applies the same
rules in double.

## MX.6 Equation → atoms, N inputs (document; starts after BR.X, which touches Math)
- `pq/document/math_expr.h` (+ .cpp): tokenizer, recursive-descent parser → a small AST; errors as {message, offset};
  the variables used; `mathExprReference(ast, values[26], tolerance)` (double; the tests' oracle); canonical print
  (what the face shows: upper-case letters, single spaces around binary operators).
- Compiler AST → `BlockSet` of atoms in the group (replaces `mathOpBlocks`): **constant folding**, **common
  subexpression sharing** (hash-consing: `A*B + A*B` is one `mul`), `x*y + z` → `muladd`, `x^2` → `mul`, small integer
  powers by repeated mul, `x*1`, `x+0`, `--x` removed, `cos(x)` = `sin(x + π/2)` unless a cos atom is cheaper to add
  (then add it on both backends like atan2). The guards (÷, mod, pow, log, sqrt) are emitted only where the divisor /
  argument is not a constant that makes them moot (`A/2` is a `mul` by 0.5). Rule 1: count atoms per equation in a test
  (`A*(1-B)` is at most 2 arithmetic atoms).
- Storage: the canonical text. Settings are numbers, so add the smallest honest string home — worker's choice between a
  `std::string text` on `Device` (serialize, reader, ==, checks) and the equation element's `styleText`; say which and
  why in PROGRESS. The atoms are what runs; a hand-edited circuit keeps the stored text (Q?-MX.2-a stands).
- `MathRoles` / `mathInfo` / `MathOptions` generalised: sides keyed by letter (role setting = 1 + letter index; Tolerance
  gets its own number). `mathBlocks` takes `equation`. The panel is rebuilt by the same edit (`SetGroupPanel`, as
  `setLaneCount` does): MX.6 lays out a plain working face (equation shown as text in the old circle's place, a row per
  variable with jack + value box, Out scope) so the module is usable and its tests pass before MX.7.
- Update every user of the old API (tests/app/test_envelope_follower_module.cpp, test_lanes.cpp, both test_matrix.cpp,
  racks.cpp setting classification, catalog text). Matrix Guard uses `softClip(Kit&, Sig)`: keep that helper shared with
  the compiler.
- Tests: parser (precedence, implicit multiply, every error); compile vs `mathExprReference` over a value sweep incl.
  edge cases for every function and a set of mixed equations, on both backends; atom counts; variable add / remove
  keeps the ids, values and cables of surviving letters, drops the cables of a removed letter, undo restores all;
  save / load; `A*(1-B)` with an Envelope Follower into B ducks (extend test_envelope_follower_module). A parallel
  scenario only if the existing Math one no longer renders it.
- Verification row: "Document model, lowering…" → `-Affected` once after the rebase; plus `-Slow` only if an atom is
  added (cos).

## MX.7a Trace tap: N signals (engine; parallel to MX.6, other lane)
The `signal_tap` atom carries beat + 3 signals (panel.h "Trace taps", panel.cpp slot loop, lower.cpp `PortRef ch[3]`).
Generalise to beat + N (N ≤ 27: 26 variables + Out) in ONE ring so every strip is sample-aligned with Out and shares
the trigger: channel count a compile-time property of the tap instance (ring sized off-thread), the per-sample write
specialised / vectorised over channels, no cost change for the existing 1–3 signal taps (bench before / after), an
off-screen face still costs what it costs today. Verification row: DSP / engine → `-Affected -Slow`, ship link of
pq_bench_dsp.

## MX.7 Face 👁 (after MX.6 and MX.7a)
- `mathop` element becomes the equation field ("matheq"): draws the canonical text (shrinks to fit, then ellipsis;
  full text while editing), left-click starts typing with `FaceTypeIn` (null filter), commit → `setMathEquation`;
  on an error stays open, error text under the field and the offending span marked. Capture only target + group id in
  handlers (the element dies when the panel rebuilds).
- Right-click → radial (categories as before + Functions); a leaf writes its template (`A > B`, `fold(A, B)`; a
  "Patching" category: duck `A*(1-B)`, crossfade `lerp(A, B, C)`, ring mod `A*B`).
- Rows: jack, letter, value box, scope strip (style `trace` slot i of the one tap); Out scope right, gate scale when the
  output is a gate. Panel height = f(rows); width fixed. Rows keep 1:1 legibility at default Device height up to 4
  variables; beyond that the face scales as other tall panels do (AR follow-up "tall-panel scroll").
- Tests through real dispatch: click → type `A*(1-B)` → Enter → two rows, circuit changed, undo restores; typing `C`
  adds a third jack that takes a cable; a bad equation leaves the circuit; right-click radial pick writes an equation.
  Goldens: 1, 2, 4 variables, error state, 1× and 2× (the old math-face-* goldens are replaced). REVIEW entry.
- Verification row: UI behaviour → `-Target pq_tests_views -TestRegex pq_tests_views`.

---

# MX.9–MX.12 · Math is a container of Math modules (user 2026-12-08)

User: "within the math module will be an area you can zoom into that reveals more math modules connecting to other
modules, creating a circuit view. math modules are actually groups in disguise that you can create quickly by typing in
equations." Decisions (asked 2026-12-08):
- **One Math module per operation.** `A*(1-B) + sin(C)` holds four child Math modules (`1-A`, `A*B`, `sin(A)`,
  `A+B`), each a full `module:math` group with its own local equation and letters. A single-op module holds its atom(s)
  and is where the recursion ends. Constants live in the child's equation (`1-A`, `A*0.5`), not as loose value blocks.
- **Two-way.** The inner circuit is editable; the outer equation text is regenerated from it. An inner circuit that is
  no longer a pure expression (a non-Math child, an unconnected Out, a delay-free loop) turns the module into a plain
  group: the equation field goes, nothing else changes.
- **The circuit lives visibly inside the face** (user: "you aren't opening the group up to reveal the atomic components,
  rather you're zooming into a container that holds the circuit"). Math only; no change to how other groups open.
- **Delays in both notations**: `z^-1` (operator) and `X[-1]` (index); lowercase `y` is the module's own output.
- **Plot of the function** next to the scope; a frequency response when the equation has delays.
- Not in this run: the rational form `(B + C*z^-1) / (1 + D*z^-1)` (division by a polynomial in z read as feedback) →
  follow-up MX.13, unscheduled.

Facts the design rests on (verify in code, don't re-derive): nested groups flatten into one atom graph with bit-equal
output (`lower.h:450-467`, tests/app/test_nested_groups.cpp:265; depth limits `kMaxGroupDepth`,
`kMaxSubcircuitDepth = 64`); a `z1` atom exists (src/dsp/src/atoms.cpp:60) and lowering inserts an automatic z1 only on
a wire closing a delay-FREE cycle (`lower.h:309-329`); the `transfer` element draws a group's static curve
(`transfer_element.cpp`, `graph::StaticTransfer`) and `response` draws frequency responses.

Order: MX.9 → MX.10 ‖ MX.11 → MX.12.

## MX.9 Equation ↔ circuit of single-op Math modules (document + lowering)
- **Compile** (`math_expr.cpp`, `modules.cpp mathEquationBlocks`): the AST becomes a DAG of *module nodes*, one per
  operator / function call, after the existing folding and sharing (constant subtrees fold to a number; equal subtrees
  are ONE module feeding several). A node's local equation uses letters in operand order (`A`, `B`, …) with constant
  operands inlined (`1-A`, `clip(A, -1, 1)`, `A^2`). `setMathEquation` on a module whose equation is a single operation
  places atoms exactly as today (the leaf); on anything larger it places child `module:math` groups (built by the same
  `mathBlocks`, so each child has sides, normals, panel) and wires them. Children get a generated left → right layered
  layout. Variadic `min/max(a, b, c)` = one module with three inputs.
- **Peepholes move to where flattening happens**: `x*y + z` → `muladd`, and any other cross-operation rewrite the
  compiler does today (`x*1`, `--x`, ÷ const), must still happen for the flattened graph. Put them in one general pass
  over the flattened atom graph (graph / lowering side, both backends), not in the Math compiler; the per-module guards
  (÷, mod, pow, log, sqrt) stay per module. Rule 1: the existing atom-count tests (`A*(1-B)` ≤ 2 arithmetic atoms) must
  hold on the FLATTENED graph, and the pass-through side groups of children must cost nothing (assert scheduled atom
  count == today's for a set of equations; bench the Math scenario before / after on `release`).
- **Print** (`mathCircuitEquation(project, group) → optional<string>`): walk back from Out through child Math modules
  (substituting each child's equation, parenthesising by precedence), side letters, and constants; a shared module prints
  twice. Unwired child inputs print their normal value. Not printable → nullopt.
- **Sync, one hook**: after any committed edit that changes blocks / wires / child equations inside a `module:math`
  group, re-print and store it (same undo step), walking up through enclosing Math groups; new unbound inputs inside
  (a wire from a new side) add letters. nullopt → the group stops being Math: `module:math` marker and the equation
  element removed, sides / panel otherwise kept (a plain group; one-way, undo restores). Find the single place edits
  commit; no per-op special cases (memory: general mechanisms).
- Retyping the outer equation rebuilds the children (surviving letters keep ids / cables as in MX.6); hand-placed child
  positions are not preserved across a retype.
- Tests: compile → print round trip is canonical-stable over the MX.6 equation set; flattened output vs
  `mathExprReference` on both backends (reuse the MX.6 sweep); atom counts as above; inner edits through `ops::`
  (rewire, delete a child, change a child's equation, add a child, wire a non-Math block in → plain group; undo each);
  save / load; nesting depth of a long equation stays within the group limits (a child is one level; say what the worst
  case is).
- Verification row: DSP / JIT / lowering → `-Affected -Slow`, ship link of pq_bench_dsp.

## MX.10 Delays: `z^-n`, `X[-n]`, `y` (document; after MX.9)
- Grammar: lowercase `z` only as `z^-n` (n a positive integer literal ≤ 16; `z`, `z^1`, `z^0.5` are errors: "only
  z^-1, z^-2 …"). `z^-n` is a factor: it delays the product of the other factors of its term (`C*A*z^-1` =
  delay(C·A); `z^-1*A` the same). Postfix index `X[-n]` on a letter, `y`, or `(expr)` delays exactly that operand.
  `y` = this module's Out; every path from `y` back to Out must pass a delay, else error "y needs a delay (y[-1])".
  `Y` upper case stays an ordinary input letter; `e`, `z`, `y` lower case are reserved (MX.8 precedent).
- Circuit: a delay is a single-op Math module with equation `A*z^-1` holding one `z1` atom (check `atomBlockAllowed`
  admits it); `z^-n` is a chain of n, shared between equal operands (`A[-2]` reuses `A[-1]`'s module). `y` is a wire from
  the last module's output back in; confirm lowering adds NO automatic z1 to a loop that already holds one, and that the
  printer emits `y[-n]` for it (round trip). Canonical print: index form.
- `mathExprReference` becomes a per-sample simulator with state for equations with delays; tests: a one-pole
  (`A*B + y[-1]*(1-B)`) and a biquad typed as a difference equation against a double reference over an impulse and a
  sine sweep, both backends; state resets where other stateful atoms reset; denormals (rule 3); parallel scenario in
  tests/engine/test_parallel.cpp (a feature the existing tests don't render).
- Verification row: DSP / lowering → `-Affected -Slow`.

## MX.11 Circuit area on the Math face 👁 (views; after MX.9, parallel to MX.10)
- A `circuit` panel element (general element, used by `mathPanel` for any Math module with more than one operation):
  a framed region of the face that IS the group's interior — the child modules as real scene nodes (their own faces,
  recursively), the wires, and the group's letters / Out as terminals on the region's left / right edge. At the face's
  normal size it is a miniature (the existing level-of-detail steps: boxes → symbols → titles and pins); zooming the
  canvas into it (Ctrl+wheel, as anywhere) brings it to full detail. No open / close state, no mode.
- Interactive once its on-screen scale passes the "titles and pins" level: drag modules, wire, delete, Tab-add inside
  (lands in this group), type a child's equation; below that level clicks belong to the face. Every edit goes through
  the ordinary `ops::`, so MX.9's sync rewrites the equation field live.
- Single-op modules get a compact face: equation field + jacks + value boxes, no circuit region, no scopes (keeps a
  long equation's interior cheap to draw; rule 1: nothing inside is laid out or drawn while it is under the smallest
  level of detail, and child faces carry no trace taps).
- Tests through real window dispatch (memory: ui-tests-real-dispatch): zoom in, drag a wire between two inner modules →
  outer equation text changes; delete an inner module; type into an inner equation; a click at miniature scale does
  not edit. Goldens: face at 1×, zoomed interior, nested two levels. REVIEW entry.
- Verification row: UI behaviour → `-Target pq_tests_views -TestRegex pq_tests_views`.

## MX.12 Function plot 👁 (views + panel; after MX.10)
- The Math face gains a plot beside the Out scope: the existing `transfer` element in linear units (x = A over −1 … 1,
  y auto-fit to the curve, other letters held at their current values, live dot at the current A / Out). An equation
  without A plots against its first letter.
- With delays the static curve does not exist: show the magnitude response instead (log frequency, dB), computed from
  the linearised circuit around the current values via what `response` already uses; if the circuit is not linear in
  the plotted input, say so in the plot ("nonlinear + memory: no single curve") rather than draw something false.
- Verification row: UI behaviour → pq_tests_views; goldens for static, response, and the no-curve state.

## MX.14 z-plane view: poles, zeros, |H(z)| surface 👁 (user 2026-12-08; document + views)
User: "if it's [a curve] with memory, e.g. an IIR filter, display a poles / complex-plane diagram, a 3D image, since the
curve won't show." Note: an IIR filter is LINEAR with memory; poles and zeros exist only for linear time-invariant
circuits. A nonlinear circuit with memory gets the poles of its small-signal linearisation, labelled as such.
- **When**: every RESPONSE setup (mathPlotSetup: memory in the plotted letter or y). **Plotted letter of a RESPONSE
  setup** (added 2026-12-08, bug 2026-12-08_17-25-29): the first letter read through a delay (X[-n] / z^-n over an
  expression that reads it; y ignored) — the signal a filter filters: `X - (A * X + X[-1] - A * y[-1])` is a filter of
  X with coefficient A (linear in X, not in A; plotted against A it read "nonlinear"). None delayed (only y): A, else
  the first letter, as before. Static setups unchanged. The `mathplot` element gains two
  chips, `Response | z-plane`; z-plane is the default for RESPONSE setups (the user's ask); the choice is view state
  (per module instance, not saved). Static setups unchanged.
- **Extraction (document, `math_plot.{h,cpp}`)**: state space by probing `MathExprSimulator` — the state vector is every
  delay ring slot; the simulator gains `state()` / `setState()` (span of doubles, fixed order). A, B, C, D from unit
  perturbations of state and x at the held values with the x = 0 settled run subtracted (the affine offset is not
  part of H). Linear (the existing check): exact. Nonlinear: central differences (ε = 1e-6) around the settled
  operating point → kind `SmallSignal`, labelled "small-signal at rest". Then H(z) = num/den: den = charpoly(A), num from
  den ∗ first n+1 impulse-response samples; poles / zeros = roots (Aberth–Ehrlich, complex double); cancel pole–zero
  pairs closer than 1e-9 × scale (non-minimal realisations: unobservable ring slots); leading zeros/poles at z = 0 from
  pure delay kept (they are real). Order cap 32 states → "order > 32: no z-plane" label. Unstable circuits STILL show
  (that is the point: the pole outside |z| = 1 is drawn), labelled "unstable".
- **As built**: the mesh is POLAR over the disc |z| ≤ 1.3 (26 rings × 128 spokes, ring 20 = the unit circle exactly)
  instead of a square grid: the footprint is the same at every azimuth (a turn never rescales the view) and the traced
  unit circle lies on mesh vertices. The realisation is made minimal (Krylov reductions) before the characteristic
  polynomial, so redundant ring slots never reach the root finder; the 1e-9 cancellation stays as a safety net.
- **Surface (views, `math_plot_element.cpp`)**: |H(z)| in dB over Re, Im ∈ [−1.3, 1.3], a ~48 × 48 grid evaluated by
  Horner on num / den, clipped to an auto range (≤ 100 dB span, peaks at poles clipped flat), height-tinted mesh
  (filled quads painter-sorted, or wireframe if the panel renderer has no filled polygons — check), the unit circle
  traced ON the surface in the accent colour (it is the magnitude response wrapped round), poles × and zeros ○ on the
  floor plane with the unit circle and axes. Fixed default camera (az −35°, el 35°); drag rotates (az free, el 0–90°;
  90° = the classic top-down pole–zero plot), double-click resets. Recompute grid only on equation / held-value change;
  rotation re-projects cached vertices (no allocation per paint).
- **Cost**: UI thread, on change only; extraction ≤ n+1 simulator runs of the settle length + O(n³); grid 2.3k × order
  complex Horner. Measure worst (order 32) and put it in PROGRESS.
- **Tests**: document — one-pole, biquad (poles/zeros vs analytic to 1e-9), comb `A + 0.5*y[-8]` (8 poles on radius
  0.5^(1/8)), FIR `A - A[-1]` (zero at 1, pole at 0), unstable `A + 1.1*y[-1]` (pole 1.1, shown), `tanh(A + 0.9*y[-1])`
  small-signal (pole 0.9), redundant ring cancellation. Views — real-dispatch chip switch + drag rotate; goldens
  math-zplane-{biquad,topdown,unstable,smallsignal}.
- Verification row: document + views → `-Affected`.

## MX.15 Long delays: one fixed-length delay module per `z^-n` / `X[-n]`; z-plane from the equation (user 2026-12-08)
User: "use delay modules within the math thing and have them fixed to that sample size." Today `z^-n` is a chain of n
one-sample `z1` Math modules, so `kMathMaxDelay` = 16 (a comb, Karplus–Strong loop or short echo is out of reach).
- **Circuit**: a delay of n samples is ONE single-op Math module `A[-n]` holding one `delay_whole` atom (the existing
  integer-sample ring delay, src/graph atoms "delay_whole"), its length fixed at n (a setting / constant input, never
  modulated, never a letter). n = 1 may stay `z1` (cheaper; decide by measurement, but print the same either way).
  Printer: that module prints `A[-n]`; nested/adjacent delays fold as today (`X[-2][-3]` → `X[-5]`, the sum ≤ cap).
  The inner face shows n as a number; editing it rewrites the outer equation (two-way, MX.9 sync hook). No chains of
  z1 remain; no load conversion (no user projects).
- **Cap**: `kMathMaxDelay` = 65536 samples (at the module's rate, oversampling counted; say so in the error text).
  Ring memory per delay = n floats per lane / voice: preallocated at link, off the audio thread.
- **Feedback**: `y` must still pass a delay — a `delay_whole` of n ≥ 1 counts as the loop's delay. Check lowering
  accepts a loop broken by `delay_whole` without inserting an automatic z1 (and that the loop latency stays exactly n),
  as MX.10 did for z1. Engine test: `A + 0.5*y[-100]` impulse response = 1 at 0, 0.5 at 100, 0.25 at 200 … exactly.
- **Reference simulator** (`MathExprSimulator`): its per-node ring already handles n; keep it the oracle.
- **Transfer function from the expression, not by probing state** (replaces MX.14's state-space probing, which is
  O(slots³) and capped at 32): linearise each node at the operating point (Exact when linear in x — the existing check;
  SmallSignal: each op's derivative at rest, from the simulator's rest values), compose symbolically: every node's
  small-signal value = P(z)·x + Q(z)·y with P, Q SPARSE polynomials in z^-1 (term list: exponent → coefficient);
  H = P / (1 − Q). Order = max exponent. Delete the probing path and its 32-slot cap.
- **Uses of H**: the Response curve evaluates H(e^jω) directly (sparse: cost ∝ terms, not order), replacing the
  impulse-response sum where H exists (keep the impulse path only if something still needs it — probably nothing;
  Unstable / Unsettled labels then come from the poles, not from a decay run). The z-plane surface evaluates sparse H
  on the mesh; spokes grow with order (≥ 2 per pole angle, capped ~1024; measure the rotate re-sort cost).
- **Roots**: Aberth–Ehrlich on the sparse polynomials (good start: points on the circle of radius |c0/cn|^(1/n));
  up to order ~64 on the UI thread as now; above, on a background job (off the audio thread; result posted back to
  the element; "computing…" in the meantime; a newer request supersedes). Root cap 4096: above, poles / zeros are not
  drawn ("order N: too many poles to draw"), the surface and response still are. Pole–zero cancellation as MX.14.
- **Tests**: document — `A[-1000]` one module, prints back, two-way n edit; cap error at 65537; comb `A + 0.5*y[-100]`
  100 poles on radius 0.5^(1/100) (to 1e-9); `X - (A*X + X[-1] - A*y[-1])` unchanged (MX.14's case); small-signal
  `tanh(A + 0.9*y[-50])`. Engine — exact impulse response of the comb through the real engine (2-thread chaos pool,
  parallel_test.h); RtScope on the delay module's process. Views — z-plane of a 100-pole comb golden; response golden of
  the comb (100 peaks). Bench: one `delay_whole` vs n chained z1 at n = 16 (expect far cheaper).
- **Verification row**: document model + lowering + engine → `-Affected -Slow`.

## MX.16 Math programs: several lines, `sr` / `nyquist`, the plot at display rate (user 2026-12-08, bug 2026-12-08_20-51-34)
User: a Math module built by hand from Math modules (W = 2 pi A / 48000 → alpha → coefficients → biquad → X − it) "is
valid, makes a bandpass filter, but doesn't display the equations"; "type multiple lines of code … instantiate variables";
"add a nyquist variable".
- **Program text** (`math_expr.h` "MX.16": `MathScript`, `parseMathScript`, `mathScriptText`). Every line but the last
  is `name = expression`; the last line is the output (an expression, or `out = expression`). Names: a letter, then
  letters / digits / `_`; a single letter is the letter A–Z in either case. A single letter no line assigns is an
  input, as before; an unassigned longer name is an error naming it. A name is read as it is only below its line;
  delayed (`name[-n]`, or anywhere under a delay) from any line — its own (feedback on that line) or one above its
  definition (a loop across lines: two states feeding each other, e.g. the trapezoidal SVF). `y` is the module's Out
  (the last line) and, as any forward read, needs a delay. A line nobody reads is an error. One parser: a one-line text
  is the one-line program (`MathScript::single()`: exactly its `MathExpr`).
  - **`=`**: at the head of a line above the last, `name =` assigns. On the last line only `out =` does — `A = B` alone
    is still the comparison (a gate), as before MX.16.
- **Lowering = MX.9's container** (`modules.cpp` `mathEquationBlocks(MathScript)`): one child Math module per line,
  NAMED by its variable (the last: "out"), holding the line's expression as its own equation — the line's letters are
  that child's inputs (`MathScriptLine::reads`: which of them are other lines; a single-letter name keeps its letter, a
  longer one takes a free letter of that line, its first letter when free); reading a name = a cable from that line's
  child; the line's own name delayed = the child's `y`. A read from above the definition is a cable back up; the delay
  sits in the reading child, so every loop holds a delay module (no automatic z1).
- **Circuit → text** (`MathCircuits`, `modules.h` "Printed back"): an inner Math module is a LINE when it is named
  (anything but "Math"), feeds back on itself, or is a circuit of several operations that is read at more than one
  place; every other inner module is put into the text of what reads it, as MX.9 did (so a one-line equation still
  prints as one line). Lines in the order of the modules' ids (= the order typed) when that parses, else operands
  first. A line's name: the module's own when it is a usable name, else the one letter all its readers know it by
  (when no input or line has that letter), else `m<k>` (k: its line). The text is parsed again: what the parser
  refuses (a loop without a delay) is the no-equation state with the parser's reason. Renaming an inner module
  reprints (finishMath). A program inside a program prints only while the inner one is a single expression
  (`mathScriptFlatten`).
- **Face**: the equation box stays one line: a program shows its LAST line after an ellipsis, and the EXPAND MARK
  (three bars at the box's right end: always on a program, on hover / while typing otherwise). The mark, a click on a
  box that shows a program, or Ctrl+Enter in the box (open: with what was typed) open the EDITOR BUBBLE under the box
  (`pq/views/panel/math_program_editor.h`): `ui::CodeEditor` (the code font, line numbers, caret, selection, clipboard)
  with its own undo (Ctrl+Z / Ctrl+Y); Enter = new line, Ctrl+Enter or a press outside = commit, Esc = cancel; a
  refused text keeps the bubble open with the reason marked at the offending place (underline, gutter marker, message
  at the end of that line). As built: `ui::CodeEditor` instead of a new field on `ui::TextBuffer` — it is the app's
  multi-line editor already. Commit = `ops::setMathEquation` (one undo step). The plot shows while the program is one
  expression (no line feeding back on itself, no loop across lines); the circuit area always.
- **Opening an older project**: the loader gives every Math module in the no-equation state whose circuit prints now
  its text (`mathTextsRefreshed`): the report's module shows its program when opened.
- **Constants** `sr`, `nyquist` (= sr / 2): the rate the module RUNS at — the `sr` atom (a constant after
  specialisation: it follows the device rate and the module's Oversample), never a number folded at type time; the
  reference reads `MathExpr::rate` (the plot sets rate × oversample). Case-insensitive like `pi` (`S * R` is still two
  inputs). They print back (a Constant node keeps its name).
- **Plot at display rate** (follow-up to BR.Y): a cabled value moves the z-plane / Response every display frame for
  orders ≤ 64 — the plot polls its tap in its own frame tick (`Element::update`, due every frame while a cabled
  letter is live) and repaints when a value moved, not only on the readout grid.
- **Tests**: document — parser / printer / errors with offsets / flatten / simulator (band-pass, SVF across lines);
  lowering (children, names, cables), circuit → text by hand, rename, save / load. Engine — the report's project
  (tests/app/fixtures/mx16_bandpass): prints as a program, the program typed again renders what the hand-built circuit
  renders (interp + JIT, chaos pool) and the reference; the SVF program; `sr` at Oversample 1× / 2× / 4×. Views — the
  bubble by real dispatch; goldens.
- **Verification row**: document model + lowering → `-Affected -Slow`.

## MX.17 Plots for programs with feedback lines; inputs by cable at the area's edge (user 2026-12-09, bug 2026-12-08_20-57-19)
- **A · H(z) of a program** (`math_plot.h` "MX.17": `mathPlotSetup(MathScript)`, `mathPlotTransfer(MathScript)`). A
  program that is one expression plots as that expression (unchanged). Any other (a line feeding back on itself, lines
  reading each other from above) is a RESPONSE setup of the first input read through a delay on any line (none: X
  when read, else A, else the first input), and H is solved over the lines: a line the plotted input does not reach
  (the coefficient lines) is a number — the program's reference run with x = 0 until it stands still; every line it
  reaches is linearised as an expression is, with x, its own `y` and the lines it reads as sources (Exact when each is
  affine in them, else SmallSignal at the settled rest, NoRest when the run does not settle): one row per line of a
  linear system in sparse polynomials of z^-1, eliminated by cross-multiplication for the last line; num / den
  normalised; common factors cancel as pole-zero pairs in `mathPlotRoots`. `mathPanel` gives every program with a setup
  the plot element (its `equation` field the program's text when it is no single expression); the plot element parses
  either. The hand-built nested circuit prints as a program, so it is the same path. Display-rate rule of MX.16 holds
  (the coefficient lines are re-evaluated at every evaluation).
- **Load step kept** (`mathTextsRefreshed`): the face is a document panel (rows, plot element, circuit area) built by
  `mathPanel` from the text; deriving the text only where the face asks would leave the stored panel in the
  no-equation shape (no plot element, no letters' strips) or mean rebuilding panels in the view on every revision —
  a second `mathPanel` path. The refresh touches only modules stored in the no-equation state whose circuit prints.
- **B · inputs by cable** (`ops::addMathInput`, `ops::mathFreeLetter`; `ProjectCanvas` "MX.17"). (1) A plain press on
  an input pin that sits still draws a backwards cable (the W gesture without the key, in every circuit view; an
  orbiting main input still slides, W draws its cable); released on an output / an edge point it connects as if drawn
  the other way; released where pressed it is a click. (2) Inside a Math module's circuit area that cable taken to
  the area's left edge (a strip of 14 px either side, where no edge point is) shows a ghost point with "+ C" and,
  released, adds the input: the first of A, B, C, D, F … Z that is no input of the module and no single-letter name
  of a module inside; its side (jack + typed value 0) and the cable; text and face follow (finishMath); one undo
  step. The edge points are spaced evenly in member order (the new one last), not where the cable was released.
  (3) NOT done: an inner output dropped on the right edge replacing what feeds Out (a drop on the Out point adds a
  cable, as before: cables into one input sum). (4) An input nothing reads stays an input until the text is typed
  again (`setMathEquation` drops unread letters' sides: the existing rule).
- **Verification row**: document + views → `-Affected`.

## MX.17b A program's plot: no simulation per update (2026-12-09)
- `mathPlotTransfer(MathScript)`: the lines the plotted input does not reach (the coefficient lines) are plain
  evaluations at the held inputs, in line order (`rest()`: a delay reads its operand's held value); the lines it
  reaches rest at 0 for the exact (affine) case. The program's reference is run to a standstill only when a
  coefficient line has memory of its own (its own `y`, a read from above its definition) or for the small-signal case
  (`MathTransfer::settleSteps`: 0 otherwise; asserted in tests/document/test_math_plot.cpp "MX.17b").
- Measured (check preset, the band-pass program, cutoff moving): the transfer 17.4 → 7.6 µs per update (a one-line
  biquad's: 2.2 µs), its roots 2.2 µs. No separate cache of the lines' structure: finding which lines x reaches and
  the rows' shape is part of those 7.6 µs, against ~0.3 ms for the mesh.
- Not done (not small): the new edge point placed where the cable was released (the points are laid out evenly in
  member order: a stored position per point would be new document state); an inner output dropped on Out replacing
  what feeds it (cables into Out sum; a replace needs its own edit).

## MX.18 Unbounded zoom into nested circuits; cables inside areas; the round face of one operation 👁 (user 2026-12-09)
- **Cables inside areas** — cause: a press over a circuit area is over the module that holds it, and the CB.1 segment
  press was offered only on empty canvas / a lane / an opened group. One rule now (`ProjectCanvas::cablesUnder`): also
  inside an area from its edit level on (`areaAt`), at any depth; the press, the cursor and the double-click go through
  it. Nothing else was missing: the cable hit test already runs before the blocks. Offsets were already ÷ the blocks'
  scale (the interior's units); the 1e-3 floors on that scale are gone (`kOrthoMinScale`, the area scale's 1e-4 floor).
- **Zoom: the view roots itself** (`src/views/src/project_patch/root.cpp`; `LayoutOptions::root`,
  `ProjectPatch::rooted`, `Node::rootHost / areaOx / areaOy`). An interior nested N deep is drawn at the product of N
  area scales (depth 8 of the test: 1.2e-4), far under what float32 world coordinates resolve. So while ONE circuit
  area covers the whole canvas, the model is that interior alone in the group's own units (origin 0, scale 1:
  `placeAreas` places the root's module from its interior, `pruneRoot` keeps its subtree) and the canvas view is
  relative to it. Position = `rootPath()` (group ids, outermost first) + the local view, doubles. DOWN one level when an
  area covers the canvas, UP as soon as the root's area does not, checked the frame after the view moved
  (`CircuitCanvas::onViewMoved` → `rootCheck`), never inside an event, never while still. The view converts through
  `areaOx / areaOy / areaScale` of the level's block in the outer model, so nothing moves on screen (test: < 0.002 px
  across 9 re-roots each way). While rooted nothing outside the root is visible, so nothing outside is in the model:
  the background is the area's plate, the Far level is off (`setFarLevel`), the ruler hidden. Wire stretches keep their
  `hop`, so `Wire::route` reads the same in every frame.
- **Precision budget**: rooted coordinates are the interior's own (hundreds of units; ulp ≤ 6e-5); a wheel step's cap
  over an area (`zoomCapAt`) is the zoom at which that area covers the canvas about the pointer (≤ 1024), elsewhere 16
  (`kLeafZoom`); so a world ulp is < 0.07 px at any depth, typically < 0.002. Depth is bounded only by
  `doc::kMaxGroupDepth`.
- **Limits**: `CircuitCanvas::setZoomLimits` (the project patch: none), a step's FLOOR `zoomFloor()` = half the zoom
  that fits the whole scene, at most 1 (every circuit canvas: the wheel no longer zooms out past "the circuit with a
  margin"; `setView` and the fits are not clamped by it), a step's cap `onZoomCap`.
- **Level of detail** composes: `minZoom / boxZoom / sketchZoom` are thresholds on the on-screen scale ÷ the block's
  scale in the model it is in; in a rooted model the root's blocks have scale 1, so they are the plain BR.Y numbers.
- **In / out**: double-click on an area (or on anything in it too small to edit) → `enterInterior` (the interior
  whole, animated; the centre moves in a straight line on screen); Backspace with nothing to delete →
  `leaveInterior`; the crumbs at the top-left (`crumbs()`: track › group › …, shown while an area takes half the
  canvas) → `goToCrumb`; F → the whole project. Fits, Open in Circuit View and showing the view leave the roots.
- **Single operation** (`math_expr.h mathSingleOp`): ONE operation node whose operands are letters or constant
  subtrees — binary / unary operator, function call, delay of a letter. Not: a letter or number alone, an operation
  under an operation that reads an input, anything with y. Gives glyph + the constants before / after the first input.
- **Round face** (`modules.cpp mathPanelOf`, `mathPanelOp`; `math_element.cpp` op mode): circle 40 across (16 a jack
  past two inputs), 6 units of margin either side for the jacks: inputs on the left rim (first letter on top), Out on
  the right. The equation element (id 2) carries `op` / `opBefore` / `opAfter`: + − × ÷ and comparisons as strokes,
  functions in capitals, a power as x with its exponent raised, a delay as z with −n raised, a constant small on its
  side ("× 0.5", "1 −"), a function's constants under its name. No strip, rows, scope, plot. Hover: ring, the typed
  values of uncabled inputs ("A 0.50") on their jacks' rows in place of the glyph, BP.1's Bypass button; bypassed: the
  circle veiled (no "off" plate). Double-click (or Enter): the one-line bubble
  (`MathProgramEditor` oneLine: Enter sets); right-click: the radial menu, as on the box. A press is the block's.
  Used directly inside a Math module (where the compact face was: circuit areas, nested interiors) and, MX.18b (user,
  Q?-MX.18-a), on a track too (project patch, group interiors) instead of the full face. `finishMath` keeps
  "round while the text stands" and rebuilds the face with the text, both ways, in the edit's undo step. In an area it
  is its face from the sketch level on (`Node::mathOp`: boxZoom = sketchZoom). MX.15's "Delay n" row is gone (a delay
  module is z⁻ⁿ; n is typed with its equation).
- Tests: tests/views/test_deep_zoom.cpp (real dispatch), tests/document/test_math_circuit.cpp "MX.18 …".

## MX.19 Reset: a module's running state back to rest, live (user 2026-12-09)
- Why delete + undo "fixed" a blown-up loop: the recompile gave the track's unit an image whose unchanged nodes take
  their state over BY KEY (T1.9), so it did not clear what the NaN reached further on (a one-pole after the module, the
  master's state) either; only the deleted module came back fresh. Measured (tests/app/test_state_reset.cpp): after
  `A + 1.5 · y[−1]` blew up, inf sat in its y[−1], in the one-pole it fed and in the master's one-pole; B back to 0.5
  changes nothing (inf · 0.5).
- Engine (general, any block): `ProjectProgram::resetState(unit, keys, downstream)` → the unit's own task, at its next
  block not crossfading, writes `initStateEntry` (what a fresh image holds) into its CURRENT image's entries of those
  keys — every voice group and channel — and the `downstream` keys too only while a bus channel it produced in the last
  block was non-finite; `ProgramImage::stateReset` (sleep marks, delay scans, first-block param pass). No compile, no
  swap, no fade; param ramps (side table) untouched.
- Link (`project_link_reset.cpp`): the block, its members at any depth and the cables into them → own keys; what their
  nodes reach in the unit → downstream keys; every unit reading a bus they write (returns, sends, the master), and so
  on → downstream keys from its `in bus<k>` (orchestrator's call: a master that latched the NaN is what the button has
  to fix; a healthy one keeps its state).
- UI: "Reset" (caption "State") in the full face's foot, kind `reset` (panel.h kResetKind, modules.h kMathResetId); every
  block menu's "Reset State". No undo step. The compact face has none (block menu). No "stuck" highlight (no cheap
  signal without audio-thread work). No engine guard silences non-finite output today; none added.
- Tests: tests/engine/test_parallel.cpp "MX.19 oracle" (bit for bit at every thread count; A after the reset == a fresh
  A; per-voice lanes; C and the master reset only while non-finite; sibling untouched); tests/app/test_state_reset.cpp
  (interp + JIT through the link: the equation from zero state, no compile / JIT image, the sibling comb's tail, the
  healthy case); tests/views/test_math_reset.cpp (button and menu by real dispatch, golden math-face-reset-1x).
- Not tested: a lane-replicated module's copies (mapped through `LoweredProject::replicaBase`, not exercised).

## MX.20 z-plane / Response of a circuit non-linear in its feedback, at its operating point 👁 (ticket 2026-12-09_09-27-16)
- **Cause** (reproduced with the ticket's `A + y[-1] * B * y[-1]`, its project loaded): the linearisation zeroed the
  plotted letter, so the rest was always y* = 0, where d(B·y²)/dy = 2·B·y = 0 — H = 1, no pole, for every B and every
  input level. A correct linearisation at a useless point; the plot looked dead.
- **Rule** (two sentences): a circuit non-linear in its signal is linearised at the rest it reaches with the plotted
  input HELD AT ITS LEVEL — a cabled input's live RMS over the tap's newest 2048 frames (negative only when its mean is
  clearly below 0, |mean| ≥ RMS / 4), else its typed value — and y at the fixed point y* = R(y*) there (Newton from 0).
  When no fixed point exists at that level the plot says "no stable rest: unstable at this level" and shows the poles
  where the loop comes closest to one (min |R(y) − y|: R' = 1 there, so a pole on the unit circle).
- Why the input's level and not the output's RMS (the describing-function alternative): it keeps the point a true
  equilibrium of the map (y* = A + B y*² → pole 2 B y*, the analytic Jacobian), it gives "no rest at this level"
  exactly when the loop cannot hold a level (4 B A > 1), and a describing function of an even non-linearity (B y²) has
  no fundamental gain at all. Q?-MX.20-a.
- Labels: "small-signal at A = 0.2, y = 0.23" / "small-signal at A level 0.21 (live), y = 0.25"; ": no loop gain here"
  when the loop has no slope at the point (A silent: honest flat plot, named as such). Runaway: the "no stable rest"
  line, then the point. A step at the point (`(A > 0) + …` at A = 0: slopes at ε and 16 ε disagree) is NoRest.
- **Response view**: the same H (`MathResponseKind::Local`, the curve written, the same label at the top left with
  6 dB / 90° of headroom so the curves keep clear of it); Runaway: no curve, the same "no stable rest" text.
- **Programs**: x held at its level in the reference run; a run that never stands still but stays finite (a limit
  cycle) is Runaway, linearised at its last state.
- **Responsiveness**: a cabled coefficient (B) already re-evaluated per poll / display frame (BR.Y, MX.16). The live
  level is read per poll and per frame tick (`TraceTail::level`, 2048 floats: ~1 µs) and re-linearises only when it
  moved by > 3 % (floor 1e-3) — and only while the last H was not Exact (an affine H never reads the level: the
  biquad / band-pass paths are unchanged, settleSteps 0). A re-linearised z-plane costs ~0.35 ms (the whole surface:
  transfer, 128 × 27 |H| samples, roots, shading), the transfer itself µs.
- Tests: tests/document/test_math_plot.cpp "MX.20 …" (poles = 2 B y* at several B and levels, level 0, Runaway,
  linear unchanged, programs); tests/views/test_math_face.cpp "MX.20 …" (real face: B on a cable moves the drawn pole,
  steady level no evaluation, new level re-linearised, display-rate tick, linear circuit never reads it, Response the
  same H). Goldens: math-zplane-square-loop, math-plot-square-loop (new); math-zplane-smallsignal (label),
  math-plot-nocurve (now `(A > 0) + 0.5 * y[-1]`: tanh's loop has a local curve).

## MX.22 Impulse view on the Math plot 👁 (ticket 2026-12-09_17-18-09) · MX.22b round face block menu (Q?-MX.18b-a)
- Ticket: `tanh(A) + y[-1] * B` showed "nonlinear with memory: no single curve" (built before MX.20). Current main: the
  transfer is SmallSignal at A's level (tanh'(level) / (1 − B z^-1)), the Response view draws its Local curve, the
  z-plane its pole at B — no "no single curve" any more (tests/document/test_math_plot.cpp "MX.22 impulse (ticket …)").
- Impulse view: the third chip; doc::mathPlotImpulse (math_plot.h "MX.22"): Exact → recursion on H; otherwise the
  circuit run at the operating point with a ±kick (central difference), honest labels for unstable / no rest / does not
  settle / a step there. Recomputed only on a changed program / typed value / view, on the MX.20 3 % level rule, and for
  a cabled coefficient at most 15 / s while simulated (an Exact h is µs: per poll as before).
- MX.22b: the round face passes a right-click to the block; the block menu of every Math module gains "Equations…"
  (the radial, panel::openMathEquationRadial); the full face's box keeps its direct right-click.
- Tests: document "MX.22 …" (B^n, the biquad's analytic h, comb, pure delay, unstable, slow pole to the cap; the ticket's
  circuit at two levels; tanh loop vs its local H; step, unstable rest, runaway, square loop with a rest, programs);
  views "MX.22 …" (chips, stems at their values, re-evaluation rules, live level), "MX.22b …" (real dispatch: menu,
  Equations…, pick). Goldens math-plot-impulse / -impulse-long / -impulse-local (new); every Response / z-plane golden
  gains the third chip.

## MX.23 Math text is a small DSP language: `=` assigns on every line, `y =` is Out (ticket 2026-12-09_23-32-46)
User: "you should be able to properly code … declare variables … `=` to work, and `y =` to be the output … a single
line like `a + b` means `y = a + b` … a full programming language for dsp that recompiles into the most efficient
program". Today `y = X + C` on the last line parses as the comparison `y[-1] == X + C` (ticket 23-25-30 shot 4): a trap.
- **`name = expr` assigns on every line, the last included.** `y = expr` defines Out (at most once; a second `y =` is
  an error naming the line). Reading `y` follows the rule of every name: undelayed only below its line, delayed
  (`y[-1]`) anywhere. `out =` goes (no compat).
- **Out when no line assigns y**: the last line's value (a bare expression, or the last assignment). So `a + b` alone is
  `y = a + b`, as before.
- **Comparison is `==` only.** A single `=` anywhere but after a line's leading name is an error "use == to compare".
  The canonical text already prints `==`; stock content, fixtures and tests that type `A = B` move to `==`.
- **Implicit multiplication** after a number: `2pi`, `2a`, `2(a + b)`, `0.5sin(a)` are `2 * pi` … (same precedence as
  `*`, so `e^2pi` is `e^2 * pi`; write `e^(2pi)`). Also a constant followed by `(`: `pi(a / sr)` = `pi * (a / sr)`.
  Not between two letters (`ab` stays an error / a long name). The canonical text prints the explicit `*`.
- `samplerate` is a spelling of `sr`.
- Assigned names stay internal: they lower to the line children as MX.16 does, never jacks. Only unassigned single
  letters are inputs (the ticket's `w = 2pi * a / b; y = (a*x + a*x[-1] + a*y[-1]) * w` has inputs A, B, X).
- Errors point at the offending token (as today). Header `math_expr.h` comment block is the spec: update it.
- Tests: document "MX.23 …" (y on a middle line with lines after, y twice, `=` as comparison error, `2pi`, `e^2pi`,
  `pi(…)`, the ticket's program lowers with inputs A B X and runs the same as the hand-expanded single line).

## MX.24 Spawned / simple Math modules: full face by default, equation always visible, opened on demand; fixed plot view; canvas works while typing 👁 (tickets 2026-12-09_23-25-30, 23-32-46; spec changed by the user twice on 2026-12-10)
- **Insert Math** (Tab menu, Create menu, any "new Math path": `kMathDefaultEquation` = `A`, no typed values) makes the
  FULL face with the identity `A` (Out = A); the equation box takes the keys with its text selected (typing replaces it,
  Escape keeps `A`): `ProjectPatchView::finishSpawn` → `CircuitCanvas::focusFaceText` → `Face::focusText` →
  `Element::focusText` (general: any new block's first text field; only the equation box has one today). Never the
  round `×` face of A * B that MX.18b's default produced.
- **Round (one-operation) face**: its equation is ALWAYS shown as a small label in a strip `kMathOpLabelH` (12 units)
  above the circle (the panel is that much taller; the equation element covers strip and circle), `*` / `-` drawn as
  × / −, fitted 7 … 4.5 units then cut. Hovered: underlined, a text cursor. A click on the label (or Enter on the selected
  module, or the existing double-click) opens the one-line editor over the label, anchored to the module.
- **Opening a round face** (user 2026-12-10, replacing "scopes when zoomed" and "scopes beside the jacks"): Shift+click
  on the circle, or its CHEVRON at the circle's bottom, opens it: `doc::ops::setMathOpen` — the group's `mathOpen`
  setting (model.h "Math faces": saved with the group) and, in the same undo step, its inside built again. Opened, a
  single operation has the ordinary FULL face wherever it is (also inside a Math module, where an ordinary module is
  compact — Q?-MX.24-a): equation strip, input rows with their scopes, the Out scope, the transfer plot, and the circuit
  area with the operation inside as ONE CHILD Math module (its round face). A wrapper, because the full face could not
  show a leaf's interior: a circuit area draws its members' FACES (modules), and a leaf's atom block has none — it is
  drawn only at the canvas's top level, so the area showed its cables ending in a gap (checked by rendering). Closed,
  the child goes and the atom comes back (setMathEquation `wrap` = the flag). The flag overrides MX.18b's "round
  while the text is one operation"; a COLLAPSE control (an up-chevron at the box's left end, `kMathCollapseField` on the
  equation element, only while the text is one operation) clears it. Taps follow the full face's rules (one trace tap
  while opened; a closed round face has none: no per-block cost).
- **Transfer-curve plot (static view)**: no auto-fit any more. A FIXED view, −R … R on BOTH axes, R = 2^`mathPlotZoom`
  (the group's setting, −6 … 6, default 0: ±1; the plot element's `kMathPlotZoomField`). Chips at the plot's top left:
  `−` (out, R × 2), `+` (in, R / 2), `±R` (back to ±1, lit while zoomed); each one undo step. The view moves only when the
  user changes it. Response / z-plane / Impulse keep their own scaling.
- **Canvas while editing**: with the equation box, the one-line bubble or the program editor focused, Ctrl+wheel, the
  wheel and middle-drag (over the canvas OR over the bubble) pan / zoom the canvas as always: the bubble hands those to
  the widget it was opened from (`MathProgramEditor::toCanvas`; outside it through the overlay's `onOutsidePointer`, which
  now also sees the wheel and releases). The plain wheel over a program editor whose lines overflow still scrolls them
  (Q?-MX.24-b). The bubble keeps the focus, text and caret; the equation element re-anchors it at every paint
  (`MathProgramEditor::follow`). The face's own box was never blocked (the canvas gets the wheel; a press elsewhere
  commits).
- Tests: document "MX.24 …" (tests/document/test_math_circuit.cpp: open / collapse / saved / zoom field / inside a
  module); views "MX.24 …" (tests/views/test_math_face.cpp, real window / overlay dispatch: Tab-insert Math → full face,
  box typing with A selected, `a + b` Enter; label hover cursor + click → bubble over the label; Shift+click, chevron and
  collapse, save / load; Ctrl+wheel and MMB drag over canvas and bubble while editing, the bubble follows; the box while
  typing; the plot stays ±1 while a typed value moves the curve, the chips zoom and reset). Goldens: math-face-opened
  (new), math-op-sheet (the label), the static plots (fixed ±1 view).
