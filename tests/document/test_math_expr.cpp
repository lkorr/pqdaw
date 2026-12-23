// MX.6 (docs/plans/MX.md "Grammar", "MX.6"; pq/document/math_expr.h):
//   parser     precedence and associativity, implicit multiply, every spelling of an operator, the canonical text and
//              its round trip, every error with its offset
//   reference  the documented edge rules (÷ 0, mod 0, pow, log, sqrt, wrap / fold / clip by 0 …)
//   compiler   the program of atoms against the reference over a value sweep for every function, every template and a
//              set of mixed equations (a small interpreter of the atoms' raw semantics, in double); atom counts (rule 1)
//   delays     MX.10: X[-n], z^-n, y — canonical forms and every error; MathExprSimulator against hand-written
//              difference equations and the compiled z1 chains
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <vector>

#include "pq/document/math_expr.h"

using namespace pq::doc;

namespace {

MathExpr parsed(std::string_view text) {
  MathExprError err;
  const std::optional<MathExpr> e = parseMathExpr(text, &err);
  REQUIRE_MESSAGE(e.has_value(), std::string(text) << ": " << err.message << " at " << err.offset);
  return *e;
}
std::string canon(std::string_view text) { return mathExprText(parsed(text)); }
MathExprError errorOf(std::string_view text) {
  MathExprError err;
  CHECK_FALSE(parseMathExpr(text, &err).has_value());
  return err;
}
std::array<double, kMathLetters> vals(double a = 0.0, double b = 0.0, double c = 0.0, double d = 0.0) {
  std::array<double, kMathLetters> v{};
  v[0] = a, v[1] = b, v[2] = c, v[3] = d;
  return v;
}
double ref(std::string_view text, double a = 0.0, double b = 0.0, double c = 0.0, double tol = kMathDefaultTolerance) {
  return mathExprReference(parsed(text), vals(a, b, c), tol);
}

// The program run on doubles with the atoms' RAW semantics (pq/dsp/atoms.h): what the blocks compute, to float rounding.
double run(const MathProgram& p, const std::array<double, kMathLetters>& v, double tol) {
  std::vector<double> x(p.nodes.size(), 0.0);
  for (size_t i = 0; i < p.nodes.size(); ++i) {
    const MathAtom& a = p.nodes[i];
    auto in = [&](size_t k) { return x[static_cast<size_t>(a.in[k])]; };
    auto gate = [](bool b) { return b ? 1.0 : 0.0; };
    switch (a.kind) {
      case MathAtom::Kind::Constant: x[i] = a.value; continue;
      case MathAtom::Kind::Variable: x[i] = v[a.letter]; continue;
      case MathAtom::Kind::Tolerance: x[i] = tol; continue;
      case MathAtom::Kind::Output: FAIL("y in a stateless program"); continue;
      case MathAtom::Kind::SoftClip: {
        const double c = std::clamp(in(0), -1.0, 1.0), d = in(0) - c;
        x[i] = c + d / (1.0 + std::fabs(d));
        continue;
      }
      case MathAtom::Kind::Atom: break;
    }
    for (size_t k = 0; k < 3; ++k) CHECK((a.in[k] >= 0) == !a.ports[k].empty());
    const std::string_view n = a.atom;
    if (n == "add") x[i] = in(0) + in(1);
    else if (n == "sub") x[i] = in(0) - in(1);
    else if (n == "mul") x[i] = in(0) * in(1);
    else if (n == "div") x[i] = in(0) / in(1);
    else if (n == "mod") {
      const double r = in(0) - in(1) * std::floor(in(0) / in(1));
      x[i] = static_cast<float>(r) == static_cast<float>(in(1)) ? 0.0 : r;
    } else if (n == "min") x[i] = std::min(in(0), in(1));
    else if (n == "max") x[i] = std::max(in(0), in(1));
    else if (n == "pow") x[i] = std::pow(in(0), in(1));
    else if (n == "lt") x[i] = gate(in(0) < in(1));
    else if (n == "le") x[i] = gate(in(0) <= in(1));
    else if (n == "gt") x[i] = gate(in(0) > in(1));
    else if (n == "ge") x[i] = gate(in(0) >= in(1));
    else if (n == "eq") x[i] = gate(in(0) == in(1));
    else if (n == "ne") x[i] = gate(in(0) != in(1));
    else if (n == "neg") x[i] = -in(0);
    else if (n == "abs") x[i] = std::fabs(in(0));
    else if (n == "sign") x[i] = in(0) > 0.0 ? 1.0 : in(0) < 0.0 ? -1.0 : 0.0;
    else if (n == "floor") x[i] = std::floor(in(0));
    else if (n == "frac") x[i] = std::isfinite(in(0)) ? in(0) - std::floor(in(0)) : 0.0;  // (the kernel clamps: no NaN)
    else if (n == "tan") x[i] = std::tan(in(0));
    else if (n == "tanh") x[i] = std::tanh(in(0));
    else if (n == "exp") x[i] = std::exp(in(0));
    else if (n == "log") x[i] = std::log(in(0));
    else if (n == "sqrt") x[i] = std::sqrt(in(0));
    else if (n == "sin") x[i] = std::sin(in(0));
    else if (n == "clip") x[i] = std::min(std::max(in(0), in(1)), in(2));
    else if (n == "muladd") x[i] = in(0) * in(1) + in(2);
    else if (n == "lerp") x[i] = in(0) + (in(1) - in(0)) * in(2);
    else if (n == "atan2") x[i] = std::atan2(in(0), in(1));
    else if (n == "mux") x[i] = in(0) >= 1.0 ? in(2) : in(1);
    else if (n == "db_to_gain") x[i] = std::pow(10.0, in(0) / 20.0);
    else if (n == "gain_to_db") x[i] = 20.0 * std::log10(in(0));
    else FAIL("unknown atom " << std::string(n));
    CHECK(a.gate == (n == "lt" || n == "le" || n == "gt" || n == "ge" || n == "eq" || n == "ne"));
  }
  return x.empty() ? 0.0 : x.back();
}

const std::vector<double> kSweep = {0.0, 1e-12, -1e-12, 1e-9, 0.25, -0.25, 0.5, -0.5, 1.0, -1.0, 1.5, -1.5, 2.0, -2.0, 2.5, -3.0, 7.0, -7.5, 100.0, -1000.0};

// The compiled program of `text` against the reference over every (A, B) of the sweep, C and D fixed.
void checkCompiled(std::string_view text, double c = 0.75, double d = -1.25) {
  CAPTURE(text);
  const MathExpr e = parsed(text);
  const MathProgram p = mathExprCompile(e);
  REQUIRE_FALSE(p.nodes.empty());
  for (size_t i = 0; i < p.nodes.size(); ++i)  // operands come first
    for (const int32_t x : p.nodes[i].in) CHECK(x < static_cast<int32_t>(i));
  size_t bad = 0;
  std::string first;
  for (const double a : kSweep)
    for (const double b : kSweep) {
      const double want = mathExprReference(e, vals(a, b, c, d), kMathDefaultTolerance);
      const double got = run(p, vals(a, b, c, d), kMathDefaultTolerance);
      const bool ok = std::isfinite(got) && std::fabs(got - want) <= 1e-9 * std::max({1.0, std::fabs(want)});
      if (!ok && bad++ == 0) first = "A " + std::to_string(a) + " B " + std::to_string(b) + " got " + std::to_string(got) + " want " + std::to_string(want);
    }
  CHECK_MESSAGE(bad == 0, bad << " points off; first: " << first);
}

size_t atoms(std::string_view text) { return mathExprCompile(parsed(text)).atomCount(); }

}  // namespace

