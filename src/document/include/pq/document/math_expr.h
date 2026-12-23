#pragma once

// MX.6 (docs/plans/MX.md "MX.6 / MX.7", "Grammar"): the Math module's typed equation — text → AST → atoms.
//
//   parseMathExpr      text → MathExpr (a small AST), or an error {message, byte offset}
//   mathExprText       the canonical text (what the face shows and the module stores): letters as typed (BR21.C: never
//                      capitalised), one space
//                      around binary operators, `not X`, `-X`, functions lower case `fold(A, B)`, the fewest brackets
//                      the precedence allows; parse(text(e)) is e again
//   mathExprReference  the equation's value in double: the tests' oracle (the rules below)
//   mathExprCompile    AST → MathProgram: a DAG of stateless atoms (pq/graph atoms), constants folded, common
//                      subexpressions shared, guards only where a constant does not make them moot. modules.cpp
//                      (mathEquationBlocks) places it as blocks.
//
// GRAMMAR, precedence low → high:
//   or xor (also ||)  →  and (&&)  →  < > <= >= == != (also ≤ ≥ ≠)  →  + -  →  * / %  →  unary - not !  →  ^ (right
//   associative; its right side may be a unary: 2^-A)  →  primary
//   MX.23: comparison is `==` only. A single `=` is an assignment, and only right after a line's leading name
//   (`name = expr`: below, "MX.16 / MX.23"); anywhere else it is the error "use == to compare".
//   primary: a number (1, .5, 1e-3), a letter A–Z except E (a VARIABLE, an input jack of the module; a–x lower case
//   are the same letters, printed as typed; e / E is no input — a program may define it —, y and z are reserved:
//   below), sr / nyquist, (expr), function(args), y. BR21.C: an identifier is a WHOLE name (letters, digits, _): `ab`
//   and `b1` are names, never products; a name nobody defines is the error "'ab' is not defined".
//   DELAYS (MX.10; docs/plans/MX.md "MX.10"): an equation with delays has STATE (it is a difference equation).
//     X[-n]   postfix on a letter, y or (expr): that operand n samples ago (n a whole number 1 … kMathMaxDelay = 65536
//             samples at the module's rate — an oversampled module's samples are shorter; 0 before the first n samples).
//             A[-1][-1] is A[-2]. Not on a number, constant or call (write (…)[-n]).
//     z^-n    a FACTOR of a product: it delays the product of the other factors of its term — C*A*z^-1 and z^-1*C*A are
//             (C * A)[-1]; two z factors add. Only z^-1 … z^-65536 (z, z^1, z^0.5 are errors); not after / or %, not alone.
//     y       lower case: this module's own Out (feedback). Every path from y to the result must pass a delay, else the
//             error "y needs a delay (y[-1])". Upper-case Y and Z are ordinary input letters (so y and z, like e, are
//             case-sensitive: e / E the constant, y the output, z the delay operator, Y / Z variables).
//     The canonical text uses the index form: A * B + y[-1] * (1 - B), (C * A)[-1].
//   CONSTANTS: BR21.C — none built in but the rate (pi, tau, e and phi are gone: a program defines what it needs,
//   `pi = 3.14159265`). The 25 input letters are A–D, F–Z. MX.16: sr — the sample rate THE MODULE RUNS AT (its Oversample setting counted: 96000 in a 2× module at 48 kHz) —
//   and nyquist = sr / 2. They are no numbers of the text: the engine reads the rate where the module runs (the `sr`
//   atom, a constant after specialisation: it follows a device rate change and the Oversample setting), the reference
//   reads MathExpr::rate (48000 unless set). Nothing is folded across them (A ^ sr is the general power). MX.23:
//   `samplerate` is another spelling of sr (the canonical text prints sr).
//   PROGRAMS (MX.16; docs/plans/MX.md "MX.16"): a text of several lines is a MathScript — below, "MX.16".
//   IMPLICIT MULTIPLY (the precedence of *): BR21.C — only a NUMBER before a name, a function or a bracket (2A, 2sin(A),
//   3(A + B)); everything else writes its * (A * (1 - B), (A + 1) * (B + 1); `A(1 - B)` is the error "an operator is
//   missing"). The implied * binds as * does, so after ^ it ends the exponent: A^2B is A^2 * B. The canonical text
//   prints the explicit *.
//   Functions: sin cos tan tanh exp log sqrt abs sign floor ceil round frac softclip not db todb, and MX.8: sinh cosh
//   asin acos atan ln log2 log10 exp2 trunc cbrt (1 argument);
//   min max (2 or more); mod pow atan2 hypot avg absdiff wrap fold nand nor xnor (2); clip (2: ±|b|; 3: lo, hi);
//   lerp(a, b, t); if(c, x, y). sin / cos / tan / atan2 in radians.
//
// SEMANTICS (reals; the atoms compute them in float32):
//   truth      x > 0. Comparisons and logic give a GATE: 0 / 1 wherever arithmetic reads it (A*(B>0.5)); an equation
//              whose outermost operation is one outputs a gate (MathExpr::gate).
//   == !=      |a − b| ≤ Tolerance / > Tolerance (the module's Tolerance block; MathExpr::tolerance says it is read)
//   NO NaN / INF OUT for finite inputs, except where plain float + − × overflows (|x| beyond ~1e19 squared):
//     a / b    |b| < 1e-9 → 0
//     a % b, mod(a, b)   floored (the sign of b); b = 0 → a; a quotient past float resolution: some value in
//              [min(b, 0), max(b, 0)]
//     a ^ b, pow(a, b)   b a whole-number CONSTANT (A^2, A^-1, A^(1+1)): the true power (A^2 ≥ 0; repeated multiplies
//              up to the 8th; a negative one is 1 / A^n by the / rule); otherwise sign(a)·|a|^b capped at ±FLT_MAX
//              (0^anything → 0) — Q?-MX.6-a
//     log(x)   x ≤ 0 → 0;  sqrt(x)  x < 0 → 0
//     exp(x)   x capped at 88 (e^88 ≈ 1.65e38);  db(x) = 10^(x/20), x capped at 770
//     ln = log; log2(x), log10(x): log(x) scaled (x ≤ 0 → 0); exp2(x) = exp(x·ln 2), the product capped at 88
//     sinh(x), cosh(x)   (t ∓ 1/t) / 2, t = e^x, x clipped to ±87 (finite; one exp)
//     asin(x), acos(x)   x clipped to ±1, by the atan2 atom against sqrt((1 − x)(1 + x)); atan(x) = atan2(x, 1)
//     trunc(x) = sign(x)·floor(|x|); cbrt(x) = sign(x)·|x|^(1/3)
//     todb(x)  20·log10(max(|x|, 1e-10)): −200 dB at 0
//     clip(a, b) = clip(a, −|b|, |b|); clip(x, lo, hi) = min(max(x, lo), hi)
//     wrap(a, b) into [−|b|, |b|), fold(a, b) into [−|b|, |b|]: b = 0 → 0
//     softclip(x)  c + d / (1 + |d|), c = clip(x, −1, 1), d = x − c (modules.h "soft clip")
//     ceil(x) = −floor(−x); round(x) = floor(x + ½); avg = (a + b) / 2; absdiff = |a − b|; hypot = sqrt(a² + b²);
//     cos(x) = sin(x + π/2); atan2(y, x) the atan2 atom (never NaN); if(c, x, y) = c > 0 ? x : y
//     and / or / nand / nor / xor / xnor / not of truths; and = min(a, b) > 0, or = max(a, b) > 0 on the reals.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pq::doc {

