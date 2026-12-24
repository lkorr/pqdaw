#pragma once

// Built-in modules (BS.4: one part of them; what a module is, the catalogue: modules.h).

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/document/math_expr.h"
#include "pq/document/model.h"
#include "pq/document/panel.h"

namespace pq::doc {

// ---- MX.2 / MX.6: the Math module (docs/plans/MX.md "Semantics", "MX.6 / MX.7"; pq/document/math_expr.h) ------------
// A group computing ONE TYPED EQUATION of up to 26 inputs (math_expr.h: the grammar and what every operator and function
// gives): `A * (1 - B)`, `fold(A, B)`, `if(A > B, C, 0)`. The equation is the only truth of what the module is; each
// letter A–Z it uses is an input jack with a typed value. Built only from atom and value blocks:
//   sides    per letter used: a child group named by the letter (role kMathRoleSetting = 1 + the letter's index) that
//            passes its In to its Out — its main input is the letter's JACK (a cable from anywhere; inputBinding) — and
//            a value block of the same name and role in the Math group (the VCA curve: fine ±1 over the middle of the
//            knob, out to ±20000; 0 unless MathOptions::values says) wired as the NORMAL of that input (model.h Wire::normal): the side reads
//            its typed value — and whatever modulates it — only while no cable reaches its jack; a cable REPLACES it.
//            Depth cables into the value add in units (lower.h depthInUnits).
//            ORDER (BR17.F, user 2026-12-18: "there is no main input"): the letters are a USER-ORDERED LIST — each side's
//            child group holds its place (kMathOrderSetting); mathLetterOrder lists them. The module's FIRST PORT is the
//            first letter in that list (mathChainLetter): the Math group's In terminal is wired into that side's jack,
//            and the face's jack for it is the group's main input; the others are jacks only (a module without letters
//            leaves In unread). A typed equation's new letters go after the ones there (in letter order); a fresh
//            module's in letter order; a renamed letter keeps its place; ops::setMathOrder reorders (the face's rows
//            and ports follow).
//   Tolerance a value block (role kMathToleranceRole; 0 … 1 on an Exp0 curve, default 1e-3) read by == and != only.
//            MX.9: while the equation has == or != the Tolerance has a JACK like a letter's — a pass-through child group
//            of the same role (MathRoles::toleranceIn) whose normal the value block is; the equation reads the jack. A
//            Math module inside a Math module gets the enclosing one's Tolerance through it (a cable from the outer
//            jack: one Tolerance control for the whole equation). The face shows no jack for it.
//   the equation  MX.9 (docs/plans/MX.md "MX.9–MX.12 · Math is a container of Math modules"): ONE MATH MODULE PER
//            OPERATION. An equation of at most one operation (`A * B`, `1 - A`, `clip(A, -1, 1)`, `A ^ 2`, `2 * pi * A`;
//            constant operands are part of the operation) is a LEAF: the group's direct atom blocks and its unroled
//            value blocks (constants) — mathExprCompile's program placed as blocks: constants folded, guards only
//            where a constant does not make them moot (A / 2 is one mul). An equation with more operations holds one
//            CHILD MATH MODULE per operator / function call (math_expr.h mathExprModules: equal subexpressions are one
//            child feeding several; each child a full Math group built by mathBlocks with its own single-operation
//            equation, letters in operand order, sides, normals and a compact face without scopes — no trace tap),
//            cabled sides → children → the group's Out (a child's A through its main input, its other letters through
//            their jacks). Groups flatten (lower.h "GROUPS"), so what the engine schedules is the atoms of every
//            operation; what reaches across two operations is the optimiser's (pq/graph/optimise.h: `x * y + z` one
//            muladd, −(−x), x + (−y) …), not this module's. A comparison or logic as the outermost operation leaves a
//            gate on Out.
//   the text the canonical equation (mathExprText) is the `text` style field of the panel's "equation" element (the
//            one string home: settings are numbers; the panel is rebuilt with every equation anyway, in the same undo
//            step). ops::setMathEquation parses a new text and rebuilds: the equation's blocks (atoms, constants, child
//            groups with all inside them) are swapped, a new letter gets its side, a letter no longer used loses its
//            side and the cables into it, surviving letters keep child group, value, cables (ids unchanged), the wires
//            from Out stay.
//   TWO-WAY (MX.9)  the circuit inside is the truth and the text follows it: after every command that changes blocks,
//            cables or typed values inside a Math group, the equation is printed again from the circuit
//            (mathCircuitEquation) and stored, in the same undo step, for that group and every Math group around it
//            (apply.cpp finishMath: the one place; no edit knows about it). MX.10: a circuit that is momentarily no
//            expression (a cable off Out, a half-wired module, a foreign block in the way; BR17.F: a loop without a
//            delay of its own prints with the automatic z⁻¹ lowering gives the cable that closes it, as [-1])
//            leaves the module a Math module in the NO-EQUATION STATE: the equation element's text is "" and its
//            kMathReasonField says why (a short sentence for the face, e.g. "nothing reaches Out"); MathInfo::equation
//            is "" and MathInfo::reason that sentence. Sides, Tolerance, face and everything inside stay. As soon as a
//            later command makes the inside an expression again its text comes back; typing an equation into the field
//            in that state rebuilds the inside as usual. (Only taking the Tolerance block itself out ends Math-ness: the
//            group is then a plain group and its face loses the equation element.)
//   delays   MX.10 / MX.15 (math_expr.h "DELAYS"): X[-n] / z^-n is ONE DELAY MODULE — a single-operation Math module
//            with the equation `A[-n]` (a MathExpr whose root is MathOp::Delay; MathExpr::delays says an equation has
//            any): a z1 atom for n = 1, else a `delay_whole` atom read n samples back — its time a constant n / sr (sr
//            the module's rate, oversampling counted: exactly n samples once the compiler folds it), its ring sized by
//            that constant (no `max`: pq/graph schedule.cpp), n floats per lane allocated at link —; n is fixed (a
//            constant, never a letter, never modulated). It is a single operation: its face is the round one (MX.18,
//            z⁻ⁿ; n is typed with its equation, every one around it follows). y is a cable from the module Out
//            reads back into the circuit (an equation with y is never a leaf). Lowering adds no automatic delay to such
//            a loop: the z1 / delay_whole is on it (lower.cpp splitsLoops), so the loop's latency is exactly n. The
//            printer turns a loop back to the module Out reads into y and refuses one without a delay on the way;
//            delay modules in a row print as one delay of the sum, refused past kMathMaxDelay.
// NO NaN / INF OUT for finite inputs: math_expr.h "SEMANTICS" (÷ by |b| < 1e-9 → 0, mod 0 → a, pow, log, sqrt, wrap /
// fold / clip by 0 → 0 …).
//   soft clip  softclip(x) and the Matrix's Guard: c + d / (1 + |d|), c = clip(x, −1, 1), d = x − c (six atoms, no
//            branch): for |x| ≤ 1 d is 0 and the result is x bit for bit; beyond, sign(x)·(1 + e / (1 + e)) with
//            e = |x| − 1 — continuous with slope 1 at ±1 (C1), monotonic, |out| < 2.
// The group's `oversample` setting (TX.group-oversample, 0 Off / 1 2× / 2 4× on the face) runs it in a region.
// A FRESH module (the default MathOptions) is `A` (MX.24: the identity, on the full face): it passes its input; a letter an
// equation adds later starts at 0.
// A module INSIDE a Math module has the COMPACT face (MX.9; mathPanel `compact`, 180 wide): the equation, a row per
// letter (jack, letter, typed value) and the Out jack with the same element ids, no scope — so no trace tap. The face
// FOLLOWS CONTEXT (MX.10): a Math module directly inside a Math module has the compact face, anywhere else the full
// one; finishMath re-faces a module whenever a command moves it in or out (Tab-add inside, paste, drag out), in the
// same undo step. A module of ONE operation (A * B, sin(A) …) has neither: its round face
// (mathPanelOp, MX.18 / MX.18b) in and out of Math modules alike — unless its `mathOpen` setting asks for the full face (MX.24).
// Its face (MX.7; mathPanel rebuilds it for the equation, 300 wide, taller with more letters): the "equation" element
// across the top (the text; click: type a new one, right-click: the radial menu of templates; the line under its box
// shows a refused equation's message); on the left a row per letter — its jack, its letter, its typed value (a number
// box; MX.21: it also names the trace tap — bindings 2 … and style `trace`, its slot — so while a cable replaces the
// typed value it shows the cable's live value), a strip scope of its signal —; the Out scope on the right, on a 0 / 1 scale while the equation gives a gate;
// below, Tolerance (only while the equation has == or !=), Oversample and the Out jack. ONE trace tap (panel.h "Trace
// taps") carries every letter's side in letter order and then the group's output: each scope binds all of them and
// draws its slot (style `slot`; the strips green, Out the accent: style `colour`), so every strip is sample-aligned with
// Out. Rows are kMathRowPitch apart from kMathRowTop; a row's strip is element kMathStripId + the letter's index.
inline constexpr float kMathRowTop = 45.0f, kMathRowPitch = 24.0f;
inline constexpr uint32_t kMathStripId = 100;
// MX.11 (docs/plans/MX.md "MX.11"; panel.h kCircuitKind): a module of more than one operation has a CIRCUIT AREA
// (element kMathCircuitId) — its interior, drawn by the project patch as real blocks: on the full face across it under
// the rows and the Out scope, kMathCircuitH tall (the foot under it); on the compact face under the rows,
// kMathCompactCircuitH tall. A single operation (a leaf) has none.
inline constexpr uint32_t kMathCircuitId = 9;
inline constexpr float kMathCircuitH = 132.0f, kMathCompactCircuitH = 96.0f;
// MX.12 (docs/plans/MX.md "MX.12"; pq/document/math_plot.h): the FUNCTION PLOT (element kMathPlotId, kind kMathPlotKind)
// on the full face only, across it under the rows and the Out scope (284 × kMathPlotH; the circuit area, then the foot,
// under it), while the equation reads a letter. Static equations: Out over the plotted letter at −1 … 1; with memory in
// it: the magnitude response. Its fields: `equation` (the canonical text) and `letters` (the face's letters in row
// order, "AB"); its slots: 0 the group, 1 the Tolerance's value block, 2 … 2 + n − 1 each letter's value block (Data
// bindings: they NAME what the plot reads — it is no control of them; the element reads their values, and the group's
// oversampling, through bindings of its own), then the face's trace signals (the scopes' bindings: the plot reads the
// newest samples of their one tap — the live dot, a cabled letter's value).
inline constexpr uint32_t kMathPlotId = 8;
inline constexpr float kMathPlotH = 88.0f;
inline constexpr std::string_view kMathPlotKind = "mathplot";
// MX.19 (panel.h kResetKind): the full face's Reset button, in its foot between Tolerance and Out (the compact face has
// none: a module inside a Math module is reset with the one around it, or from its block menu).
inline constexpr uint32_t kMathResetId = 98;
inline constexpr size_t kMathPlotValueSlot = 2;  // the first letter's value block
inline constexpr double kSoftClipBound = 2.0;  // FD.4: |soft clip| stays below it
inline constexpr std::string_view kMathRoleSetting = "mathRole";
inline constexpr std::string_view kMathOrderSetting = "mathOrder";  // BR17.F: a side's place in the letters' list
inline constexpr std::string_view kMathDefaultEquation = "X";  // MX.24 / BR17.F: a new Math module passes its input (full face)
inline constexpr std::string_view kMathEquationKind = "equation", kMathEquationField = "text";  // the panel element, its field
// MX.10: the equation element's field saying why a Math module has no equation (its text ""), absent otherwise; and
// the equation it last had (a leaf's atoms are only recognised against a text: when they are that text's blocks again
// it prints again).
inline constexpr std::string_view kMathReasonField = "reason", kMathLastField = "last";
inline constexpr uint32_t kMathToleranceRole = kMathLetters + 1;
// 0: none; 1 … 26: the side of letter 'A' + role − 1; kMathToleranceRole.
uint32_t mathRole(const Device& d) noexcept;
struct MathSide {
  DeviceId in;     // the child group (its main input: the jack; its main output: the letter's signal)
  DeviceId value;  // the value block, the jack's normal
  bool valid() const noexcept { return in.valid() && value.valid(); }
};
struct MathRoles {
  DeviceId group;
  std::array<MathSide, kMathLetters> sides;  // by letter; invalid: not used
  std::array<double, kMathLetters> order{};  // BR17.F: each side's place (kMathOrderSetting; lower first)
  DeviceId tolerance;    // the Tolerance value block
  DeviceId toleranceIn;  // MX.9: its jack (a child group; what == / != read), invalid while the equation has neither
  // The equation's blocks: a leaf's atoms and constants; else the child Math modules (MX.9: every direct member
  // without a role that is an atom, a value block or a group).
  std::vector<DeviceId> op;
  bool children = false;  // MX.10: `op` holds a group (a circuit of modules: the face's area shows it, whatever it prints)
};
// BR17.F (modules.h "ORDER"): the letters with a side in their order (by place, then letter), and the first of them
// (the module's first port; none: no letters).
std::vector<uint32_t> mathLetterOrder(const MathRoles& r);
std::optional<uint32_t> mathChainLetter(const MathRoles& r) noexcept;
struct MathOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = "Math"
  std::string_view equation = kMathDefaultEquation;  // (one that does not parse: the default)
  std::vector<uint32_t> letters;  // BR22.C: the jacks' order (0 = A …), those not named after them by letter
  // Typed values by letter ('A' …), in units; others 0. (MX.24: the fresh module is `A`: none.)
  std::vector<std::pair<char, double>> values;
  double tolerance = kMathDefaultTolerance;
  uint32_t oversample = 0;  // the group's `oversample` exponent (0: none)
  bool active = true;
  bool compact = false;  // MX.9: the compact face (mathPanel): a module inside a Math module
};
BlockSet mathBlocks(IdSource& ids, const MathOptions& o = {}, MathRoles* roles = nullptr);
// MX.9: the same for a parsed equation (`o.equation` unread).
BlockSet mathBlocks(IdSource& ids, const MathOptions& o, const MathExpr& e, MathRoles* roles = nullptr);
// MX.16 (math_expr.h "MX.16"; docs/plans/MX.md "MX.16"): a PROGRAM — a text of several lines. Its circuit is MX.9's
// container: every line is one CHILD Math module (compact face) NAMED BY ITS VARIABLE (the output line's — `y =`, else the last — is "out"),
// holding that line's expression (itself one module per operation inside, as any equation); a name read on a line is a
// cable from that line's child into the reading child's input of the letter the line gave it (MathScriptLine::reads),
// an input letter a cable from the module's side; the output line's child feeds Out. A line's own name delayed is its child's y;
// a line read above its definition a cable back up (the delay is in the reading child: every loop holds one). The
// module's sides are the program's inputs (MathScript::variables). A one-line script is exactly its equation's blocks.
// Printed back (mathCircuitEquation): one line per inner Math module that is NAMED (anything but "Math"), feeds back on
// itself, or is a circuit of several operations read at more than one place — every other inner module is put into the
// text of what reads it, as before; lines in the order of their modules' ids (the order typed) when that is a valid
// program, else operands first; a line's name is its module's when that is a usable one, else the one letter every
// reader knows it by (when no input or line has it), else m1, m2 ….
BlockSet mathBlocks(IdSource& ids, const MathOptions& o, const MathScript& s, MathRoles* roles = nullptr);
// One side of Math group `group`: letter's child group, its value block (typed `value`, in units), the normal between
// them and, for A, the wire from the group's In terminal.
// (BR17.F: the chain input's wire from the group's In is not part of it: mathChainWire, made by who places the sides.)
// `order`: the side's place (kMathOrderSetting).
BlockSet mathSideBlocks(IdSource& ids, DeviceId group, uint32_t letter, double value, MathSide& side, double order);
Wire mathChainWire(IdSource& ids, DeviceId group, const MathSide& side);
// MX.9: the Tolerance jack of Math group `group` (a pass-through child group, `tolerance` — the value block — its
// normal); its id in `jack`.
BlockSet mathToleranceBlocks(IdSource& ids, DeviceId group, DeviceId tolerance, DeviceId& jack);
// The blocks of equation `e` inside `roles.group`, reading its sides and its Tolerance jack, the result wired into the
// group's Out terminal: what mathBlocks and ops::setMathEquation place. A leaf's atoms, else the child Math modules and
// the cables between them (MX.9, above).
// MX.24 `wrap`: a single operation as one child Math module (an opened face: setMathOpen) instead of its atoms.
BlockSet mathEquationBlocks(IdSource& ids, const MathExpr& e, const MathRoles& roles, bool wrap = false);
BlockSet mathEquationBlocks(IdSource& ids, const MathScript& s, const MathRoles& roles, bool wrap = false);  // MX.16
// The face of a Math group with equation `e` (its canonical text stored on the equation element). `compact` (MX.9: a
// module inside a Math module): the equation, a row per letter (jack, letter, typed value) and the Out jack — no scope,
// so no trace tap: an equation's inside costs what its atoms cost. MX.10: `e` empty (root < 0) is the no-equation
// state: text "", `reason` in kMathReasonField, `last` in kMathLastField; the Tolerance control shows while the module
// has a Tolerance jack.
// MX.16: of a program (the equation element's text is all its lines; the circuit area always). MX.17: the plot shows
// for every program that has a setup (math_plot.h mathPlotSetup(MathScript)): its `equation` field is the
// program's own text (the element plots it as one expression where it is one: math_expr.h mathScriptFlatten).
// MX.24: what the group's face settings (model.h "Math faces") ask of its face: `open` a single operation's full face
// (with its circuit area, the operation inside, and kMathCollapseField on the equation element: the box's collapse
// control) instead of the round one — the full face wherever the module is; `zoom` the plot's static view, ±2^zoom
// (kMathPlotZoomField on the plot element while not 0).
struct MathFace {
  bool open = false;
  int32_t zoom = 0;
};
MathFace mathFaceOf(const Device& group) noexcept;
inline constexpr std::string_view kMathCollapseField = "collapse", kMathPlotZoomField = "zoom";
Panel mathPanel(const MathScript& s, const MathRoles& roles, bool compact = false, const MathFace& face = {});
Panel mathPanel(const MathExpr& e, const MathRoles& roles, bool compact = false, std::string_view reason = {},
                std::string_view last = {}, const MathFace& face = {});