TEST_CASE("MX.6 parser: precedence, associativity and the canonical text") {
  CHECK(canon("a*b") == "a * b");
  CHECK(canon("A*(1-B)") == "A * (1 - B)");
  CHECK(canon("a+b*c") == "a + b * c");
  CHECK(canon("(a+b)*c") == "(a + b) * c");
  CHECK(canon("a-b-c") == "a - b - c");
  CHECK(canon("a-(b-c)") == "a - (b - c)");
  CHECK(canon("a/b/c") == "a / b / c");
  CHECK(canon("a^b^c") == "a ^ b ^ c");  // right associative
  CHECK(canon("(a^b)^c") == "(a ^ b) ^ c");
  CHECK(canon("-a^2") == "-a ^ 2");  // −(A²)
  CHECK(canon("(-a)^2") == "(-a) ^ 2");
  CHECK(canon("2^-a") == "2 ^ -a");
  CHECK(canon("a<b and c>d or f") == "a < b and c > d or f");
  CHECK(canon("a or b and c") == "a or b and c");
  CHECK(canon("(a or b) and c") == "(a or b) and c");
  CHECK(canon("a xor b or c") == "a xor b or c");
  CHECK(canon("not a > b") == "not a > b");  // (not A) > B
  CHECK(canon("not (a > b)") == "not (a > b)");
  CHECK(canon("!a") == "not a");
  CHECK(canon("a+b<c*d") == "a + b < c * d");
  CHECK(canon("a % b") == "a % b");
  CHECK(canon("+a") == "a");
  CHECK(canon("--a") == "--a");
  CHECK(canon("  fold( a ,b )") == "fold(a, b)");
  CHECK(canon("MIN(a,b,c)") == "min(a, b, c)");
  CHECK(canon("if(a>b, c, 0)") == "if(a > b, c, 0)");
  CHECK(canon("1e-3 + .5 + 2.50 + 1E2") == "0.001 + 0.5 + 2.5 + 100");
  // BR21.C: letters print as typed, never capitalised; a mix keeps each as written.
  CHECK(canon("a*B + A*b") == "a * B + A * b");
  CHECK(parsed("a*B + A*b").variables == 0b11u);  // (either case reads the same input)
  // Every spelling of an operator.
  CHECK(errorOf("a=b").message == "use == to compare");  // MX.23: = assigns, only at a line's head
  CHECK(canon("a==b") == "a == b");
  CHECK(canon("a!=b") == "a != b");
  CHECK(canon("a<>b") == "a != b");
  CHECK(canon("a \xE2\x89\xA0 b") == "a != b");
  CHECK(canon("a \xE2\x89\xA4 b") == "a <= b");
  CHECK(canon("a \xE2\x89\xA5 b") == "a >= b");
  CHECK(canon("a && b || c") == "a and b or c");
  CHECK(canon("a \xC3\x97 b \xC3\xB7 c \xE2\x88\x92 d") == "a * b / c - d");
  CHECK(errorOf("2\xCF\x80").message.find("unexpected") != std::string::npos);  // (BR21.C: no built-in pi)
  // Flags.
  CHECK(parsed("A*(1-B)").variables == 0b11u);
  CHECK(parsed("Z + c").variables == ((1u << 25) | (1u << 2)));  // (MX.10: lower-case z is the delay operator)
  CHECK(parsed("1+1").variables == 0u);
  CHECK(parsed("A == B").tolerance);
  CHECK(parsed("C * (A != B)").tolerance);
  CHECK_FALSE(parsed("A <= B").tolerance);
  for (const char* gate : {"A < B", "A == B", "A and B", "not A", "nand(A, B)", "xnor(A, B)", "A xor B", "(A > B)"}) CHECK(parsed(gate).gate);
  for (const char* real : {"A * (B > 0.5)", "if(A > B, 1, 0)", "A", "-(A > B)", "min(A, B)"}) CHECK_FALSE(parsed(real).gate);
  // The canonical text parses to itself.
  for (const char* s : {"A*(1-B)", "-a^2", "2^-a", "(a^b)^c", "a-(b-c)", "not (a > b) and c", "a/(b*c)", "a*(b/c)", "-(a+b)", "(a<b)<c", "a<(b<c)",
                        "clip(a, -1, 1) + lerp(a,b,.25)", "1e-9*a", "1e20 + a", "(a or b) xor c", "not not a", "-(-a)", "2(a+b)*(c+d)"}) {
    const std::string once = canon(s);
    CHECK(canon(once) == once);
  }
  for (const MathTemplate& t : mathTemplates()) CHECK(canon(t.equation) == t.equation);
}

TEST_CASE("MX.6 / BR21.C parser: implicit multiply only after a number (2x, 3(a + b), 2sin(x)); every other product "
          "writes its * — a name before a bracket, a bracket before a bracket or a name, two names are errors") {
  CHECK(canon("2A") == "2 * A");
  CHECK(canon("2(A+1)") == "2 * (A + 1)");
  CHECK(canon("3(a+b)") == "3 * (a + b)");
  CHECK(canon("2sin(A)") == "2 * sin(A)");
  CHECK(canon("1/2A") == "1 / 2 * A");  // the precedence of *
  CHECK(canon("2A^2") == "2 * A ^ 2");
  CHECK(canon("A^2B") == "A ^ 2 * B");
  CHECK(canon("-2A") == "-2 * A");
  CHECK(canon("2e3") == "2000");  // (digits after the e: an exponent)
  CHECK(canon("A*(1-B)") == "A * (1 - B)");
  CHECK(canon("(A+1)*(B+1)") == "(A + 1) * (B + 1)");
  // BR21.C: no implicit product but after a number.
  for (const auto& [text, at] : std::initializer_list<std::pair<const char*, size_t>>{
           {"A(1-B)", 1}, {"(A+1)(B+1)", 5}, {"(A+1)B", 5}, {"1 + a b", 6}, {"A 2", 2}, {"(A)2", 3}, {"A sin(B)", 2},
           {"sin(A) sin(B)", 7}, {"2 3", 2}}) {
    CAPTURE(text);
    const MathExprError e = errorOf(text);
    CHECK(e.offset == at);
    CHECK(e.message.find("operator is missing") != std::string::npos);
    CHECK(e.message.find("*") != std::string::npos);
  }
  // A run of letters is ONE name (`ab`, never a * b); not defined here (a one-line equation names no lines).
  MathExprError e = errorOf("AB");
  CHECK(e.offset == 0);
  CHECK(e.message == "'AB' is not defined");
  CHECK(errorOf("1 + ab * 2").message == "'ab' is not defined");
  CHECK(errorOf("1 + ab * 2").offset == 4);
  CHECK(errorOf("b1 + 2").message == "'b1' is not defined");
  // 2pi, 2e: a number before a name — and the name is undefined (no built-in constants).
  CHECK(errorOf("2pi").message == "'pi' is not defined");
  CHECK(errorOf("2pi").offset == 1);
  CHECK(errorOf("2e").message == "'e' is not defined");
}

TEST_CASE("MX.6 parser: every error has a message and the offset of what is wrong") {
  struct Bad {
    const char* text;
    size_t offset;
    const char* says;
  };
  const Bad bad[] = {
      {"", 0, "empty"},
      {"   ", 0, "empty"},
      {"A +", 3, "value expected"},
      {"* A", 0, "value expected"},
      {"(A + B", 6, "')' expected"},
      {"A + B)", 5, "unexpected"},
      {"A $ B", 2, "unexpected '$'"},
      {"foo(A)", 0, "'foo' is not defined"},
      {"Afoo(B)", 0, "'Afoo' is not defined"},
      {"sin A", 4, "'(' expected"},
      {"sin()", 0, "takes 1 value"},
      {"sin(A, B)", 0, "takes 1 value"},
      {"min(A)", 0, "2 or more"},
      {"clip(A)", 0, "2 or 3"},
      {"lerp(A, B)", 0, "takes 3 values"},
      {"if(A, B)", 0, "takes 3 values"},
      {"max(A,)", 6, "value expected"},
      {"A,B", 1, "unexpected"},
      {"A ^", 3, "value expected"},
      {"1..2", 2, "operator is missing"},
      {"A == ", 5, "value expected"},
      {"not", 3, "value expected"},
      {"A \xC2\xA7 B", 2, "unexpected"},
  };
  for (const Bad& b : bad) {
    CAPTURE(b.text);
    const MathExprError e = errorOf(b.text);
    CHECK(e.offset == b.offset);
    CHECK_MESSAGE(e.message.find(b.says) != std::string::npos, e.message);
  }
  // Every function: known, arity checked.
  std::set<std::string_view> names;
  for (const MathFunction& f : mathFunctions()) {
    CAPTURE(f.name);
    CHECK(names.insert(f.name).second);
    std::string call = std::string(f.name) + "(";
    for (uint8_t i = 0; i < f.minArgs; ++i) call += (i ? ", " : "") + std::string(1, static_cast<char>('A' + i));
    CHECK(canon(call + ")") == call + ")");
    CHECK_FALSE(parseMathExpr(std::string(f.name) + "()").has_value());
    if (f.maxArgs != 255) {
      std::string over = std::string(f.name) + "(";
      for (uint8_t i = 0; i <= f.maxArgs; ++i) over += (i ? ", " : "") + std::string("A");
      CHECK_FALSE(parseMathExpr(over + ")").has_value());
    }
  }
  CHECK(names.size() == 43);
}