inline constexpr uint32_t kMathLetters = 26;
inline constexpr double kMathDivEpsilon = 1e-9, kMathDefaultTolerance = 1e-3;
inline constexpr double kMathExpCap = 88.0, kMathDbCap = 770.0, kMathToDbFloor = 1e-10, kMathSinhCap = 87.0;
inline constexpr int kMathMaxMulPower = 8;  // x^n by multiplies up to here
// MX.10 / MX.15: z^-n, X[-n]: n ≤ this, in samples at the module's rate (one delay module of n samples: its ring is n floats
// per lane, allocated when the project is linked)
inline constexpr uint32_t kMathMaxDelay = 65536;

struct MathExprError {
  std::string message;
  size_t offset = 0;  // byte offset into the text
};

enum class MathOp : uint8_t {
  Number, Variable, Constant,
  Neg, Not,
  Add, Sub, Mul, Div, Mod, Pow,
  Lt, Gt, Le, Ge, Eq, Ne,
  And, Or, Xor,
  Call,
  Delay,   // MX.10: args[0] `number` samples ago (a whole number ≥ 1)
  Output,  // MX.10: y, the module's own Out (only under a Delay)
};

struct MathNode {
  MathOp op = MathOp::Number;
  double number = 0.0;      // Number; Constant: its value; Delay: how many samples back
  uint8_t letter = 0;       // Variable: 0 … 25 (never 4: E is no input)
  bool lower = false;       // BR21.C: Variable: typed lower case (the text prints it so; the same input either way)
  std::string_view fn;      // Call: the function's name; Constant: its name "pi", "tau", "e", "phi" (static strings)
  std::vector<int32_t> args;  // operand node indices
};