// Whether `panel` is a Math module's compact face (no scope on it; MX.18's round face has none either: mathPanelOp).
bool mathPanelCompact(const Panel& panel) noexcept;
// MX.18 (docs/plans/MX.md "MX.18"): the ROUND FACE of a single operation (math_expr.h mathSingleOp; no circuit inside)
// wherever it is (MX.18b: on a track too, instead of the full face; inside a Math module instead of the compact one): a circle kMathOpDiameter
// across (larger for more than two inputs: kMathOpPitch a jack), the operation's glyph in it, the input jacks on its
// left edge (the first letter on top), the Out jack on its right; no title, no rows, no scope, no plot. Its equation
// element (id 2, kMathEquationKind: the stored text as on every Math face) carries the glyph in kMathOpField (non-empty:
// this face) and the constant operands in kMathOpBeforeField / kMathOpAfterField; its bindings after the group's are
// the letters' typed values in letter order (shown beside their jacks while hovered). The face follows the equation
// both ways with every edit (apply.cpp finishMath: the same undo step as the text).
inline constexpr std::string_view kMathOpField = "op", kMathOpBeforeField = "opBefore", kMathOpAfterField = "opAfter";
// MX.24: the round face's EQUATION LABEL — the text, small, in a strip kMathOpLabelH tall above the circle (the panel is
// that much taller; the equation element covers strip and circle): a click on it types a new equation (the one-line
// bubble). Shift+click on the circle, or its chevron (the circle's bottom), sets `mathOpen` (the full face).
inline constexpr float kMathOpDiameter = 40.0f, kMathOpPitch = 16.0f, kMathOpMargin = 6.0f, kMathOpLabelH = 12.0f;
bool mathPanelOp(const Panel& panel) noexcept;
// MX.15: the letter a delay module's equation `X[-n]` delays (0 = A), or −1 when `e` is no such single delay.
int32_t mathDelayLetter(const MathExpr& e) noexcept;
// The Math group `group` (found by its Tolerance block), nullopt: not one. `roles.op`: above; `equation` the stored
// text ("" in the no-equation state, or when the panel lost its equation element).
struct MathInfo {
  MathRoles roles;
  std::string equation;
  std::string reason;  // MX.10: equation "": why (kMathReasonField)
  std::string last;    // MX.10: equation "": the equation it last had (kMathLastField)
};
std::optional<MathInfo> mathInfo(const Project& p, DeviceId group);
// MX.9 (above "TWO-WAY"): the equation Math group `group`'s inner circuit computes, canonical (mathExprText), or nullopt
// when the inside is not a pure expression. A LEAF prints its stored equation while what its Out reads is exactly that
// equation's blocks. Otherwise the circuit is walked back from the Out terminal: a letter's side prints the letter; a
// child Math module its own (printed) equation with each of its letters replaced by what is cabled into that input
// (several cables into one input: their sum, as the engine adds them; none: the input's typed value, to 6 digits; the
// brackets the precedence asks for); an unroled value block nothing drives its value. A shared child prints once per
// use. Not printable: a block of any other kind on the way (an atom, a non-Math group, a cable from outside the group),
// a switched-off child, nothing into Out, a typed value something modulates, a loop other than MX.10's y (a cable back
// from the ONE module Out reads: printed y, and every y must pass a delay module), a module inside with a y of its own.
// What Out does not read is not looked at (a block added inside and not cabled yet changes nothing). Whose Tolerance a
// child's == reads is no part of the text. O(what Out reads): every child is printed once per walk, a loop ends it.
// `why` (MX.10): when not printable, the first reason met (the face's kMathReasonField).
std::optional<std::string> mathCircuitEquation(const Project& p, DeviceId group, std::string* why = nullptr);
// MX.16: `s` with every Math module that is in the no-equation state but whose circuit prints now given its text and
// face (apply.cpp; the loader calls it: a project saved before programs printed shows them when opened). `s` itself
// when there is none.
Snapshot mathTextsRefreshed(const Snapshot& s);
// The same for several groups of one project (finishMath: a group and those around it), sharing the wire index and
// every group's result.
class MathCircuits {
public:
  explicit MathCircuits(const Project& p);
  ~MathCircuits();
  MathCircuits(const MathCircuits&) = delete;
  MathCircuits& operator=(const MathCircuits&) = delete;
  std::optional<std::string> equation(DeviceId group, std::string* why = nullptr);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace pq::doc