TEST_CASE("BR21.C constants: none built in (pi, tau, e, phi are undefined names); E is no input; the names with digits") {
  const std::array<double, kMathLetters> v{};
  auto value = [&](std::string_view text) {
    const std::optional<MathExpr> e = parseMathExpr(text);
    REQUIRE_MESSAGE(e.has_value(), std::string(text));
    CHECK(e->variables == 0);
    return mathExprReference(*e, v, 0.0);
  };
  for (const char* name : {"pi", "tau", "e", "E", "phi", "PI", "Tau"}) {
    CAPTURE(name);
    const MathExprError err = errorOf(name);
    CHECK(err.message == "'" + std::string(name) + "' is not defined");
    CHECK(err.offset == 0);
  }
  for (const char* greek : {"\xCF\x80", "\xCF\x84", "\xCF\x86"}) CHECK(errorOf(greek).message.find("unexpected") != std::string::npos);
  CHECK(errorOf("A * e").offset == 4);
  CHECK(value("log2(8) + log10(1000) + exp2(3)") == doctest::Approx(14.0));
  CHECK(value("2e3") == 2000.0);  // (digits after the e: an exponent)
  CHECK(value("exp(1)") == doctest::Approx(std::numbers::e));  // (Euler's number: as a function of 1)
  CHECK(canon("log2(a) + log10(b) + exp2(c) + atan2(a, b)") == "log2(a) + log10(b) + exp2(c) + atan2(a, b)");
  CHECK_FALSE(parseMathExpr("log 2").has_value());  // (a space: not log2 — and log needs its bracket)
  // The letters: every one but E (MX.10: lower-case y and z are the output and the delay operator).
  for (char c = 'A'; c <= 'Z'; ++c) {
    const std::optional<MathExpr> x = parseMathExpr(std::string(1, c));
    CHECK(x.has_value() == (c != 'E'));
    if (c == 'E') continue;
    CHECK(x->uses(static_cast<uint32_t>(c - 'A')));
    CHECK(mathExprText(*x) == std::string(1, c));
    const char l = static_cast<char>(c - 'A' + 'a');
    if (l == 'y' || l == 'z') continue;
    const std::optional<MathExpr> lo = parseMathExpr(std::string(1, l));
    REQUIRE(lo.has_value());
    CHECK(lo->variables == x->variables);           // the same input …
    CHECK(mathExprText(*lo) == std::string(1, l));  // … printed as typed
  }
  CHECK_FALSE(parseMathExpr("y").has_value());
  CHECK_FALSE(parseMathExpr("z").has_value());
}

TEST_CASE("MX.8 functions: the values, the guards, the atom counts") {
  auto ref = [](std::string_view text, double a) {
    std::array<double, kMathLetters> v{};
    v[0] = a;
    return mathExprReference(*parseMathExpr(text), v, 0.0);
  };
  CHECK(ref("sinh(A)", 1.0) == doctest::Approx(std::sinh(1.0)));
  CHECK(ref("cosh(A)", -2.0) == doctest::Approx(std::cosh(2.0)));
  CHECK(std::isfinite(ref("sinh(A)", 1e6)));
  CHECK(std::isfinite(ref("cosh(A)", -1e6)));
  CHECK(ref("sinh(A)", 1e6) < 3.4e38);
  CHECK(ref("asin(A)", 0.5) == doctest::Approx(std::asin(0.5)));
  CHECK(ref("asin(A)", 3.0) == doctest::Approx(std::numbers::pi / 2.0));
  CHECK(ref("acos(A)", -3.0) == doctest::Approx(std::numbers::pi));
  CHECK(ref("atan(A)", 1.0) == doctest::Approx(std::numbers::pi / 4.0));
  CHECK(ref("ln(A)", -1.0) == 0.0);
  CHECK(ref("log2(A)", 0.0) == 0.0);
  CHECK(ref("log10(A)", 100.0) == doctest::Approx(2.0));
  CHECK(std::isfinite(ref("exp2(A)", 1e6)));
  CHECK(ref("trunc(A)", -2.5) == -2.0);
  CHECK(ref("trunc(A)", 2.5) == 2.0);
  CHECK(ref("cbrt(A)", -8.0) == doctest::Approx(-2.0));
  auto atoms = [](std::string_view text) { return mathExprCompile(*parseMathExpr(text)).atomCount(); };
  CHECK(atoms("sinh(A)") == 5);  // clip, exp, div, sub, mul
  CHECK(atoms("cosh(A)") == 5);
  CHECK(atoms("sinh(A) + cosh(A)") == 7);  // (the exp and its reciprocal shared: + sub, add, and one muladd for ·½ + ·½)
  CHECK(atoms("atan(A)") == 1);
  CHECK(atoms("asin(A)") == 6);  // clip, sub, add, mul, sqrt, atan2
  CHECK(atoms("log2(A * A + 1)") == 3);  // muladd, log, mul (no guard: the argument is ≥ 1)
  CHECK(atoms("ln(A)") == atoms("log(A)"));
  CHECK(atoms("sinh(2) + asin(0.5) + cbrt(27)") == 0);  // folded
}

TEST_CASE("MX.6 reference: the documented rules (no NaN / Inf out)") {
  CHECK(ref("A / B", 1.0, 1e-10) == 0.0);
  CHECK(ref("A / B", 1.0, 4.0) == 0.25);
  CHECK(ref("A % B", 2.5, 0.0) == 2.5);
  CHECK(ref("A % B", -0.5, 2.0) == 1.5);
  CHECK(ref("mod(A, B)", 0.5, -2.0) == -1.5);
  CHECK(ref("pow(A, B)", 0.0, -2.0) == 0.0);
  CHECK(ref("pow(A, B)", -8.0, 1.0 / 3.0) == doctest::Approx(-2.0));
  CHECK(ref("A ^ B", -2.0, 2.0) == doctest::Approx(-4.0));  // a variable exponent: sign(a)·|a|^b
  CHECK(ref("A ^ 2", -2.0) == 4.0);                         // a whole-number constant: the true power
  CHECK(ref("A ^ (1 + 1)", -2.0) == 4.0);
  CHECK(ref("pow(A, 3)", -2.0) == -8.0);
  CHECK(ref("A ^ 0", 0.0) == 1.0);
  CHECK(ref("A ^ -1", 4.0) == 0.25);
  CHECK(ref("A ^ -1", 0.0) == 0.0);
  CHECK(ref("A ^ -2", -2.0) == 0.25);
  CHECK(ref("A ^ 0.5", 4.0) == doctest::Approx(2.0));
  CHECK(ref("A ^ 0.5", -4.0) == doctest::Approx(-2.0));
  CHECK(ref("A ^ 10", -2.0) == doctest::Approx(1024.0));
  CHECK(ref("A ^ 11", -2.0) == doctest::Approx(-2048.0));
  CHECK(ref("-A ^ 2", 3.0) == -9.0);
  CHECK(ref("2 ^ 3 ^ 2") == 512.0);
  CHECK(ref("log(A)", 0.0) == 0.0);
  CHECK(ref("log(A)", -1.0) == 0.0);
  CHECK(ref("log(A)", std::exp(1.0)) == doctest::Approx(1.0));
  CHECK(ref("sqrt(A)", -4.0) == 0.0);
  CHECK(ref("sqrt(A)", 9.0) == 3.0);
  CHECK(std::isfinite(ref("exp(A)", 1e6)));
  CHECK(std::isfinite(ref("db(A)", 1e6)));
  CHECK(ref("db(A)", 20.0) == doctest::Approx(10.0));
  CHECK(ref("todb(A)", 0.0) == doctest::Approx(-200.0));
  CHECK(ref("todb(A)", -10.0) == doctest::Approx(20.0));
  CHECK(ref("wrap(A, B)", 1.5, 1.0) == doctest::Approx(-0.5));
  CHECK(ref("fold(A, B)", 1.5, 1.0) == doctest::Approx(0.5));
  CHECK(ref("fold(A, B)", -3.5, 1.0) == doctest::Approx(0.5));
  CHECK(ref("clip(A, B)", 3.0, -2.0) == 2.0);
  CHECK(ref("clip(A, B)", 3.0, 0.0) == 0.0);
  CHECK(ref("clip(A, -1, 0.5)", 3.0) == 0.5);
  CHECK(ref("wrap(A, B)", 3.0, 0.0) == 0.0);
  CHECK(ref("fold(A, B)", 3.0, 0.0) == 0.0);
  CHECK(ref("A == B", 1.0, 1.0005, 0.0, 1e-3) == 1.0);
  CHECK(ref("A != B", 1.0, 1.0005, 0.0, 1e-3) == 0.0);
  CHECK(ref("A == B", 1.0, 1.0005, 0.0, 0.0) == 0.0);
  CHECK(ref("not A", 0.0) == 1.0);
  CHECK(ref("A and B", 0.5, -0.5) == 0.0);
  CHECK(ref("A or B", 0.5, -0.5) == 1.0);
  CHECK(ref("A xor B", 0.5, 0.5) == 0.0);
  CHECK(ref("A * (B > 0.5)", 3.0, 0.75) == 3.0);
  CHECK(ref("A * (B > 0.5)", 3.0, 0.25) == 0.0);
  CHECK(ref("A * (1 - B)", 0.5, 0.25) == 0.375);
  CHECK(ref("if(A > B, C, 7)", 1.0, 0.0, 3.0) == 3.0);
  CHECK(ref("if(A > B, C, 7)", 0.0, 1.0, 3.0) == 7.0);
  CHECK(ref("ceil(A)", 1.25) == 2.0);
  CHECK(ref("ceil(A)", -1.25) == -1.0);
  CHECK(ref("round(A)", 1.5) == 2.0);
  CHECK(ref("round(A)", -1.5) == -1.0);
  CHECK(ref("frac(A)", -0.25) == 0.75);
  CHECK(ref("cos(A)", 0.0) == 1.0);
  CHECK(ref("softclip(A)", 0.5) == 0.5);
  CHECK(ref("softclip(A)", 2.0) == 1.5);
  CHECK(ref("lerp(A, B, C)", 2.0, 4.0, 0.25) == 2.5);
  CHECK(ref("avg(A, B)", 1.0, 2.0) == 1.5);
  CHECK(ref("hypot(A, B)", 3.0, 4.0) == 5.0);
  CHECK(ref("atan2(A, B)", 1.0, 0.0) == doctest::Approx(1.5707963267948966));
  CHECK(ref("2 * 3.141592653589793") == doctest::Approx(6.283185307179586));
}