struct MathExpr {
  std::vector<MathNode> nodes;
  int32_t root = -1;
  uint32_t variables = 0;  // bit i: letter 'A' + i is used
  bool tolerance = false;  // == or != appears (the Tolerance block is read)
  bool gate = false;       // the outermost operation is a comparison or logic: the output is a gate
  bool delays = false;     // MX.10: a delay (X[-n], z^-n) appears: the equation has state
  bool feedback = false;   // MX.10: y appears
  // MX.16: what `sr` reads in the reference (mathExprReference, MathExprSimulator, the plot): the rate the module runs
  // at. Not part of the equation (the text has no number for it; copies keep it).
  double rate = 48000.0;
  bool uses(uint32_t letter) const noexcept { return (variables >> letter & 1u) != 0; }
};

std::optional<MathExpr> parseMathExpr(std::string_view text, MathExprError* error = nullptr);
std::string mathExprText(const MathExpr& e);
// How many nodes mathExprText(e) writes: a node several operands share is written at each of them, so a small expression
// can have a text no memory holds (mathScriptFlatten, a circuit read back). Counted without writing it; saturates. Circuits
// are read back (modules.h mathCircuitEquation) up to kMathMaxPrinted per line.
size_t mathExprPrintedNodes(const MathExpr& e);
inline constexpr size_t kMathMaxPrinted = 4096;
// `values[i]` the value of letter 'A' + i. For an equation with delays: its value at the FIRST sample (every delay and y
// read 0); MathExprSimulator runs it over time.
double mathExprReference(const MathExpr& e, const std::array<double, kMathLetters>& values, double tolerance);
// MX.10: whether every path from y to the result passes a delay (true when there is no y). The parser refuses an
// equation where it does not; a printed circuit (modules.h mathCircuitEquation) with such a loop is not printable.
bool mathExprFeedbackDelayed(const MathExpr& e);
// MX.10: the reference of an equation WITH state, one sample per step(): every delay holds its operand's last n values,
// y the last results; all 0 after construction and reset() (the engine's delays start at 0 and reset with the other
// stateful atoms). Same rules as mathExprReference otherwise (double). For an equation without delays step() is
// mathExprReference. Copyable (a copy carries the state). A delay of n holds n doubles (MX.15: up to 65536).
class MathExprSimulator {
public:
  explicit MathExprSimulator(MathExpr e);
  double step(const std::array<double, kMathLetters>& values, double tolerance);
  void reset();
  // MX.16: step() in two halves (a program's lines read each other: MathScriptSimulator) — eval() gives this sample's
  // result from the delays' rings (a letter read only under a delay may hold anything); commit() then moves the rings
  // on with every delay's operand of this sample (`values` complete; y = the result eval() gave).
  double eval(const std::array<double, kMathLetters>& values, double tolerance);
  void commit(const std::array<double, kMathLetters>& values, double tolerance);
  void setRate(double rate) noexcept { e_.rate = rate; }

private:
  // Every node the result reads, once each, into v_ (y reads as `y`).
  void run(const std::array<double, kMathLetters>& values, double tolerance, double y);
  MathExpr e_;
  std::vector<char> constant_;
  std::vector<int32_t> order_;                 // the nodes the result reads, operands before their users
  std::vector<double> v_;                      // by node: its value this sample
  std::vector<int32_t> delayNodes_;            // the Delay nodes the result reads
  std::vector<std::vector<double>> history_;   // by node: a ring of its operand's last n values
  std::vector<uint32_t> at_;                   // by node: the ring's oldest slot
  std::vector<double> now_;                    // by node: this sample's delayed value
  std::vector<double> in_;                     // by delay node: its operand this sample (step's scratch)
  double out_ = 0.0;                           // eval()'s result (commit()'s y)
};