TEST_CASE("MX.6 compiler: the atoms compute the reference — every function, every template, mixed equations") {
  for (const MathTemplate& t : mathTemplates()) checkCompiled(t.equation);
  for (const MathFunction& f : mathFunctions()) {
    std::string call = std::string(f.name) + "(";
    for (uint8_t i = 0; i < f.minArgs; ++i) call += (i ? ", " : "") + std::string(1, static_cast<char>('A' + i));
    checkCompiled(call + ")");
  }
  for (const char* s : {
           "A", "-A", "7", "A + 0", "A * 1", "A * 0", "A - A", "--A", "A * -1", "0 - A", "A / 2", "A / 0", "A / 1e-12", "2 / A", "A / (1 + abs(B))",
           "A * (1 - B)", "A * B + C", "C + A * B", "A * B - C", "A * B + C * D", "A - 2B", "2A + 1", "(A + 1) * 2", "2 * A * 3", "-A * -B", "A + -B", "-A + B", "A - -B",
           "A ^ 2", "A ^ 3", "A ^ 4", "A ^ 5", "A ^ 6", "A ^ 7", "A ^ 8", "A ^ 9", "A ^ 10", "A ^ 0", "A ^ 1", "A ^ -1", "A ^ -2", "A ^ -3", "A ^ 0.5", "A ^ B", "2 ^ A", "(A*A + 1) ^ B", "pow(A, 2)",
           "A % 2", "A % -2", "A % 0", "2 % A", "mod(A, B) + 1",
           "log(A * A + 1)", "log(abs(A))", "sqrt(A * A + B * B)", "sqrt(abs(A))", "sqrt(A - B)", "exp(A / 100)", "exp(A)", "db(A)", "todb(A - B)",
           "sinh(A)", "cosh(A)", "sinh(A) + cosh(A)", "sinh(A / 100) * B", "asin(A)", "acos(A)", "asin(A / 4)", "acos(A * B)", "atan(A)", "atan(A / B)",
           "ln(A)", "log2(A)", "log10(A)", "log2(abs(A) + 1)", "exp2(A)", "exp2(A * B)", "trunc(A)", "trunc(A / 3)", "cbrt(A)", "cbrt(A - B)",
           "2.718281828459045 ^ A", "A * 2.718281828459045", "6.283185307179586 * A", "sin(6.283185307179586 * A)", "1.618 * A + 2.718", "A ^ 2.718", "2 * 3.14 + 2.718 + 1.618 + 6.28",
           "sin(A) + cos(B)", "cos(A + 3.141592653589793 / 2)", "tan(A / 10)", "tanh(A) * tanh(B)", "sin(2 * 3.141592653589793 * A)",
           "A < B", "not (A < B)", "not (A <= B)", "not (A == B)", "not (A != B)", "not not A", "not A and not B", "A and B and C", "A or B or C", "(A > 0) and (B > 0)",
           "A > 0 or B < 0", "(A < B) xor (A > 0)", "A xor 1", "A xor 0", "A and 1", "A and 0", "A or 1", "A or 0", "nand(A, 1)", "nor(A, 0)", "xnor(A, 1)", "xnor(A, 0)",
           "A * (B > 0.5)", "(A > B) + (A < B)", "(A > B) * 2 - 1", "-(A > B)", "abs(A > B)", "(A == B) + 1", "A == 1", "A != B or C > 0",
           "if(A > B, A, B)", "if(A, B, C)", "if(1, A, B)", "if(0, A, B)", "if(A, B, B)", "if(not A, B, C)", "if(A == B, 1, -1)", "if(A and B, C, D)",
           "min(A, B, C)", "max(A, B, C, D)", "min(A, A)", "clip(A, -1, 1)", "clip(A, B, C)", "clip(A, 0)", "clip(A, 2)", "clip(A, B) * 2",
           "wrap(A, 1)", "wrap(A, 2.5)", "wrap(A, 0)", "fold(A, 1)", "fold(A, 0.5)", "fold(A, 0)", "wrap(A, -B)", "fold(2A, B)",
           "lerp(A, B, 0)", "lerp(A, B, 1)", "lerp(A, B, C)", "avg(A, 1)", "absdiff(A, 1)", "hypot(A, 1)", "atan2(A, 1)", "softclip(A * B)", "softclip(2)",
           "ceil(A / 2)", "round(A * B)", "floor(A) + frac(A)", "sign(A) * abs(A)", "abs(-A)", "abs(abs(A))", "abs(A * A)",
           "A * B + A * B", "(A + B) * (A + B)", "sin(A) * sin(A)", "A * (1 - B) + B * C",
           "Z + C", "(A > B) == (C > D)",
       })
    checkCompiled(s);
}

TEST_CASE("MX.6 compiler: atom counts — folded constants, shared subexpressions, muladd, guards only where needed") {
  // (rule 1: what the equation costs is what it has to)
  CHECK(atoms("A * B") == 1);
  CHECK(atoms("A * (1 - B)") == 2);
  CHECK(atoms("A / 2") == 1);  // a mul by 0.5
  CHECK(mathExprCompile(parsed("A / 2")).count("mul") == 1);
  CHECK(atoms("A") == 0);
  CHECK(atoms("7") == 0);
  CHECK(atoms("2 * 3 + 1") == 0);
  CHECK(atoms("A * 1") == 0);
  CHECK(atoms("A + 0") == 0);
  CHECK(atoms("--A") == 0);
  CHECK(atoms("A * (2 - 1)") == 0);
  CHECK(atoms("A * B + C") == 1);  // muladd
  CHECK(mathExprCompile(parsed("A * B + C")).count("muladd") == 1);
  CHECK(atoms("2A + 1") == 1);
  CHECK(atoms("(A + 1) * 2") == 1);
  CHECK(atoms("A - 2B") == 1);
  CHECK(atoms("A * B + A * B") == 2);  // one mul, shared, + one muladd … (the mul feeds the muladd's c)
  CHECK(atoms("(A + B) * (A + B)") == 2);
  CHECK(atoms("sin(A) * sin(A)") == 2);
  CHECK(atoms("A ^ 2") == 1);
  CHECK(atoms("A ^ 3") == 2);
  CHECK(atoms("A ^ 4") == 2);
  CHECK(atoms("A ^ 8") == 3);
  CHECK(atoms("A ^ 1") == 0);
  CHECK(atoms("A / B") == 4);            // abs, lt, div, mux: the guard
  CHECK(atoms("A / (1 + abs(B))") == 3);  // the divisor is ≥ 1: no guard
  CHECK(atoms("A % 2") == 2);            // mod, clip
  CHECK(atoms("A % B") == 6);
  CHECK(atoms("sqrt(A)") == 2);          // max(0, A), sqrt
  CHECK(atoms("sqrt(abs(A))") == 2);     // abs, sqrt
  CHECK(atoms("hypot(A, B)") == 3);      // mul, muladd, sqrt
  CHECK(atoms("log(A * A + 1)") == 2);   // muladd, log
  CHECK(atoms("log(A)") == 3);           // le, log, mux
  CHECK(atoms("cos(A)") == 2);           // add, sin
  CHECK(atoms("A > B") == 1);
  CHECK(atoms("not (A > B)") == 1);      // le
  CHECK(atoms("A == B") == 3);           // sub, abs, le
  CHECK(atoms("A and B") == 2);          // min, gt
  CHECK(atoms("A and B and C") == 3);    // min, min, gt
  CHECK(atoms("nand(A, B)") == 2);
  CHECK(atoms("not A") == 1);
  CHECK(atoms("A xor B") == 3);
  CHECK(atoms("A * (B > 0.5)") == 2);
  CHECK(atoms("if(A > B, A, B)") == 2);  // gt, mux
  CHECK(atoms("avg(A, B)") == 1);
  CHECK(atoms("clip(A, B)") == 3);       // abs, neg, clip
  CHECK(atoms("clip(A, 1)") == 1);
  CHECK(atoms("wrap(A, 1)") == 3);       // muladd, frac, muladd
  CHECK(atoms("wrap(A, B)") == 7);
  CHECK(atoms("fold(A, B)") == 9);
  CHECK(atoms("softclip(A)") == 6);
  CHECK(atoms("atan2(A, B)") == 1);
  for (const MathTemplate& t : mathTemplates()) {
    CAPTURE(t.equation);
    CHECK(atoms(t.equation) <= 9);
  }
}