// MX.15 (math_plot.h "transfer"): node `i`'s value from its operands' values `nodes` (by node index), under the
// reference rules; `constant` = mathExprConstantNodes(e) (a power's exponent: a constant whole number is the true
// power). A Delay or Output node is not an operation: its value is the caller's (nodes[i] is returned).
double mathExprNodeValue(const MathExpr& e, int32_t i, std::span<const double> nodes, std::span<const char> constant,
                         const std::array<double, kMathLetters>& values, double tolerance);
// Whether each node reads no input (no letter, no delay, no y, no Tolerance below it).
std::vector<char> mathExprConstantNodes(const MathExpr& e);

// The function names the grammar knows (the face's hints; the tests cover each).
struct MathFunction {
  std::string_view name;
  uint8_t minArgs = 1, maxArgs = 1;  // maxArgs 255: any number from minArgs
};
std::vector<MathFunction> mathFunctions();

// Ready-made equations (the face's radial menu writes one; in menu order, grouped by category): the two-input
// operations the module had before equations, each still one pick away; "Functions" (MX.7: the one-argument functions
// on A, and if); "Patching" (MX.7: the duck A * (1 - B), the crossfade lerp(A, B, C), ring mod A * B — the one
// equation that is listed twice, also as Arithmetic ×).
struct MathTemplate {
  std::string_view category;  // "Compare" … "Geometry", "Functions", "Trig", "Exp & Log" (MX.8), "Patching"
  std::string_view label;     // the leaf's short symbol: ">", "mod", "fold"
  std::string_view equation;  // canonical text
  std::string_view words;     // search words
};
std::span<const MathTemplate> mathTemplates() noexcept;

// ---- The compiled equation -------------------------------------------------------------------------------------------
struct MathAtom {
  // Output (MX.10): the program's own result — y; only an Atom's operand under a z1.
  enum class Kind : uint8_t { Constant, Variable, Tolerance, Atom, SoftClip, Output };
  Kind kind = Kind::Constant;
  std::string_view atom;                   // Atom: the pq/graph atom's name ("mul", "muladd", "mux", "gt", "z1" …)
  std::array<std::string_view, 3> ports{};  // Atom: its input ports, in the order of `in`
  std::array<int32_t, 3> in{-1, -1, -1};   // Atom / SoftClip: operand indices (earlier in MathProgram::nodes)
  double value = 0.0;                      // Constant
  uint8_t letter = 0;                      // Variable
  bool gate = false;                       // Atom: its output is a bool (a comparison)
};
struct MathProgram {
  std::vector<MathAtom> nodes;  // only what the output reads, operands before their users; the last is the output
  // The atom blocks it places (a SoftClip is modules.cpp softClip: 6).
  size_t atomCount() const noexcept;
  size_t count(std::string_view atom) const noexcept;
};
MathProgram mathExprCompile(const MathExpr& e);

// ---- MX.9: one module per operation (docs/plans/MX.md "MX.9"; modules.h "the Math module") ---------------------------
// An equation with more than one operation is a circuit of single-operation Math modules. mathExprModules splits the
// AST: one module per operator / function call that reads a letter (or the Tolerance: == and !=), equal ones shared
// (`(A + B) * (A + B)` is one `A + B` module feeding both inputs of an `A * A`). A module's own equation names its
// operands: BR22.C: an input of the equation by its own letter, as typed (x stays x), another module's result by the first
// letter of a, b, c, d, f … the equation does not use (capitals in an equation typed in capitals) —
// x * (b - 1) is `b - 1` and `x * a`, sin(2 * x) is `2 * x` and `sin(a)` —; the same operand twice is one letter; constant
// operands are kept as written (`1 - A`, `2 * pi * A`, `clip(A, -1, 1)`, `A ^ 2`): substituting the modules' equations into each
// other gives the equation back (mathExprText of it), which is how a circuit prints (modules.h mathCircuitEquation).
// A min / max of more than 25 different operands is nested (min(min(25 of them), the rest)).
// MX.15: a delay X[-n] is ONE DELAY MODULE, the one-operation equation `X[-n]` (its operand's letter) (a z1 atom for n = 1, else a `delay_whole`
// of n samples: modules.cpp mathLeafBlocks), shared like any module (A[-1] + A[-2] is two modules, both reading A — the
// MX.10 chains of A[-1] modules are gone); y is an operand that reads the LAST module (the equation's result: `output`),
// so A * B + y[-1] * (1 - B) has a delay module whose A reads the sum's module.
struct MathOperand {
  bool module = false;  // true: the output of MathModules::nodes[index]; false: letter 'A' + index of the equation
  uint32_t index = 0;
  bool output = false;  // MX.10: y — the output of the last module (module and index unread)
  friend bool operator==(const MathOperand&, const MathOperand&) noexcept = default;
};
struct MathModule {
  MathExpr equation;                // one operation
  std::vector<MathOperand> inputs;  // what its letters read, in operand order
  std::vector<uint32_t> letters;    // BR22.C: the letter of each (`inputs`' order)
};
struct MathModules {
  // Operands before their users; the last gives the equation's value. Empty: the equation is a constant or one letter.
  // One node: a single operation.
  std::vector<MathModule> nodes;
  // A LEAF: at most one operation — its module holds the atoms, nothing is split. (An equation with y is never placed
  // as a leaf: modules.cpp mathEquationBlocks; `y[-1]` alone is one delay module reading itself.)
  bool leaf() const noexcept { return nodes.size() <= 1; }
};
MathModules mathExprModules(const MathExpr& e);

// ---- MX.18: a SINGLE OPERATION (docs/plans/MX.md "MX.18"; modules.h "the Math module": its compact round face) ----------
// An equation that is ONE operation node whose operands are inputs or literals: one binary operator on two inputs or
// on an input and a constant (`A * B`, `A * 0.5`, `1 - A`, `A ^ 2`, `A < B`), one unary operator or function of inputs
// and constants (`-A`, `sin(A)`, `min(A, B, C)`, `clip(A, -1, 1)`), or one delay of an input (`A[-n]`). A constant
// operand is any subtree that reads no input (`2 * pi` of `2 * pi * A`). Not one: a letter or a number alone, anything
// with an operation under an operation that reads an input (`sin(2 * A)`, `2 * A * pi` = (2 * A) * pi), anything with y.
// `glyph` names the operation — "+", "-", "*", "/", "mod", "^", "<", ">", "<=", ">=", "==", "!=", "and", "or", "xor",
// "neg", "not", "z" (a delay), or the function's name —; `before` / `after` are its constant operands as written, those
// in front of the first input and those behind it (several: joined with ", "); a delay's `after` is "-n". `inputs`: how
// many different letters it reads (≥ 1).
struct MathSingleOp {
  std::string glyph, before, after;
  uint32_t inputs = 0;
  friend bool operator==(const MathSingleOp&, const MathSingleOp&) = default;
};
std::optional<MathSingleOp> mathSingleOp(const MathExpr& e);
// The k-th letter a module names its operands by (0 → A … 3 → D, 4 → F …: E is the constant); k < 25.
constexpr uint32_t mathOperandLetter(uint32_t k) noexcept { return k < 4 ? k : k + 1; }