// ---- MX.10: delays (math_expr.h "DELAYS") ---------------------------------------------------------------------------

TEST_CASE("MX.10 parser: X[-n], z^-n as a factor, y; the index form is canonical; Y / Z stay letters") {
  struct Same {
    const char* text;
    const char* canonical;
  };
  const Same same[] = {
      {"A[-1]", "A[-1]"},
      {"a[-1]", "a[-1]"},  // (BR21.C: as typed)
      {"A[-1][-2]", "A[-3]"},
      {"(A[-1])[-1]", "A[-2]"},
      {"A*z^-1", "A[-1]"},
      {"C*A*z^-1", "(C * A)[-1]"},
      {"z^-1*C*A", "(C * A)[-1]"},
      {"C*z^-1*A", "(C * A)[-1]"},
      {"A*z^-1*z^-2", "A[-3]"},
      {"A + B*z^-1", "A + B[-1]"},
      {"A/B*z^-1", "(A / B)[-1]"},
      {"-A*z^-1", "(-A)[-1]"},
      {"2z^-1 A", "(2 * A)[-1]"},
      {"(A+B)[-2]", "(A + B)[-2]"},
      {"2A[-1]", "2 * A[-1]"},
      {"-A[-1]", "-A[-1]"},
      {"A[-1]^2", "A[-1] ^ 2"},
      {"y[-1]", "y[-1]"},
      {"(y[-1])[-1]", "y[-2]"},
      {"(y + A)[-1]", "(y + A)[-1]"},
      {"y*z^-1", "y[-1]"},
      {"A*B + y[-1]*(1-B)", "A * B + y[-1] * (1 - B)"},
      {"0.2A + 0.3A[-1] + 0.2A[-2] + 0.5y[-1] - 0.25y[-2]", "0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 0.5 * y[-1] - 0.25 * y[-2]"},
      {"A[-16]", "A[-16]"},
      {"A[-65536]", "A[-65536]"},             // (MX.15: the cap)
      {"A*z^-40000*z^-25536", "A[-65536]"},
      {"Y + Z", "Y + Z"},
      {"y[-1] + Y", "y[-1] + Y"},
  };
  for (const Same& s : same) {
    CAPTURE(s.text);
    CHECK(canon(s.text) == s.canonical);
    CHECK(canon(s.canonical) == s.canonical);  // (the canonical text parses as itself)
  }
  CHECK(parsed("A[-1]").delays);
  CHECK_FALSE(parsed("A[-1]").feedback);
  CHECK(parsed("A + y[-1]").feedback);
  CHECK(parsed("A + y[-1]").delays);
  CHECK_FALSE(parsed("A * B").delays);
  CHECK(parsed("Y + Z").variables == ((1u << 24) | (1u << 25)));
  CHECK(parsed("y[-1] + A").variables == 1u);
  CHECK(mathExprFeedbackDelayed(parsed("A + y[-1]")));
  CHECK(mathExprFeedbackDelayed(parsed("A")));
}

TEST_CASE("MX.10 parser: every delay error has a message and the offset of what is wrong") {
  struct Bad {
    const char* text;
    size_t offset;
    const char* says;
  };
  const Bad bad[] = {
      {"z", 0, "only z^-1"},
      {"A*z", 2, "only z^-1"},
      {"A*z^1", 2, "only z^-1"},
      {"A*z^0.5", 2, "only z^-1"},
      {"A*z^-0", 5, "only z^-1"},
      {"A*z^-1.5", 5, "only z^-1"},
      {"A*z^-B", 5, "only z^-1"},
      {"A*z^-65537", 5, "at most 65536 samples back (at the module's rate"},
      {"A*z^-40000*z^-25537", 2, "at most 65536"},
      {"z^-1", 0, "other factors"},
      {"A + z^-1", 4, "other factors"},
      {"A/z^-1", 2, "not after / or %"},
      {"A%z^-1", 2, "not after / or %"},
      {"A^z^-1", 2, "factor of a product"},
      {"-z^-1*A", 1, "factor of a product"},
      {"sin(z)", 4, "only z^-1"},
      {"y", 0, "y needs a delay (y[-1])"},
      {"A + y", 4, "y needs a delay"},
      {"A * y[-1] + y", 12, "y needs a delay"},
      {"(y + A)[-1] + 2y", 15, "y needs a delay"},
      {"A[1]", 2, "an index is [-1]"},
      {"A[-1", 4, "']' expected"},
      {"A[-B]", 3, "an index is"},
      {"A[-0]", 3, "an index is"},
      {"A[-65537]", 3, "at most 65536"},
      {"A[-60000][-5537]", 9, "at most 65536"},
      {"2[-1]", 1, "goes on a letter"},
      {"sr[-1]", 2, "goes on a letter"},
      {"sin(A)[-1]", 6, "goes on a letter"},
      {"A]", 1, "unexpected"},
      {"Ay", 0, "'Ay' is not defined"},
      {"A y", 2, "operator is missing"},
  };
  for (const Bad& b : bad) {
    CAPTURE(b.text);
    const MathExprError e = errorOf(b.text);
    CHECK(e.offset == b.offset);
    CHECK_MESSAGE(e.message.find(b.says) != std::string::npos, e.message);
  }
}

namespace {
// The compiled program with state (z1 atoms, MX.15 delay_whole atoms read time · sr samples back — sr 48 kHz here;
// Output = this sample's result, read only by a delay), one sample per call.
struct StatefulRun {
  static constexpr double kSr = 48000.0;
  const MathProgram& p;
  std::vector<double> z;                  // by node: a z1's stored input
  std::vector<std::vector<double>> past;  // by node: a delay_whole's inputs so far, newest last
  explicit StatefulRun(const MathProgram& prog) : p(prog), z(prog.nodes.size(), 0.0), past(prog.nodes.size()) {}
  double step(const std::array<double, kMathLetters>& v) {
    std::vector<double> x(p.nodes.size(), 0.0);
    for (size_t i = 0; i < p.nodes.size(); ++i) {
      const MathAtom& a = p.nodes[i];
      auto in = [&](size_t k) { return x[static_cast<size_t>(a.in[k])]; };
      switch (a.kind) {
        case MathAtom::Kind::Constant: x[i] = a.value; break;
        case MathAtom::Kind::Variable: x[i] = v[a.letter]; break;
        case MathAtom::Kind::Output: break;  // (read after the result: below)
        case MathAtom::Kind::Atom:
          if (a.atom == "z1") x[i] = z[i];
          else if (a.atom == "sr") x[i] = kSr;
          else if (a.atom == "div") x[i] = in(0) / in(1);
          else if (a.atom == "delay_whole") {
            const auto n = static_cast<size_t>(std::floor(in(1) * kSr + 0.5));
            x[i] = past[i].size() >= n ? past[i][past[i].size() - n] : 0.0;
          } else if (a.atom == "add") x[i] = in(0) + in(1);
          else if (a.atom == "sub") x[i] = in(0) - in(1);
          else if (a.atom == "mul") x[i] = in(0) * in(1);
          else if (a.atom == "muladd") x[i] = in(0) * in(1) + in(2);
          else if (a.atom == "neg") x[i] = -in(0);
          else FAIL("atom " << std::string(a.atom));
          break;
        default: FAIL("kind"); break;
      }
    }
    const double out = x.back();
    for (size_t i = 0; i < p.nodes.size(); ++i) {
      const MathAtom& a = p.nodes[i];
      if (a.kind != MathAtom::Kind::Atom || (a.atom != "z1" && a.atom != "delay_whole")) continue;
      const MathAtom& from = p.nodes[static_cast<size_t>(a.in[0])];
      const double kept = from.kind == MathAtom::Kind::Output ? out : x[static_cast<size_t>(a.in[0])];
      if (a.atom == "z1") z[i] = kept;
      else past[i].push_back(kept);
    }
    return out;
  }
};
}  // namespace