// Putting an equation together from parts (the circuit's printer): a number (a negative one as -x: a Number node is
// never negative), a letter, a sum, and a copy of `src`'s tree with each letter l replaced by node letters[l] of `dst`
// (an index it already holds; unread where src does not use the letter; a delay of a delay is one delay of the sum), y.
// Each returns the new node's index.
// mathExprSetRoot ends it (the root, and the letters / Tolerance / gate the tree under it reads).
int32_t mathExprAddNumber(MathExpr& dst, double v);
int32_t mathExprAddVariable(MathExpr& dst, uint32_t letter);
int32_t mathExprAddSum(MathExpr& dst, int32_t a, int32_t b);
int32_t mathExprAddCopy(MathExpr& dst, const MathExpr& src, const std::array<int32_t, kMathLetters>& letters);
int32_t mathExprAddOutput(MathExpr& dst);
// BR17.F: node `x` `samples` ago (a delay of a delay: one delay of the sum).
int32_t mathExprAddDelay(MathExpr& dst, int32_t x, uint32_t samples);
void mathExprSetRoot(MathExpr& e, int32_t root);

// ---- MX.16 / MX.23: programs (docs/plans/MX.md "MX.16", "MX.23") ---------------------------------------------------------
// A Math module's text is a small DSP language: one or more lines, each `name = expression` or a bare expression. A
// one-line text is the one-line program: the same parser, the same lowering (a MathScript of one line is exactly its
// MathExpr; `y = A + B` alone and `A + B` are the same program).
//   `=`       MX.23: `name =` at the head of ANY line (the last included) assigns that line's value to `name`. A single
//             `=` anywhere else is the error "use == to compare" (comparison is `==`).
//   y         the module's Out. `y = expression` (lower case, at most once: a second is an error naming the first's
//             line) makes that line the OUTPUT LINE, wherever it stands; lines after it may read y like any name
//             above them. When no line assigns y, the output line is the LAST line — a bare expression or the last
//             assignment (so `A + B` alone is `y = A + B`). Every line but the output line is an assignment, and a bare
//             line is only allowed last, when no line assigns y.
//   names     a letter or _ followed by letters, digits or `_`, case-sensitive (BR21.C: `f` and `F` are two names, a
//             single letter is a name like any other once a line assigns it). Not a function, sr / nyquist, and / or /
//             xor / not, or z (y only as the output). A
//             name is assigned once and must be read by another line (or itself), unless its line is the output line.
//             Names stay INTERNAL: they lower to the line's child module, never to a jack.
//   reading   a name read in an expression is that line's value. An assigned name may be read as it is only BELOW its
//             line; delayed (`name[-n]`, or anywhere under a delay) it may be read from any line — its own (feedback
//             on that line) or one above its definition (a loop across lines: every loop holds a delay). y follows the
//             same rule (it names the output line). A single letter that no line assigns is an INPUT of the module (a
//             jack and a typed value; either case reads it), as in a one-line equation; any other name nobody assigns —
//             e, pi, b1 — is the error "'pi' is not defined".
//   lowering  modules.h "the Math module", MX.16: every line is one CHILD Math module named by its variable ("out" for
//             the output line when it is bare or y), holding that line's expression (MathScriptLine::expr: an ordinary
//             MathExpr whose letters are that child's inputs — `reads` says which of them are other lines; its own name
//             delayed is the child's `y`); the group's Out is the output line's child.
//   text      mathScriptText: the lines as typed, canonical (each expression mathExprText with the names put back),
//             joined by '\n'; a bare line bare, `y = …` kept above other lines (as the last line it
//             prints bare: the same program); parseMathScript(mathScriptText(s)) is s again.
struct MathScriptLine {
  std::string name;  // its variable ("" a bare last line; "y" the line that assigns the output)
  MathExpr expr;     // its expression as the equation of its child module
  // Per letter of `expr`: −1 an input of the program (that same letter), else the index of the line it reads.
  std::array<int32_t, kMathLetters> reads;
  MathScriptLine() { reads.fill(-1); }
};
struct MathScript {
  std::vector<MathScriptLine> lines;  // one or more, in the order typed
  size_t out = 0;                     // MX.23: the output line (the one assigning y, else the last)
  uint32_t variables = 0;             // the program's inputs (bit i: letter 'A' + i)
  bool tolerance = false, gate = false, delays = false, feedback = false;  // as MathExpr's, over all lines (gate: Out's)
  bool uses(uint32_t letter) const noexcept { return (variables >> letter & 1u) != 0; }
  bool single() const noexcept { return lines.size() == 1; }  // a one-line equation: lines[0].expr is all of it
  const MathExpr& output() const noexcept { return lines[out].expr; }
};
// `error->offset`: a byte offset into the whole text.
std::optional<MathScript> parseMathScript(std::string_view text, MathExprError* error = nullptr);
std::string mathScriptText(const MathScript& s);
// The output line of a text (MX.23: the line starting `y =`, else the last), and how many lines it has.
std::string_view mathScriptOutputLine(std::string_view text) noexcept;
size_t mathScriptLineCount(std::string_view text) noexcept;
// The program as ONE expression (every name replaced by its line; a line read more than once is one shared node: linear in
// the program, its text need not be: mathExprPrintedNodes), or nullopt when it has none: a line but the output
// line feeds back on itself, or a line is read above its definition. (The plot, and a program printed inside another.)
std::optional<MathExpr> mathScriptFlatten(const MathScript& s);
// One line's expression with its letters printed as the names they read (`names[l]` empty: the letter) and its `y` as
// `output` (empty: y) — the circuit's printer builds lines from parts (modules.cpp).
std::string mathExprTextNamed(const MathExpr& e, const std::array<std::string, kMathLetters>& names, std::string_view output);
// BR21.C: the inputs a text typed lower case (bit l: letter 'A' + l read as a lower-case letter somewhere; a program's
// inputs only, not its names), and that case put on a printed one (every input Variable of letter l, l in `mask`) — a
// circuit printed back keeps the case its text was typed in (modules.cpp mathCircuitEquation).
uint32_t mathScriptLowerInputs(const MathScript& s) noexcept;
void mathScriptSetLowerInputs(MathScript& s, uint32_t mask) noexcept;
void mathExprSetLowerLetters(MathExpr& e, uint32_t mask) noexcept;
// The reference of a program, one sample per step (MathExprSimulator per line: the same rules; a line read above its
// definition is read from its last samples).
class MathScriptSimulator {
public:
  explicit MathScriptSimulator(const MathScript& s);
  double step(const std::array<double, kMathLetters>& values, double tolerance);
  void reset();
  void setRate(double rate) noexcept;
  double line(size_t i) const noexcept { return now_[i]; }  // line i's value at the last step

private:
  std::vector<MathExprSimulator> sims_;
  std::vector<std::array<int32_t, kMathLetters>> reads_;
  std::vector<double> now_;
  size_t out_ = 0;
};

}  // namespace pq::doc