TEST_CASE("MX.10 reference with state: the simulator is the difference equation (a one-pole, a biquad, delays inside "
          "delays, MX.15 a comb of 100); the compiled program's delays agree; reset; the stateless reference reads every "
          "delay as 0") {
  // Inputs: an impulse, then a sine sweep.
  std::vector<double> a(400, 0.0), b(400, 0.0);
  a[0] = 1.0;
  for (size_t n = 200; n < 400; ++n) a[n] = std::sin(0.001 * static_cast<double>((n - 200) * (n - 200)));
  for (size_t n = 0; n < 400; ++n) b[n] = 0.05 + 0.9 * static_cast<double>(n % 37) / 37.0;
  // One-pole: y[n] = A·B + y[n−1]·(1 − B).
  {
    MathExprSimulator sim(parsed("A * B + y[-1] * (1 - B)"));
    const MathProgram prog = mathExprCompile(parsed("A * B + y[-1] * (1 - B)"));
    CHECK(prog.count("z1") == 1);
    StatefulRun run(prog);
    double y1 = 0.0;
    for (size_t n = 0; n < a.size(); ++n) {
      const double want = a[n] * b[n] + y1 * (1.0 - b[n]);
      CHECK(sim.step(vals(a[n], b[n]), kMathDefaultTolerance) == doctest::Approx(want).epsilon(1e-12));
      CHECK(run.step(vals(a[n], b[n])) == doctest::Approx(want).epsilon(1e-12));
      y1 = want;
    }
    sim.reset();
    CHECK(sim.step(vals(1.0, 0.5), kMathDefaultTolerance) == 0.5);  // (the state is 0 again)
  }
  // A biquad typed as a difference equation.
  {
    const char* text = "0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 0.5 * y[-1] - 0.25 * y[-2]";
    MathExprSimulator sim(parsed(text));
    const MathProgram prog = mathExprCompile(parsed(text));
    CHECK(prog.count("z1") == 2);           // (A[-1], y[-1] …)
    CHECK(prog.count("delay_whole") == 2);  // (… MX.15: A[-2], y[-2] one delay each)
    StatefulRun run(prog);
    double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
    for (size_t n = 0; n < a.size(); ++n) {
      const double want = 0.2 * a[n] + 0.3 * x1 + 0.2 * x2 + 0.5 * y1 - 0.25 * y2;
      CHECK(sim.step(vals(a[n]), kMathDefaultTolerance) == doctest::Approx(want).epsilon(1e-12));
      CHECK(run.step(vals(a[n])) == doctest::Approx(want).epsilon(1e-12));
      x2 = x1, x1 = a[n], y2 = y1, y1 = want;
    }
  }
  // Delays inside a delay's operand: (C·A)[-2] + (A[-1] + y[-1])[-1] = C·A[n−2] + A[n−2] + y[n−2].
  {
    MathExprSimulator sim(parsed("(C * A)[-2] + (A[-1] + y[-1])[-1]"));
    std::vector<double> y;
    for (size_t n = 0; n < 60; ++n) {
      const double an2 = n >= 2 ? a[n + 198] : 0.0, yn2 = n >= 2 ? y[n - 2] : 0.0;
      const double want = 0.5 * an2 + an2 + yn2;
      CHECK(sim.step(vals(a[n + 200], 0.0, 0.5), kMathDefaultTolerance) == doctest::Approx(want).epsilon(1e-12));
      y.push_back(want);
    }
  }
  // MX.15: a comb of 100 samples — the impulse comes back every 100 samples halved, exactly.
  {
    const char* text = "A + 0.5 * y[-100]";
    MathExprSimulator sim(parsed(text));
    const MathProgram prog = mathExprCompile(parsed(text));
    CHECK(prog.count("delay_whole") == 1);
    CHECK(prog.count("z1") == 0);
    StatefulRun run(prog);
    for (size_t n = 0; n < 450; ++n) {
      const double want = n % 100 == 0 ? std::pow(0.5, static_cast<double>(n / 100)) : 0.0;
      CHECK(sim.step(vals(n == 0 ? 1.0 : 0.0), kMathDefaultTolerance) == want);
      CHECK(run.step(vals(n == 0 ? 1.0 : 0.0)) == want);
    }
  }
  // Without state: every delay and y read 0 (the first sample).
  CHECK(ref("A[-1] + A", 2.0) == 2.0);
  CHECK(ref("A * B + y[-1] * (1 - B)", 2.0, 0.5) == 1.0);
}

// ---- MX.16: sr / nyquist; programs -----------------------------------------------------------------------------------
namespace {
std::array<double, kMathLetters> lettersOf(std::initializer_list<std::pair<char, double>> vs) {
  std::array<double, kMathLetters> v{};
  for (const auto& [l, x] : vs) v[static_cast<size_t>(l - 'A')] = x;
  return v;
}
MathScript script(std::string_view text) {
  MathExprError err;
  const std::optional<MathScript> s = parseMathScript(text, &err);
  REQUIRE_MESSAGE(s.has_value(), std::string(text) << ": " << err.message << " at " << err.offset);
  return *s;
}
std::string scriptError(std::string_view text, size_t* at = nullptr) {
  MathExprError err;
  const std::optional<MathScript> s = parseMathScript(text, &err);
  CHECK_MESSAGE(!s.has_value(), std::string(text));
  if (at != nullptr) *at = err.offset;
  return s ? std::string() : err.message;
}
// The band-pass of bug 2026-12-08_20-51-34 as its user would type it.
constexpr const char* kBandpass =
    "W = 6.283185307179586 * A / sr\n"
    "alpha = sin(W) / (2 * Q)\n"
    "b1 = -2 * cos(W) / (1 + alpha)\n"
    "a2 = (1 - alpha) / (1 + alpha)\n"
    "ap = a2 * X + b1 * X[-1] + X[-2] - b1 * ap[-1] - a2 * ap[-2]\n"
    "X - ap";
}  // namespace

TEST_CASE("MX.16 constants: sr is the rate the module runs at and nyquist half of it — read from MathExpr::rate by the "
          "reference, an `sr` atom (nothing folded across it) in the compiled program; they print back") {
  const MathExpr e = *parseMathExpr("6.283185307179586 * A / sr");
  CHECK(mathExprText(e) == "6.283185307179586 * A / sr");
  CHECK(mathExprReference(e, lettersOf({{'A', 1000.0}}), 0.0) == doctest::Approx(2.0 * std::numbers::pi * 1000.0 / 48000.0));
  MathExpr at96 = e;
  at96.rate = 96000.0;
  CHECK(mathExprReference(at96, lettersOf({{'A', 1000.0}}), 0.0) == doctest::Approx(2.0 * std::numbers::pi * 1000.0 / 96000.0));
  const MathExpr n = *parseMathExpr("min(A, nyquist)");
  CHECK(mathExprText(n) == "min(A, nyquist)");
  CHECK(mathExprReference(n, lettersOf({{'A', 30000.0}}), 0.0) == 24000.0);
  at96 = n;
  at96.rate = 96000.0;
  CHECK(mathExprReference(at96, lettersOf({{'A', 30000.0}}), 0.0) == 30000.0);
  // Either case is the rate; S * R is still the product of two inputs.
  CHECK(mathExprText(*parseMathExpr("A / SR")) == "A / sr");
  CHECK(mathExprText(*parseMathExpr("S * R")) == "S * R");
  CHECK(parseMathExpr("S * R")->uses('S' - 'A'));
  CHECK_FALSE(parseMathExpr("A / sr")->uses('S' - 'A'));
  // Compiled: one sr atom; nothing folds with the rate; no guard on the division by it.
  const MathProgram p = mathExprCompile(e);
  CHECK(p.count("sr") == 1);
  CHECK(p.count("div") == 1);
  CHECK(p.atomCount() == 3);  // sr, mul (A × 2π), div
  const MathProgram half = mathExprCompile(n);
  CHECK(half.count("sr") == 1);
  CHECK(half.count("mul") == 1);  // nyquist = sr × 0.5
  // A constant expression of the rate alone is a program too (no letter: one module, no inputs).
  const MathProgram alone = mathExprCompile(*parseMathExpr("1 / sr"));
  CHECK(alone.count("sr") == 1);
  // A ^ 2 is still the true power; A ^ sr the general one (the exponent is no constant of the text).
  CHECK(mathExprCompile(*parseMathExpr("A ^ 2")).count("pow") == 0);
  CHECK(mathExprCompile(*parseMathExpr("A ^ (sr / 24000)")).count("pow") == 1);
  // One module per operation: the rate stays in its module's text, as a number does.
  const MathModules m = mathExprModules(*parseMathExpr("sin(6.283185307179586 * A / sr)"));
  REQUIRE(m.nodes.size() == 3);
  CHECK(mathExprText(m.nodes[0].equation) == "6.283185307179586 * A");
  CHECK(mathExprText(m.nodes[1].equation) == "B / sr");
  CHECK(mathExprText(m.nodes[2].equation) == "sin(B)");
  // The simulator follows its rate.
  MathExprSimulator sim(e);
  sim.setRate(44100.0);
  CHECK(sim.step(lettersOf({{'A', 441.0}}), 0.0) == doctest::Approx(2.0 * std::numbers::pi / 100.0));
}

TEST_CASE("MX.16 programs: a text of several lines — name = expression, the last line the output; a one-line text is the "
          "same thing as its equation; the canonical text parses to itself") {
  {
    const MathScript s = script("A * (1 - B)");
    CHECK(s.single());
    CHECK(mathScriptText(s) == "A * (1 - B)");
    CHECK(mathExprText(s.output()) == "A * (1 - B)");
    CHECK(s.variables == parseMathExpr("A * (1 - B)")->variables);
  }
  {
    // MX.23: comparison is ==; `y = …` on the one line is the output written out.
    const MathScript s = script("A == B");
    CHECK(s.single());
    CHECK(s.gate);
    CHECK(s.tolerance);
    CHECK(mathScriptText(s) == "A == B");
    CHECK(mathScriptText(script("y = A * 2")) == "A * 2");
  }
  const MathScript s = script(kBandpass);
  REQUIRE(s.lines.size() == 6);
  CHECK(s.lines[0].name == "W");
  CHECK(s.lines[1].name == "alpha");
  CHECK(s.lines[4].name == "ap");
  CHECK(s.lines[5].name.empty());
  // The inputs: A (the cutoff), Q, X. W is a line, so no input.
  CHECK(s.variables == ((1u << 0) | (1u << ('Q' - 'A')) | (1u << ('X' - 'A'))));
  CHECK(s.delays);
  CHECK(s.feedback);
  CHECK_FALSE(s.gate);
  // Each line is its child module's equation: its letters are that module's inputs.
  CHECK(mathExprText(s.lines[0].expr) == "6.283185307179586 * A / sr");
  CHECK(mathExprText(s.lines[1].expr) == "sin(W) / (2 * Q)");
  CHECK(s.lines[1].reads['W' - 'A'] == 0);
  CHECK(s.lines[1].reads['Q' - 'A'] == -1);
  CHECK(mathExprText(s.lines[2].expr) == "-2 * cos(W) / (1 + A)");  // alpha: its first letter, free on this line
  CHECK(s.lines[2].reads[0] == 1);
  CHECK(mathExprText(s.lines[4].expr) == "A * X + B * X[-1] + X[-2] - B * y[-1] - A * y[-2]");  // its own name: y
  CHECK(s.lines[4].reads[0] == 3);
  CHECK(s.lines[4].reads[1] == 2);
  CHECK(s.lines[4].expr.feedback);
  CHECK(mathExprText(s.lines[5].expr) == "X - A");
  CHECK(s.lines[5].reads[0] == 4);
  const std::string text = mathScriptText(s);
  CHECK(text == std::string(kBandpass));
  CHECK(mathScriptText(script(text)) == text);
  CHECK(mathScriptLineCount(text) == 6);
  CHECK(mathScriptOutputLine(text) == "X - ap");
  CHECK(mathScriptLineCount("A * B") == 1);
  // Typed loosely: spaces, blank lines, lower-case letters (BR21.C: kept as typed), a name taking a letter an input uses.
  const MathScript loose = script("  w=6.28*a/sr \n\n gain_1 = g*w\r\ngain_1 + G[-1]");
  CHECK(mathScriptText(loose) == "w = 6.28 * a / sr\ngain_1 = g * w\ngain_1 + G[-1]");
  CHECK(mathExprText(loose.lines[2].expr) == "A + G[-1]");  // gain_1 cannot be G here: A
  CHECK(loose.lines[2].reads[0] == 1);
  CHECK(loose.lines[2].reads['G' - 'A'] == -1);
}

TEST_CASE("MX.16 programs: what is refused, with the place") {
  size_t at = 0;
  CHECK(scriptError("x1 = A * 2\nfoo + x1", &at) == "'foo' is not defined: a line foo = ... above gives it a value");
  CHECK(at == 11);
  CHECK(scriptError("A * 2\nB", &at) == "a line above the last needs a name: name = ...");
  CHECK(at == 0);
  CHECK(scriptError("sin = A\nsin + 1").find("is a function") != std::string::npos);
  CHECK(scriptError("sr = A\nA").find("is the sample rate") != std::string::npos);
  CHECK(scriptError("pi = A\nA") == "'pi' is never read: nothing reaches the output from it");  // (BR21.C: an ordinary name)
  CHECK(scriptError("y = A\nA") == "this line's value goes nowhere: y (line 1) is the output; name it: name = ...");
  CHECK(scriptError("z = A\nz").find("delay operator") != std::string::npos);
  CHECK(mathScriptText(script("out = A\nout + 1")) == "out = A\nout + 1");  // (MX.23: out is an ordinary name)
  CHECK(scriptError("g = A\ng = B\ng") == "'g' has a line already");
  CHECK(scriptError("g = A\nB", &at) == "'g' is never read: nothing reaches the output from it");
  CHECK(at == 0);
  CHECK(scriptError("g = A + g\ng") == "'g' in its own line needs a delay (g[-1])");
  CHECK(scriptError("u = v + A\nv = u * 2\nv", &at).find("'v' gets its value on a later line") != std::string::npos);
  CHECK(at == 4);
  CHECK(scriptError("u = y + A\nu").find("'y' gets its value on a later line") != std::string::npos);
  CHECK(scriptError("g =\ng", &at) == "nothing after =");
  CHECK(scriptError("g = A +\ng", &at).find("a value expected") != std::string::npos);
  CHECK(at == 7);
  CHECK(scriptError("\n \n") == "the equation is empty");
}

TEST_CASE("MX.16 programs: the reference — the band-pass program is the recurrence written out; a feed-forward program "
          "is one expression (flatten); a line with feedback of its own has none") {
  const MathScript s = script(kBandpass);
  MathScriptSimulator sim(s);
  double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0, worst = 0.0, peak = 0.0;
  for (uint32_t n = 0; n < 4096; ++n) {
    const double x = std::sin(2.0 * std::numbers::pi * 440.0 * n / 48000.0);
    const double fc = 300.0 + 4000.0 * (0.5 + 0.5 * std::sin(2.0 * std::numbers::pi * 3.0 * n / 48000.0)), q = 2.0;
    const double w = 2.0 * std::numbers::pi * fc / 48000.0, alpha = std::sin(w) / (2.0 * q);
    const double b = -2.0 * std::cos(w) / (1.0 + alpha), a = (1.0 - alpha) / (1.0 + alpha);
    const double ap = a * x + b * x1 + x2 - b * y1 - a * y2;
    x2 = x1, x1 = x, y2 = y1, y1 = ap;
    const double got = sim.step(lettersOf({{'A', fc}, {'Q', q}, {'X', x}}), 0.0);
    worst = std::max(worst, std::fabs(got - (x - ap)));
    peak = std::max(peak, std::fabs(got));
    if (n == 100) CHECK(sim.line(0) == doctest::Approx(w));
  }
  CHECK(worst < 1e-12);
  CHECK(peak > 0.1);
  CHECK_FALSE(mathScriptFlatten(s).has_value());  // ap feeds back on itself: no single expression with one y
  // sr follows the simulator's rate.
  MathScriptSimulator at96(s);
  at96.setRate(96000.0);
  (void)at96.step(lettersOf({{'A', 1000.0}, {'Q', 1.0}, {'X', 0.0}}), 0.0);
  CHECK(at96.line(0) == doctest::Approx(2.0 * std::numbers::pi * 1000.0 / 96000.0));
  // Feed-forward: one expression.
  const MathScript ff = script("g = A * 2\nh = g + B[-1]\nh * g - y[-1]");
  const std::optional<MathExpr> flat = mathScriptFlatten(ff);
  REQUIRE(flat.has_value());
  CHECK(mathExprText(*flat) == "(A * 2 + B[-1]) * (A * 2) - y[-1]");
  MathScriptSimulator a(ff);
  MathExprSimulator b(*flat);
  for (uint32_t n = 0; n < 64; ++n) {
    const auto v = lettersOf({{'A', std::sin(0.3 * n)}, {'B', std::cos(0.7 * n)}});
    CHECK(a.step(v, 0.0) == doctest::Approx(b.step(v, 0.0)).epsilon(1e-12));
  }
}

TEST_CASE("MX.16 programs: lines that read each other delayed (a loop across lines) — the trapezoidal state-variable "
          "filter, two states that feed each other, against the recurrence") {
  // Simper's SVF: v1 the band-pass, v2 the low-pass; s1, s2 the two integrator states.
  const MathScript s = script("g = tan(3.141592653589793 * A / sr)\n"
                              "k = 1 / Q\n"
                              "d = 1 / (1 + g * (g + k))\n"
                              "v3 = X - s2[-1]\n"
                              "v1 = d * (s1[-1] + g * v3)\n"
                              "v2 = s2[-1] + g * v1\n"
                              "s1 = 2 * v1 - s1[-1]\n"
                              "s2 = 2 * v2 - s2[-1]\n"
                              "v1");
  CHECK(mathScriptText(script(mathScriptText(s))) == mathScriptText(s));
  CHECK_FALSE(mathScriptFlatten(s).has_value());
  MathScriptSimulator sim(s);
  double s1 = 0.0, s2 = 0.0, worst = 0.0, peak = 0.0;
  for (uint32_t n = 0; n < 4096; ++n) {
    const double x = n % 97 == 0 ? 1.0 : 0.0;
    const double fc = 200.0 + 18000.0 * (n % 16) / 16.0, q = 4.0;  // a new cutoff every sample, across the band
    const double g = std::tan(std::numbers::pi * fc / 48000.0), k = 1.0 / q, d = 1.0 / (1.0 + g * (g + k));
    const double v3 = x - s2, v1 = d * (s1 + g * v3), v2 = s2 + g * v1;
    s1 = 2.0 * v1 - s1, s2 = 2.0 * v2 - s2;
    const double got = sim.step(lettersOf({{'A', fc}, {'Q', q}, {'X', x}}), 0.0);
    worst = std::max(worst, std::fabs(got - v1));
    peak = std::max(peak, std::fabs(got));
  }
  CHECK(worst < 1e-12);
  CHECK(peak > 0.05);
  CHECK(peak < 4.0);  // (and it stays bounded under the every-sample jumps that blow the direct form up: bug 2026-12-08_20-35-18)
}

// ---- MX.23: the text is a small DSP language ---------------------------------------------------------------------------

TEST_CASE("MX.23 language: `name =` assigns on every line, the last included; `y =` is Out wherever it stands") {
  {
    // A lone `y = …`, a lone assignment, a lone expression: the same one-line program.
    const MathScript a = script("y = A + B"), b = script("c = A + B"), c = script("A + B");
    CHECK(a.single());
    CHECK(mathScriptText(a) == "A + B");
    CHECK(mathScriptText(b) == "A + B");
    CHECK(a.variables == c.variables);
    CHECK(b.variables == c.variables);  // c is the line's name, not an input
    // Its own name delayed is feedback, on one line too.
    const MathScript fb = script("c = A + c[-1] * 0.5");
    CHECK(fb.feedback);
    CHECK(fb.variables == 1u);
    CHECK(mathScriptText(fb) == "A + y[-1] * 0.5");
  }
  {
    // y on a middle line, a line after it reading y (undelayed: it is above) and y reading that line delayed.
    const MathScript s = script("g = A * 2\ny = g + s[-1]\ns = y * 0.5");
    REQUIRE(s.lines.size() == 3);
    CHECK(s.out == 1);
    CHECK(s.lines[1].name == "y");
    CHECK(s.variables == 1u);
    CHECK(mathScriptText(s) == "g = A * 2\ny = g + s[-1]\ns = y * 0.5");
    CHECK(mathScriptText(script(mathScriptText(s))) == mathScriptText(s));
    CHECK(mathScriptOutputLine(mathScriptText(s)) == "y = g + s[-1]");
    // The reference: y[n] = 2a + 0.5 y[n-1].
    MathScriptSimulator sim(s);
    double y = 0.0;
    for (uint32_t n = 0; n < 32; ++n) {
      const double a = std::sin(0.37 * n);
      y = 2.0 * a + 0.5 * y;
      CHECK(sim.step(lettersOf({{'A', a}}), 0.0) == doctest::Approx(y).epsilon(1e-12));
    }
  }
  {
    // With no y, the last line is Out, a bare expression or an assignment.
    const MathScript s = script("w = A * 2\nv = w + 1");
    CHECK(s.out == 1);
    CHECK(mathExprReference(*mathScriptFlatten(s), lettersOf({{'A', 3.0}}), 0.0) == doctest::Approx(7.0));
  }
  // What is refused, with the place.
  size_t at = 0;
  CHECK(mathScriptText(script("A = B")) == "B");  // (no compat: a lone `A = B` assigns: Out = B, no gate)
  CHECK_FALSE(script("A = B").gate);
  CHECK(scriptError("y = A = B", &at) == "use == to compare");
  CHECK(at == 6);
  CHECK(scriptError("g = A\ny = g = 1", &at) == "use == to compare");
  CHECK(at == 12);
  CHECK(errorOf("A = B").message == "use == to compare");
  CHECK(errorOf("A = B").offset == 2);
  CHECK(scriptError("y = A + y", &at) == "y needs a delay (y[-1])");
  CHECK(scriptError("u = y + A\ny = u", &at).find("'y' gets its value on a later line") != std::string::npos);
}

TEST_CASE("MX.23 / BR21.C language: implicit multiply after a number; samplerate is sr; constants are lines") {
  CHECK(canon("2A") == "2 * A");
  CHECK(canon("2(A + B)") == "2 * (A + B)");
  CHECK(canon("0.5sin(A)") == "0.5 * sin(A)");
  CHECK(canon("2sr") == "2 * sr");
  CHECK(canon("2 * A / samplerate") == "2 * A / sr");
  CHECK(canon("SampleRate") == "sr");
  // Not between a name and a bracket, nor between two names.
  CHECK(errorOf("sr(A)").message.find("operator is missing") != std::string::npos);
  CHECK(errorOf("AB").message == "'AB' is not defined");
  // BR21.C (ticket 2026-12-21_08-53-43): constants are what a program defines — pi, e, b1 … as names, case kept.
  const MathScript k = script("pi = 3.141592653589793\ne = 2.718281828459045\nb1 = 2\nb1 * pi * A / sr + e ^ B");
  CHECK(mathScriptText(k) == "pi = 3.141592653589793\ne = 2.718281828459045\nb1 = 2\nb1 * pi * A / sr + e ^ B");
  CHECK(k.variables == 0b11u);  // A and B; pi, e and b1 are lines
  CHECK(mathExprReference(*mathScriptFlatten(k), lettersOf({{'A', 4800.0}, {'B', 2.0}}), 0.0) ==
        doctest::Approx(2.0 * std::numbers::pi * 0.1 + std::exp(2.0)).epsilon(1e-9));
  // The ticket's program: f and F are two names (F an input, f a line); nothing is capitalised.
  const MathScript t = script("pi = 3.14159\nT = 1 / (pi * F / 48000)\nf = 2 * T\nf * X");
  CHECK(mathScriptText(t).find("f = 2 * T") != std::string::npos);
  CHECK(t.uses('F' - 'A'));
  CHECK(t.uses('X' - 'A'));
}

TEST_CASE("MX.23 language: the ticket's program — inputs A, B, X; the same samples as the hand-expanded line; no bigger "
          "when compiled") {
  const MathScript s = script("w = 2 * 3.14159 * a / b\ny = (a*x + a*x[-1] + a*y[-1]) * w");
  CHECK(s.variables == ((1u << 0) | (1u << 1) | (1u << ('X' - 'A'))));
  CHECK(s.out == 1);
  CHECK(mathScriptText(s) == "w = 2 * 3.14159 * a / b\n(a * x + a * x[-1] + a * y[-1]) * w");  // (y = as the last line: bare)
  const MathExpr hand = parsed("(a * x + a * x[-1] + a * y[-1]) * (2 * 3.14159 * a / b)");
  const std::optional<MathExpr> flat = mathScriptFlatten(s);
  REQUIRE(flat.has_value());
  CHECK(mathExprText(*flat) == mathExprText(hand));
  MathScriptSimulator a(s);
  MathExprSimulator b(hand);
  for (uint32_t n = 0; n < 256; ++n) {
    const auto v = lettersOf({{'A', 0.3 + 0.2 * std::sin(0.01 * n)}, {'B', 7.0 + std::cos(0.02 * n)}, {'X', std::sin(0.9 * n)}});
    CHECK(a.step(v, 0.0) == doctest::Approx(b.step(v, 0.0)).epsilon(1e-12));
  }
  // The flattened program is the hand-written line exactly (the plot and a printed circuit read it): the same atoms.
  CHECK(mathExprCompile(*flat).atomCount() == mathExprCompile(hand).atomCount());
}

// document-13: 12 lines that each read the one before three times are 3^12 reads written out; shared they are a few nodes.
TEST_CASE("MX.16 programs: a program as one expression shares the lines it reads; what its text would be is counted, not "
          "written") {
  std::string text = "l1 = A * A + A[-1] / 3\n";
  for (int i = 2; i <= 12; ++i) {
    const std::string p = "l" + std::to_string(i - 1);
    text += "l" + std::to_string(i) + " = " + p + " * 0.5 + sin(" + p + ") * " + p + "[-1]\n";
  }
  const MathScript s = script(text + "l12");
  const std::optional<MathExpr> flat = mathScriptFlatten(s);
  REQUIRE(flat.has_value());
  CHECK(flat->nodes.size() < 200);
  CHECK(mathExprPrintedNodes(*flat) > 500000);
  // Copied into another expression it stays shared.
  MathExpr outer;
  std::array<int32_t, kMathLetters> letters;
  letters.fill(-1);
  letters[0] = mathExprAddVariable(outer, 1);
  mathExprSetRoot(outer, mathExprAddCopy(outer, *flat, letters));
  CHECK(outer.nodes.size() < 200);
  CHECK(mathExprPrintedNodes(outer) == mathExprPrintedNodes(*flat));
  // Its simulator works each shared node out once per sample (this loop would take minutes otherwise) and gives the lines'
  // own values.
  MathScriptSimulator a(s);
  MathExprSimulator b(*flat);
  for (uint32_t n = 0; n < 4096; ++n) {
    const auto v = lettersOf({{'A', std::sin(0.3 * n)}});
    const double x = a.step(v, 0.0), y = b.step(v, 0.0);
    if (std::fabs(x - y) > 1e-12 * std::max(1.0, std::fabs(x))) FAIL("sample " << n << ": " << x << " against " << y);
  }
  // A text's own count is its tree.
  CHECK(mathExprPrintedNodes(parsed("A * 2 + B")) == 5);
  CHECK(mathExprPrintedNodes(MathExpr{}) == 0);
}
