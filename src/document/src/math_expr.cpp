// MX.6: the Math module's typed equation (pq/document/math_expr.h: grammar, semantics).
#include "pq/document/math_expr.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdio>
#include <cmath>
#include <limits>
#include <numbers>

namespace pq::doc {

namespace {

constexpr double kFloatMax = 3.4028234663852886e38;
constexpr double kDivEps = static_cast<double>(static_cast<float>(kMathDivEpsilon));  // (the atoms compare in float)

constexpr MathFunction kFunctions[] = {
    {"sin", 1, 1},   {"cos", 1, 1},   {"tan", 1, 1},     {"tanh", 1, 1},  {"exp", 1, 1},      {"log", 1, 1},
    {"sqrt", 1, 1},  {"abs", 1, 1},   {"sign", 1, 1},    {"floor", 1, 1}, {"ceil", 1, 1},     {"round", 1, 1},
    {"frac", 1, 1},  {"min", 2, 255}, {"max", 2, 255},   {"mod", 2, 2},   {"pow", 2, 2},      {"atan2", 2, 2},
    {"hypot", 2, 2}, {"avg", 2, 2},   {"absdiff", 2, 2}, {"wrap", 2, 2},  {"fold", 2, 2},     {"clip", 2, 3},
    {"lerp", 3, 3},  {"if", 3, 3},    {"nand", 2, 2},    {"nor", 2, 2},   {"xnor", 2, 2},     {"db", 1, 1},
    {"todb", 1, 1},  {"softclip", 1, 1},
    // MX.8
    {"sinh", 1, 1},  {"cosh", 1, 1},  {"asin", 1, 1},    {"acos", 1, 1},  {"atan", 1, 1},     {"ln", 1, 1},
    {"log2", 1, 1},  {"log10", 1, 1}, {"exp2", 1, 1},    {"trunc", 1, 1}, {"cbrt", 1, 1},
};

// The named constants (math_expr.h "CONSTANTS"). BR21.C: only the rate — pi, tau, e and phi are no longer built in (a
// program defines them: `pi = 3.14159265`).
struct Constant {
  std::string_view name;
  double value;
};
// MX.16: sr and nyquist are the module's rate and half of it: `value` is what they read at 48 kHz (MathNode::number);
// the reference reads MathExpr::rate, the engine its `sr` atom (rateScale).
constexpr Constant kConstants[] = {
    {"sr", 48000.0},
    {"nyquist", 24000.0},
};
// A Constant node that is the rate (× this), else 0.
double rateScale(const MathNode& n) noexcept {
  if (n.op != MathOp::Constant) return 0.0;
  return n.fn == "sr" ? 1.0 : n.fn == "nyquist" ? 0.5 : 0.0;
}
const Constant* findConstant(std::string_view name) noexcept {
  if (name == "samplerate") name = "sr";  // MX.23: another spelling (the text prints sr)
  for (const Constant& c : kConstants)
    if (c.name == name) return &c;
  return nullptr;
}

constexpr MathTemplate kTemplates[] = {
    {"Compare", "<", "A < B", "lt less smaller below"},
    {"Compare", ">", "A > B", "gt greater larger above"},
    {"Compare", "≤", "A <= B", "le less equal"},
    {"Compare", "≥", "A >= B", "ge greater equal"},
    {"Compare", "==", "A == B", "eq = equal same tolerance"},
    {"Compare", "≠", "A != B", "ne <> not equal different"},
    {"Logic", "and", "A and B", "&& both"},
    {"Logic", "or", "A or B", "|| either"},
    {"Logic", "xor", "A xor B", "exclusive"},
    {"Logic", "nand", "nand(A, B)", "not and"},
    {"Logic", "nor", "nor(A, B)", "not or"},
    {"Logic", "xnor", "xnor(A, B)", "equivalent"},
    {"Logic", "not", "not A", "! invert negate"},
    {"Arithmetic", "+", "A + B", "add plus sum"},
    {"Arithmetic", "−", "A - B", "sub minus subtract difference"},
    {"Arithmetic", "×", "A * B", "mul times multiply product vca gain"},
    {"Arithmetic", "÷", "A / B", "div divide quotient"},
    {"Arithmetic", "mod", "A % B", "modulo remainder"},
    {"Arithmetic", "pow", "pow(A, B)", "^ power exponent"},
    {"Arithmetic", "avg", "avg(A, B)", "average mean middle"},
    {"Arithmetic", "|A−B|", "absdiff(A, B)", "absolute difference distance"},
    {"Range", "min", "min(A, B)", "minimum smaller lower"},
    {"Range", "max", "max(A, B)", "maximum larger upper"},
    {"Range", "clip", "clip(A, B)", "clamp limit saturate"},
    {"Range", "wrap", "wrap(A, B)", "modulo wrap around"},
    {"Range", "fold", "fold(A, B)", "mirror reflect wavefold"},
    {"Range", "soft", "softclip(A)", "soft clip guard limit saturate knee"},
    {"Geometry", "atan2", "atan2(A, B)", "angle arctangent phase polar"},
    {"Geometry", "hypot", "hypot(A, B)", "magnitude length distance radius"},
    {"Functions", "sin", "sin(A)", "sine radians wave"},
    {"Functions", "cos", "cos(A)", "cosine radians"},
    {"Functions", "tanh", "tanh(A)", "saturate sigmoid drive"},
    {"Functions", "abs", "abs(A)", "absolute rectify magnitude"},
    {"Functions", "sign", "sign(A)", "polarity signum square"},
    {"Functions", "sqrt", "sqrt(A)", "square root"},
    {"Functions", "exp", "exp(A)", "exponential e"},
    {"Functions", "log", "log(A)", "logarithm natural ln"},
    {"Functions", "floor", "floor(A)", "round down integer step quantise"},
    {"Functions", "round", "round(A)", "nearest integer step quantise"},
    {"Functions", "frac", "frac(A)", "fraction fractional part saw"},
    {"Functions", "if", "if(A > 0, B, C)", "choose switch select condition mux"},
    {"Trig", "tan", "tan(A)", "tangent radians"},
    {"Trig", "sinh", "sinh(A)", "hyperbolic sine"},
    {"Trig", "cosh", "cosh(A)", "hyperbolic cosine"},
    {"Trig", "asin", "asin(A)", "arcsine inverse sine"},
    {"Trig", "acos", "acos(A)", "arccosine inverse cosine"},
    {"Trig", "atan", "atan(A)", "arctangent inverse tangent"},
    {"Exp & Log", "log2", "log2(A)", "logarithm base 2 octaves"},
    {"Exp & Log", "log10", "log10(A)", "logarithm base 10 decades"},
    {"Exp & Log", "exp2", "exp2(A)", "2 to the power octaves"},
    {"Exp & Log", "cbrt", "cbrt(A)", "cube root"},
    {"Patching", "duck", "A * (1 - B)", "sidechain duck envelope"},
    {"Patching", "xfade", "lerp(A, B, C)", "crossfade mix blend lerp interpolate"},
    {"Patching", "ring", "A * B", "ring mod modulation am"},
};

const MathFunction* findFunction(std::string_view name) noexcept {
  for (const MathFunction& f : kFunctions)
    if (f.name == name) return &f;
  return nullptr;
}

// ---- tokens -----------------------------------------------------------------------------------------------------------
enum class T : uint8_t {
  Num, Var, Const, Fn, LP, RP, Comma, Plus, Minus, Star, Slash, Percent, Caret, Lt, Gt, Le, Ge, Eq, Ne, And, Or, Xor, Not, End,
  Z, Out, LB, RB,  // MX.10: lower-case z (the delay operator), lower-case y (the module's Out), [ ]
};
struct Token {
  T kind = T::End;
  size_t offset = 0;
  double number = 0.0;
  uint8_t letter = 0;
  const MathFunction* fn = nullptr;
  std::string_view text;
  int32_t name = -1;  // MX.16: a Var that is a program's name (NameTable index); its letter is given after the scan
  bool lower = false;  // BR21.C: a Var typed lower case (printed so)
};
// MX.16: the names a program's line may read (its lines' variables, and y on a line that is not the last).
using NameTable = std::vector<std::string>;

bool isDigit(char c) noexcept { return c >= '0' && c <= '9'; }
bool isLetter(char c) noexcept { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool isNameChar(char c) noexcept { return isLetter(c) || isDigit(c) || c == '_'; }
// Whether identifier `id` as typed is name `name`. BR21.C: names are case-sensitive (`f` and `F` are two names).
bool sameName(std::string_view id, std::string_view name) noexcept { return id == name; }

bool tokenize(std::string_view s, std::vector<Token>& out, MathExprError& err, const NameTable* names = nullptr) {
  size_t i = 0;
  auto fail = [&](std::string m, size_t at) {
    err = {std::move(m), at};
    return false;
  };
  auto push = [&](T k, size_t at, size_t len) {
    Token t;
    t.kind = k;
    t.offset = at;
    t.text = s.substr(at, len);
    out.push_back(t);
    i = at + len;
  };
  while (i < s.size()) {
    const char c = s[i];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      ++i;
      continue;
    }
    if (isDigit(c) || (c == '.' && i + 1 < s.size() && isDigit(s[i + 1]))) {
      size_t j = i;
      while (j < s.size() && isDigit(s[j])) ++j;
      if (j < s.size() && s[j] == '.') {
        ++j;
        while (j < s.size() && isDigit(s[j])) ++j;
      }
      if (j < s.size() && (s[j] == 'e' || s[j] == 'E')) {  // an exponent only when digits follow (2e is 2·E)
        size_t k = j + 1;
        if (k < s.size() && (s[k] == '+' || s[k] == '-')) ++k;
        if (k < s.size() && isDigit(s[k])) {
          while (k < s.size() && isDigit(s[k])) ++k;
          j = k;
        }
      }
      double v = 0.0;
      const auto r = std::from_chars(s.data() + i, s.data() + j, v);
      if (r.ec != std::errc() || !std::isfinite(v)) return fail("not a number", i);
      const size_t at = i;
      push(T::Num, at, j - at);
      out.back().number = v;
      continue;
    }
    if (names != nullptr && (isLetter(c) || c == '_')) {  // MX.16: a whole identifier that is one of the program's names
      size_t j = i;
      while (j < s.size() && isNameChar(s[j])) ++j;
      const std::string_view id = s.substr(i, j - i);
      int32_t found = -1;
      for (size_t k = 0; k < names->size() && found < 0; ++k)
        if (sameName(id, (*names)[k])) found = static_cast<int32_t>(k);
      if (found >= 0) {
        const size_t at = i;
        push(T::Var, at, j - at);
        out.back().name = found;
        continue;
      }
    }
    if (isLetter(c) || c == '_') {
      // BR21.C: an identifier is a whole name — letters, digits and _ (`ab` is one name, never a * b; `b1` one name).
      size_t j = i;
      while (j < s.size() && isNameChar(s[j])) ++j;
      const size_t at = i;
      const std::string_view id = s.substr(at, j - at);
      std::string name;
      for (const char ch : id) name.push_back(lower(ch));
      auto undefined = [&] {
        if (names != nullptr)  // MX.16: in a program a name is what some line assigns
          return fail("'" + std::string(id) + "' is not defined: a line " + std::string(id) + " = ... above gives it a value", at);
        return fail("'" + std::string(id) + "' is not defined", at);
      };
      if (const Constant* k = id.size() > 1 ? findConstant(name) : nullptr) {
        push(T::Const, at, j - at);
        out.back().number = k->value;
        out.back().text = k->name;  // (the canonical spelling: a static string)
      } else if (id.size() == 1 && (id[0] == 'z' || id[0] == 'y')) {  // MX.10: case-sensitive (Y, Z are letters)
        push(id[0] == 'z' ? T::Z : T::Out, at, 1);
      } else if (id.size() == 1 && (id[0] == 'e' || id[0] == 'E')) {
        return undefined();  // BR21.C: e is no constant, and E is never an input (the module's letters skip it)
      } else if (id.size() == 1 && isLetter(id[0])) {
        // A single letter nobody assigns: the module's input of that letter (either case; printed as typed).
        push(T::Var, at, 1);
        out.back().letter = static_cast<uint8_t>(name[0] - 'a');
        out.back().lower = id[0] >= 'a' && id[0] <= 'z';
      } else if (name == "and") {
        push(T::And, at, 3);
      } else if (name == "or") {
        push(T::Or, at, 2);
      } else if (name == "xor") {
        push(T::Xor, at, 3);
      } else if (name == "not") {
        push(T::Not, at, 3);
      } else if (const MathFunction* f = findFunction(name)) {
        push(T::Fn, at, j - at);
        out.back().fn = f;
      } else {
        return undefined();
      }
      continue;
    }
    auto starts = [&](std::string_view p) { return s.substr(i, p.size()) == p; };
    struct Sym {
      std::string_view text;
      T kind;
    };
    static constexpr Sym kSyms[] = {
        {"<=", T::Le},  {">=", T::Ge},  {"==", T::Eq},      {"!=", T::Ne},      {"<>", T::Ne},     {"&&", T::And},
        {"||", T::Or},  {"\xE2\x89\xA4", T::Le},            {"\xE2\x89\xA5", T::Ge},               {"\xE2\x89\xA0", T::Ne},
        {"\xC3\x97", T::Star},          {"\xC2\xB7", T::Star},                  {"\xC3\xB7", T::Slash},
        {"\xE2\x88\x92", T::Minus},
        {"<", T::Lt},   {">", T::Gt},   {"!", T::Not},      {"+", T::Plus},    {"-", T::Minus},
        {"*", T::Star}, {"/", T::Slash}, {"%", T::Percent}, {"^", T::Caret},    {"(", T::LP},      {")", T::RP},
        {",", T::Comma}, {"[", T::LB},    {"]", T::RB},
    };
    // MX.23: a single = is an assignment, only after a line's leading name (taken off before the expression is read).
    if (c == '=' && !starts("==")) return fail("use == to compare", i);
    bool found = false;
    for (const Sym& sym : kSyms)
      if (starts(sym.text)) {
        push(sym.kind, i, sym.text.size());
        found = true;
        break;
      }
    if (!found) {
      size_t len = 1;  // one UTF-8 character
      while (i + len < s.size() && (static_cast<unsigned char>(s[i + len]) & 0xC0u) == 0x80u) ++len;
      return fail("unexpected '" + std::string(s.substr(i, len)) + "'", i);
    }
  }
  Token end;
  end.kind = T::End;
  end.offset = s.size();
  out.push_back(end);
  return true;
}

// ---- parser -----------------------------------------------------------------------------------------------------------
struct Parser {
  std::vector<Token> toks;
  size_t pos = 0;
  T last = T::End;  // the kind of the last token consumed
  MathExpr e;
  MathExprError err;
  bool failed = false;

  const Token& cur() const { return toks[pos]; }
  void advance() {
    last = toks[pos].kind;
    if (toks[pos].kind != T::End) ++pos;
  }
  int32_t fail(std::string m, size_t at) {
    if (!failed) err = {std::move(m), at};
    failed = true;
    return -1;
  }
  int32_t node(MathOp op, std::vector<int32_t> args) {
    MathNode n;
    n.op = op;
    n.args = std::move(args);
    e.nodes.push_back(std::move(n));
    return static_cast<int32_t>(e.nodes.size() - 1);
  }
  std::string describe(const Token& t) const {
    return t.kind == T::End ? std::string("the end") : "'" + std::string(t.text) + "'";
  }
  std::vector<std::pair<int32_t, size_t>> outputs;  // MX.10: each y node and its offset (the error points at it)

  // MX.15: the cap's message (the module's rate: an oversampled module's samples are shorter).
  static constexpr std::string_view kTooFar = "at most 65536 samples back (at the module's rate: oversampling counts)";
  // MX.10: `x` delayed by n more samples (a delay of a delay is one delay of the sum).
  int32_t delayed(int32_t x, uint32_t n, size_t at) {
    MathNode& m = e.nodes[static_cast<size_t>(x)];
    const uint32_t total = n + (m.op == MathOp::Delay ? static_cast<uint32_t>(m.number) : 0u);
    if (total > kMathMaxDelay) return fail(std::string(kTooFar), at);
    if (m.op == MathOp::Delay) {
      m.number = static_cast<double>(total);
      return x;
    }
    const int32_t d = node(MathOp::Delay, {x});
    e.nodes[static_cast<size_t>(d)].number = static_cast<double>(n);
    return d;
  }
  // MX.10: the whole number n of a delay (cur() is its `-`), 1 … kMathMaxDelay; 0: failed with `message`.
  uint32_t samplesBack(std::string_view message) {
    if (cur().kind != T::Minus) {
      fail(std::string(message), cur().offset);
      return 0;
    }
    advance();
    const Token t = cur();
    if (t.kind != T::Num || t.number != std::floor(t.number) || t.number < 1.0) {
      fail(std::string(message), t.offset);
      return 0;
    }
    if (t.number > kMathMaxDelay) {
      fail(std::string(kTooFar), t.offset);
      return 0;
    }
    advance();
    return static_cast<uint32_t>(t.number);
  }
  // MX.10: z^-n (cur() is the z).
  uint32_t parseZ() {
    static constexpr std::string_view kOnly = "only z^-1, z^-2 … z^-65536 (z is the delay; the letter is upper case: Z)";
    const size_t at = cur().offset;
    advance();
    if (cur().kind != T::Caret) {
      fail(std::string(kOnly), at);
      return 0;
    }
    advance();
    if (cur().kind != T::Minus) {
      fail(std::string(kOnly), at);
      return 0;
    }
    return samplesBack(kOnly);
  }
  // MX.10: postfix [-n] after operand `x` (a letter, y or a bracket), any number of them.
  int32_t indexed(int32_t x) {
    while (!failed && cur().kind == T::LB) {
      const size_t at = cur().offset;
      advance();
      const uint32_t n = samplesBack("an index is [-1], [-2] … [-65536]: that many samples back");
      if (failed) return -1;
      if (cur().kind != T::RB) return fail("']' expected, not " + describe(cur()), cur().offset);
      advance();
      x = delayed(x, n, at);
    }
    return failed ? -1 : x;
  }
  // (MX.10) An index goes on a letter, y or a bracket only.
  int32_t noIndex(int32_t n) {
    if (cur().kind == T::LB) return fail("[-n] goes on a letter, y or (…): write (…)[-n]", cur().offset);
    return n;
  }

  int32_t parseOr() {
    int32_t l = parseAnd();
    while (!failed && (cur().kind == T::Or || cur().kind == T::Xor)) {
      const MathOp op = cur().kind == T::Or ? MathOp::Or : MathOp::Xor;
      advance();
      const int32_t r = parseAnd();
      if (failed) return -1;
      l = node(op, {l, r});
    }
    return failed ? -1 : l;
  }
  int32_t parseAnd() {
    int32_t l = parseCompare();
    while (!failed && cur().kind == T::And) {
      advance();
      const int32_t r = parseCompare();
      if (failed) return -1;
      l = node(MathOp::And, {l, r});
    }
    return failed ? -1 : l;
  }
  static std::optional<MathOp> compareOp(T k) {
    switch (k) {
      case T::Lt: return MathOp::Lt;
      case T::Gt: return MathOp::Gt;
      case T::Le: return MathOp::Le;
      case T::Ge: return MathOp::Ge;
      case T::Eq: return MathOp::Eq;
      case T::Ne: return MathOp::Ne;
      default: return std::nullopt;
    }
  }
  int32_t parseCompare() {
    int32_t l = parseSum();
    while (!failed) {
      const std::optional<MathOp> op = compareOp(cur().kind);
      if (!op) break;
      advance();
      const int32_t r = parseSum();
      if (failed) return -1;
      l = node(*op, {l, r});
    }
    return failed ? -1 : l;
  }
  int32_t parseSum() {
    int32_t l = parseTerm();
    while (!failed && (cur().kind == T::Plus || cur().kind == T::Minus)) {
      const MathOp op = cur().kind == T::Plus ? MathOp::Add : MathOp::Sub;
      advance();
      const int32_t r = parseTerm();
      if (failed) return -1;
      l = node(op, {l, r});
    }
    return failed ? -1 : l;
  }
  int32_t parseTerm() {
    // MX.10: a z^-n factor delays the product of the term's other factors (math_expr.h "DELAYS").
    int32_t l = -1;
    uint32_t delay = 0;
    size_t zAt = 0;
    for (bool first = true; !failed; first = false) {
      MathOp op = MathOp::Mul;
      if (!first) {
        const T k = cur().kind;
        if (k == T::Star || k == T::Slash || k == T::Percent) {
          op = k == T::Star ? MathOp::Mul : k == T::Slash ? MathOp::Div : MathOp::Mod;
          advance();
        } else if (k == T::Num || k == T::Var || k == T::Const || k == T::Fn || k == T::LP || k == T::Z || k == T::Out) {
          // Implicit multiply: only the pairs that read as a product (math_expr.h "IMPLICIT MULTIPLY"; y and z read as
          // letters, `]` as `)`).
          // BR21.C: only a NUMBER before a name, a function or a bracket (2x, 2sin(x), 3(a + b)); everything else
          // writes its * (a name before a bracket is no call: write a * (…)).
          const bool letter = k == T::Var || k == T::Out || k == T::Z;
          const bool ok = last == T::Num && (letter || k == T::LP || k == T::Fn || k == T::Const);
          if (!ok) return fail("an operator is missing before " + describe(cur()) + " (write * for a product)", cur().offset);
        } else {
          break;
        }
      }
      if (cur().kind == T::Z) {
        if (op != MathOp::Mul) return fail("z^-n delays a product: write it as a factor (A * z^-1), not after / or %", cur().offset);
        if (delay == 0) zAt = cur().offset;
        const uint32_t n = parseZ();
        if (failed) return -1;
        delay += n;
        if (delay > kMathMaxDelay) return fail(std::string(kTooFar), zAt);
        continue;
      }
      if (l < 0 && op != MathOp::Mul) return fail("z^-n delays a product: write (1 / A) * z^-1", cur().offset);
      const int32_t r = parseUnary();
      if (failed) return -1;
      l = l < 0 ? r : node(op, {l, r});
    }
    if (failed) return -1;
    if (delay > 0) {
      if (l < 0) return fail("z^-n delays the other factors of its term: write A * z^-1", zAt);
      return delayed(l, delay, zAt);
    }
    return l;
  }
  int32_t parseUnary() {
    const T k = cur().kind;
    if (k == T::Minus || k == T::Not) {
      advance();
      const int32_t x = parseUnary();
      if (failed) return -1;
      return node(k == T::Minus ? MathOp::Neg : MathOp::Not, {x});
    }
    if (k == T::Plus) {
      advance();
      return parseUnary();
    }
    return parsePower();
  }
  int32_t parsePower() {
    const int32_t b = parsePrimary();
    if (failed) return -1;
    if (cur().kind != T::Caret) return b;
    advance();
    const int32_t x = parseUnary();
    if (failed) return -1;
    return node(MathOp::Pow, {b, x});
  }
  int32_t parsePrimary() {
    const Token t = cur();
    switch (t.kind) {
      case T::Num: {
        advance();
        const int32_t n = node(MathOp::Number, {});
        e.nodes[static_cast<size_t>(n)].number = t.number;
        return noIndex(n);
      }
      case T::Var: {
        advance();
        const int32_t n = node(MathOp::Variable, {});
        e.nodes[static_cast<size_t>(n)].letter = t.letter;
        e.nodes[static_cast<size_t>(n)].lower = t.lower;  // BR21.C: printed as typed
        e.variables |= 1u << t.letter;
        return indexed(n);
      }
      case T::Out: {  // MX.10
        advance();
        const int32_t n = node(MathOp::Output, {});
        outputs.emplace_back(n, t.offset);
        return indexed(n);
      }
      case T::Z: return fail("z^-n is a factor of a product: write A * z^-1", t.offset);
      case T::Const: {
        advance();
        const int32_t n = node(MathOp::Constant, {});
        e.nodes[static_cast<size_t>(n)].number = t.number;
        e.nodes[static_cast<size_t>(n)].fn = t.text;
        return noIndex(n);
      }
      case T::LP: {
        advance();
        const int32_t x = parseOr();
        if (failed) return -1;
        if (cur().kind != T::RP) return fail("')' expected, not " + describe(cur()), cur().offset);
        advance();
        return indexed(x);
      }
      case T::Fn: {
        advance();
        if (cur().kind != T::LP) return fail("'(' expected after " + std::string(t.fn->name), cur().offset);
        advance();
        std::vector<int32_t> args;
        if (cur().kind != T::RP) {
          for (;;) {
            const int32_t a = parseOr();
            if (failed) return -1;
            args.push_back(a);
            if (cur().kind != T::Comma) break;
            advance();
          }
        }
        if (cur().kind != T::RP) return fail("')' or ',' expected, not " + describe(cur()), cur().offset);
        if (args.size() < t.fn->minArgs || args.size() > t.fn->maxArgs) {
          std::string want = std::to_string(t.fn->minArgs);
          if (t.fn->maxArgs == 255) want += " or more";
          else if (t.fn->maxArgs != t.fn->minArgs) want += " or " + std::to_string(t.fn->maxArgs);
          return fail(std::string(t.fn->name) + " takes " + want + (want == "1" ? " value" : " values") + ", not " + std::to_string(args.size()), t.offset);
        }
        advance();
        const int32_t n = node(MathOp::Call, std::move(args));
        e.nodes[static_cast<size_t>(n)].fn = t.fn->name;
        return noIndex(n);
      }
      default: return fail("a value expected, not " + describe(t), t.offset);
    }
  }
};

bool isCompare(MathOp op) noexcept { return op >= MathOp::Lt && op <= MathOp::Ne; }
bool gateNode(const MathNode& n) noexcept {
  if (isCompare(n.op) || n.op == MathOp::And || n.op == MathOp::Or || n.op == MathOp::Xor || n.op == MathOp::Not) return true;
  return n.op == MathOp::Call && (n.fn == "nand" || n.fn == "nor" || n.fn == "xnor");
}

// ---- canonical text ---------------------------------------------------------------------------------------------------
int precedence(MathOp op) noexcept {
  switch (op) {
    case MathOp::Or:
    case MathOp::Xor: return 1;
    case MathOp::And: return 2;
    case MathOp::Lt:
    case MathOp::Gt:
    case MathOp::Le:
    case MathOp::Ge:
    case MathOp::Eq:
    case MathOp::Ne: return 3;
    case MathOp::Add:
    case MathOp::Sub: return 4;
    case MathOp::Mul:
    case MathOp::Div:
    case MathOp::Mod: return 5;
    case MathOp::Neg:
    case MathOp::Not: return 6;
    case MathOp::Pow: return 7;
    default: return 8;
  }
}
std::string_view symbol(MathOp op) noexcept {
  switch (op) {
    case MathOp::Or: return "or";
    case MathOp::Xor: return "xor";
    case MathOp::And: return "and";
    case MathOp::Lt: return "<";
    case MathOp::Gt: return ">";
    case MathOp::Le: return "<=";
    case MathOp::Ge: return ">=";
    case MathOp::Eq: return "==";
    case MathOp::Ne: return "!=";
    case MathOp::Add: return "+";
    case MathOp::Sub: return "-";
    case MathOp::Mul: return "*";
    case MathOp::Div: return "/";
    case MathOp::Mod: return "%";
    case MathOp::Pow: return "^";
    default: return {};
  }
}
// MX.16: how a program's line prints its letters and its y (null: A–Z and y).
struct PrintNames {
  const std::array<std::string, kMathLetters>* letters = nullptr;
  std::string_view output;
};
void print(const MathExpr& e, int32_t i, int minPrec, std::string& out, const PrintNames& names = {}) {
  const MathNode& n = e.nodes[static_cast<size_t>(i)];
  auto print = [&names](const MathExpr& ex, int32_t at, int prec, std::string& to) { pq::doc::print(ex, at, prec, to, names); };
  const int p = precedence(n.op);
  const bool wrap = p < minPrec;
  if (wrap) out.push_back('(');
  switch (n.op) {
    case MathOp::Number: {
      char buf[40];
      const auto r = std::to_chars(buf, buf + sizeof buf, n.number);
      out.append(buf, r.ptr);
      break;
    }
    case MathOp::Variable:
      if (names.letters != nullptr && !(*names.letters)[n.letter].empty()) out += (*names.letters)[n.letter];
      else out.push_back(static_cast<char>((n.lower ? 'a' : 'A') + n.letter));  // BR21.C: as typed
      break;
    case MathOp::Constant: out += n.fn; break;
    case MathOp::Neg:
      out.push_back('-');
      print(e, n.args[0], 6, out);
      break;
    case MathOp::Not:
      out += "not ";
      print(e, n.args[0], 6, out);
      break;
    case MathOp::Pow:
      print(e, n.args[0], 8, out);
      out += " ^ ";
      print(e, n.args[1], 6, out);
      break;
    case MathOp::Output:
      if (names.output.empty()) out.push_back('y');
      else out += names.output;
      break;
    case MathOp::Delay: {  // MX.10: the index form; brackets unless a letter or y
      const MathOp x = e.nodes[static_cast<size_t>(n.args[0])].op;
      const bool bare = x == MathOp::Variable || x == MathOp::Output;
      if (!bare) out.push_back('(');
      print(e, n.args[0], 0, out);
      if (!bare) out.push_back(')');
      out += "[-" + std::to_string(static_cast<uint32_t>(n.number)) + "]";
      break;
    }
    case MathOp::Call:
      out += n.fn;
      out.push_back('(');
      for (size_t a = 0; a < n.args.size(); ++a) {
        if (a > 0) out += ", ";
        print(e, n.args[a], 0, out);
      }
      out.push_back(')');
      break;
    default:
      print(e, n.args[0], p, out);
      out.push_back(' ');
      out += symbol(n.op);
      out.push_back(' ');
      print(e, n.args[1], p + 1, out);
      break;
  }
  if (wrap) out.push_back(')');
}

// ---- reference --------------------------------------------------------------------------------------------------------
// Whether node `i` reads no input: no variable and no Tolerance (== / !=) below it.
// MX.16: sr / nyquist are no constants here (their value is the rate where the module runs: nothing folds across them)
// unless `rateToo` — the splitter's view: a part of the text that reads no input stays in its module as written.
std::vector<char> constantNodes(const MathExpr& e, bool rateToo = false) {
  std::vector<char> c(e.nodes.size(), 0);
  for (size_t i = 0; i < e.nodes.size(); ++i) {  // (operands come before their users)
    const MathNode& n = e.nodes[i];
    bool k = n.op != MathOp::Variable && n.op != MathOp::Eq && n.op != MathOp::Ne && n.op != MathOp::Delay && n.op != MathOp::Output;
    if (!rateToo && rateScale(n) != 0.0) k = false;
    for (const int32_t a : n.args) k = k && c[static_cast<size_t>(a)] != 0;
    c[i] = k ? 1 : 0;
  }
  return c;
}

double softClipOf(double x) noexcept {
  const double c = std::clamp(x, -1.0, 1.0), d = x - c;
  return c + d / (1.0 + std::fabs(d));
}
double divOf(double a, double b) noexcept { return std::fabs(b) < kDivEps ? 0.0 : a / b; }
double modOf(double a, double b) noexcept {
  if (b == 0.0) return a;
  const double r = a - b * std::floor(a / b);
  if (static_cast<float>(r) == static_cast<float>(b)) return 0.0;  // the atom's rule: the same point of the period
  return std::clamp(r, std::min(b, 0.0), std::max(b, 0.0));
}
double signedPow(double a, double b) noexcept {
  return a == 0.0 ? 0.0 : (a < 0.0 ? -1.0 : 1.0) * std::min(std::pow(std::fabs(a), b), kFloatMax);
}
double intPow(double a, int64_t n) noexcept {
  if (n < 0) return divOf(1.0, intPow(a, -n));
  if (n <= kMathMaxMulPower) return std::pow(a, static_cast<double>(n));
  const double m = std::min(std::pow(std::fabs(a), static_cast<double>(n)), kFloatMax);
  return (n % 2 != 0 && a < 0.0) ? -m : m;
}
std::optional<int64_t> wholeNumber(double v) noexcept {
  if (!std::isfinite(v) || std::fabs(v) > 1e9 || v != std::floor(v)) return std::nullopt;
  return static_cast<int64_t>(v);
}

struct Eval {
  const MathExpr& e;
  const std::array<double, kMathLetters>& values;
  double tol;
  std::span<const char> constant;
  // MX.15 (mathExprNodeValue, MathExprSimulator::run): every node but `top` reads its value here (null: worked out, a delay
  // and y reading 0, the first sample).
  const double* known = nullptr;
  int32_t top = -1;

  double pow(int32_t base, int32_t exponent) const {
    const double a = at(base);
    if (constant[static_cast<size_t>(exponent)] != 0)
      if (const std::optional<int64_t> n = wholeNumber(at(exponent))) return intPow(a, *n);
    return signedPow(a, at(exponent));
  }
  double at(int32_t i) const {
    if (known != nullptr && i != top) return known[i];
    const MathNode& n = e.nodes[static_cast<size_t>(i)];
    auto arg = [&](size_t k) { return at(n.args[k]); };
    auto gate = [](bool b) { return b ? 1.0 : 0.0; };
    auto truth = [&](size_t k) { return arg(k) > 0.0; };
    switch (n.op) {
      case MathOp::Number: return n.number;
      case MathOp::Variable: return values[n.letter];
      case MathOp::Constant: return rateScale(n) != 0.0 ? e.rate * rateScale(n) : n.number;
      case MathOp::Neg: return -arg(0);
      case MathOp::Not: return gate(!truth(0));
      case MathOp::Add: return arg(0) + arg(1);
      case MathOp::Sub: return arg(0) - arg(1);
      case MathOp::Mul: return arg(0) * arg(1);
      case MathOp::Div: return divOf(arg(0), arg(1));
      case MathOp::Mod: return modOf(arg(0), arg(1));
      case MathOp::Pow: return pow(n.args[0], n.args[1]);
      case MathOp::Lt: return gate(arg(0) < arg(1));
      case MathOp::Gt: return gate(arg(0) > arg(1));
      case MathOp::Le: return gate(arg(0) <= arg(1));
      case MathOp::Ge: return gate(arg(0) >= arg(1));
      case MathOp::Eq: return gate(std::fabs(arg(0) - arg(1)) <= tol);
      case MathOp::Ne: return gate(std::fabs(arg(0) - arg(1)) > tol);
      case MathOp::And: return gate(truth(0) && truth(1));
      case MathOp::Or: return gate(truth(0) || truth(1));
      case MathOp::Xor: return gate(truth(0) != truth(1));
      case MathOp::Delay:
      case MathOp::Output: return 0.0;
      case MathOp::Call: break;
    }
    const std::string_view f = n.fn;
    if (f == "sin") return std::sin(arg(0));
    if (f == "cos") return std::cos(arg(0));
    if (f == "tan") return std::tan(arg(0));
    if (f == "tanh") return std::tanh(arg(0));
    if (f == "exp") return std::exp(std::min(arg(0), kMathExpCap));
    if (f == "log" || f == "ln" || f == "log2" || f == "log10") {
      const double x = arg(0);
      if (x <= 0.0) return 0.0;
      return f == "log2" ? std::log2(x) : f == "log10" ? std::log10(x) : std::log(x);
    }
    if (f == "exp2") return std::exp(std::min(arg(0) * std::numbers::ln2, kMathExpCap));
    if (f == "sinh") return std::sinh(std::clamp(arg(0), -kMathSinhCap, kMathSinhCap));
    if (f == "cosh") return std::cosh(std::clamp(arg(0), -kMathSinhCap, kMathSinhCap));
    if (f == "asin") return std::asin(std::clamp(arg(0), -1.0, 1.0));
    if (f == "acos") return std::acos(std::clamp(arg(0), -1.0, 1.0));
    if (f == "atan") return std::atan(arg(0));
    if (f == "trunc") return std::trunc(arg(0));
    if (f == "cbrt") return std::cbrt(arg(0));
    if (f == "sqrt") return std::sqrt(std::max(arg(0), 0.0));
    if (f == "abs") return std::fabs(arg(0));
    if (f == "sign") {
      const double x = arg(0);
      return x > 0.0 ? 1.0 : x < 0.0 ? -1.0 : 0.0;
    }
    if (f == "floor") return std::floor(arg(0));
    if (f == "ceil") return -std::floor(-arg(0));
    if (f == "round") return std::floor(arg(0) + 0.5);
    if (f == "frac") {
      const double x = arg(0);
      return x - std::floor(x);
    }
    if (f == "softclip") return softClipOf(arg(0));
    if (f == "db") return std::pow(10.0, std::min(arg(0), kMathDbCap) / 20.0);
    if (f == "todb") return 20.0 * std::log10(std::max(std::fabs(arg(0)), kMathToDbFloor));
    if (f == "min" || f == "max") {
      double r = arg(0);
      for (size_t k = 1; k < n.args.size(); ++k) r = f == "min" ? std::min(r, arg(k)) : std::max(r, arg(k));
      return r;
    }
    if (f == "mod") return modOf(arg(0), arg(1));
    if (f == "pow") return pow(n.args[0], n.args[1]);
    if (f == "atan2") return std::atan2(arg(0), arg(1));
    if (f == "hypot") {
      const double a = arg(0), b = arg(1);
      return std::sqrt(a * a + b * b);
    }
    if (f == "avg") return (arg(0) + arg(1)) / 2.0;
    if (f == "absdiff") return std::fabs(arg(0) - arg(1));
    if (f == "wrap" || f == "fold") {
      const double a = arg(0), m = std::fabs(arg(1));
      auto frac = [](double x) { return x - std::floor(x); };
      if (m == 0.0) return 0.0;
      if (f == "wrap") return frac((a + m) / (2.0 * m)) * 2.0 * m - m;
      return m - std::fabs(4.0 * m * frac((a + m) / (4.0 * m)) - 2.0 * m);
    }
    if (f == "clip") {
      if (n.args.size() == 2) {
        const double m = std::fabs(arg(1));
        return std::clamp(arg(0), -m, m);
      }
      return std::min(std::max(arg(0), arg(1)), arg(2));
    }
    if (f == "lerp") {
      const double a = arg(0);
      return a + (arg(1) - a) * arg(2);
    }
    if (f == "if") return truth(0) ? arg(1) : arg(2);
    if (f == "nand") return gate(!(truth(0) && truth(1)));
    if (f == "nor") return gate(!(truth(0) || truth(1)));
    if (f == "xnor") return gate(truth(0) == truth(1));
    return 0.0;
  }
};

// ---- compiler ---------------------------------------------------------------------------------------------------------
struct Ports {
  std::string_view atom;
  std::array<std::string_view, 3> ports;
};
constexpr Ports kPorts[] = {
    {"add", {"a", "b"}},   {"sub", {"a", "b"}},  {"mul", {"a", "b"}},  {"div", {"a", "b"}},   {"mod", {"a", "b"}},
    {"min", {"a", "b"}},   {"max", {"a", "b"}},  {"pow", {"a", "b"}},  {"lt", {"a", "b"}},    {"le", {"a", "b"}},
    {"gt", {"a", "b"}},    {"ge", {"a", "b"}},   {"eq", {"a", "b"}},   {"ne", {"a", "b"}},    {"neg", {"x"}},
    {"abs", {"x"}},        {"sign", {"x"}},      {"floor", {"x"}},     {"frac", {"x"}},       {"tan", {"x"}},
    {"tanh", {"x"}},       {"exp", {"x"}},       {"log", {"x"}},       {"sqrt", {"x"}},       {"sin", {"x"}},
    {"clip", {"x", "lo", "hi"}},                 {"muladd", {"a", "b", "c"}},                 {"lerp", {"a", "b", "t"}},
    {"atan2", {"y", "x"}},                       {"mux", {"index", "in0", "in1"}},            {"db_to_gain", {"db"}},
    {"gain_to_db", {"gain"}},                    {"z1", {"x"}},
    {"delay_whole", {"x", "time"}},              {"sr", {}},  // MX.15: a delay module of n > 1 samples
};
const Ports& portsOf(std::string_view atom) noexcept {
  for (const Ports& p : kPorts)
    if (p.atom == atom) return p;
  return kPorts[0];
}
bool commutative(std::string_view a) noexcept { return a == "add" || a == "mul" || a == "min" || a == "max" || a == "eq" || a == "ne"; }
bool compareAtom(std::string_view a) noexcept { return a == "lt" || a == "le" || a == "gt" || a == "ge" || a == "eq" || a == "ne"; }

// An atom on constant inputs (its raw float semantics, in double; the guards are the smart constructors' below).
double foldAtom(std::string_view a, double x, double y, double z) noexcept {
  auto gate = [](bool b) { return b ? 1.0 : 0.0; };
  if (a == "add") return x + y;
  if (a == "sub") return x - y;
  if (a == "mul") return x * y;
  if (a == "div") return x / y;
  if (a == "mod") return modOf(x, y);
  if (a == "min") return std::min(x, y);
  if (a == "max") return std::max(x, y);
  if (a == "pow") return std::pow(x, y);
  if (a == "lt") return gate(x < y);
  if (a == "le") return gate(x <= y);
  if (a == "gt") return gate(x > y);
  if (a == "ge") return gate(x >= y);
  if (a == "eq") return gate(x == y);
  if (a == "ne") return gate(x != y);
  if (a == "neg") return -x;
  if (a == "abs") return std::fabs(x);
  if (a == "sign") return x > 0.0 ? 1.0 : x < 0.0 ? -1.0 : 0.0;
  if (a == "floor") return std::floor(x);
  if (a == "frac") return x - std::floor(x);
  if (a == "tan") return std::tan(x);
  if (a == "tanh") return std::tanh(x);
  if (a == "exp") return std::exp(x);
  if (a == "log") return std::log(x);
  if (a == "sqrt") return std::sqrt(x);
  if (a == "sin") return std::sin(x);
  if (a == "clip") return std::min(std::max(x, y), z);
  if (a == "muladd") return x * y + z;
  if (a == "lerp") return x + (y - x) * z;
  if (a == "atan2") return std::atan2(x, y);
  if (a == "mux") return x >= 1.0 ? z : y;
  if (a == "db_to_gain") return std::pow(10.0, x / 20.0);
  if (a == "gain_to_db") return 20.0 * std::log10(x);
  return 0.0;
}

struct Compiler {
  const MathExpr& e;
  std::vector<char> constant;
  std::vector<MathAtom> n;
  static constexpr double kNone = -std::numeric_limits<double>::infinity();

  using Kind = MathAtom::Kind;
  bool isC(int32_t i) const { return n[static_cast<size_t>(i)].kind == Kind::Constant; }
  double c(int32_t i) const { return n[static_cast<size_t>(i)].value; }
  bool isC(int32_t i, double v) const { return isC(i) && c(i) == v; }
  bool is(int32_t i, std::string_view atom) const {
    return n[static_cast<size_t>(i)].kind == Kind::Atom && n[static_cast<size_t>(i)].atom == atom;
  }
  int32_t in(int32_t i, size_t k) const { return n[static_cast<size_t>(i)].in[k]; }

  int32_t intern(const MathAtom& a) {
    for (size_t i = 0; i < n.size(); ++i) {
      const MathAtom& b = n[i];
      if (b.kind == a.kind && b.atom == a.atom && b.in == a.in && b.letter == a.letter &&
          (a.kind != Kind::Constant || b.value == a.value))
        return static_cast<int32_t>(i);
    }
    n.push_back(a);
    return static_cast<int32_t>(n.size() - 1);
  }
  int32_t cst(double v) {
    MathAtom a;
    a.kind = Kind::Constant;
    a.value = v == 0.0 ? 0.0 : v;  // (−0 is 0)
    return intern(a);
  }
  int32_t var(uint8_t letter) {
    MathAtom a;
    a.kind = Kind::Variable;
    a.letter = letter;
    return intern(a);
  }
  int32_t tolerance() {
    MathAtom a;
    a.kind = Kind::Tolerance;
    return intern(a);
  }
  // MX.16: the rate where the module runs (the `sr` atom: no inputs), × scale.
  int32_t rate(double scale) {
    MathAtom a;
    a.kind = Kind::Atom;
    a.atom = "sr";
    const int32_t sr = intern(a);
    return scale == 1.0 ? sr : at("mul", sr, cst(scale));
  }
  // The atom itself (constants folded, commutative operands in one order, shared with an equal one).
  int32_t at(std::string_view atom, int32_t x, int32_t y = -1, int32_t z = -1) {
    const bool allConst = isC(x) && (y < 0 || isC(y)) && (z < 0 || isC(z));
    if (allConst) return cst(foldAtom(atom, c(x), y < 0 ? 0.0 : c(y), z < 0 ? 0.0 : c(z)));
    if ((commutative(atom) || atom == "muladd") && (isC(x) || (!isC(y) && y < x))) std::swap(x, y);  // a constant second
    MathAtom a;
    a.kind = Kind::Atom;
    a.atom = atom;
    a.ports = portsOf(atom).ports;
    a.in = {x, y, z};
    a.gate = compareAtom(atom);
    return intern(a);
  }

  // A lower bound of node `i` for finite inputs (kNone: unknown).
  double lb(int32_t i) const {
    const MathAtom& a = n[static_cast<size_t>(i)];
    if (a.kind == Kind::Constant) return a.value;
    if (a.kind == Kind::SoftClip) return -2.0;
    if (a.kind != Kind::Atom) return kNone;
    if (a.atom == "sr") return 1.0;  // (a rate: no guard for a division by it)
    if (a.gate || a.atom == "abs" || a.atom == "sqrt" || a.atom == "frac" || a.atom == "exp" || a.atom == "db_to_gain") return 0.0;
    if (a.atom == "mul" && a.in[0] == a.in[1]) return 0.0;
    if (a.atom == "mul") {
      const double x = lb(a.in[0]), y = lb(a.in[1]);
      return x >= 0.0 && y >= 0.0 ? x * y : kNone;
    }
    if (a.atom == "add") return lb(a.in[0]) + lb(a.in[1]);
    if (a.atom == "muladd") {
      const double x = lb(a.in[0]), y = lb(a.in[1]);
      const double prod = a.in[0] == a.in[1] ? 0.0 : (x >= 0.0 && y >= 0.0 ? x * y : kNone);
      return prod + lb(a.in[2]);
    }
    if (a.atom == "max") return std::max(lb(a.in[0]), lb(a.in[1]));
    if (a.atom == "min") return std::min(lb(a.in[0]), lb(a.in[1]));
    if (a.atom == "clip") return std::min(lb(a.in[1]), lb(a.in[2]));
    if (a.atom == "mux") return std::min(lb(a.in[1]), lb(a.in[2]));
    if (a.atom == "sin" || a.atom == "tanh") return -1.0;
    return kNone;
  }

  // ---- arithmetic ----
  int32_t neg(int32_t x) {
    if (is(x, "neg")) return in(x, 0);
    if (is(x, "sub")) return at("sub", in(x, 1), in(x, 0));
    return at("neg", x);
  }
  int32_t mul(int32_t x, int32_t y) {
    if (isC(x)) std::swap(x, y);
    if (isC(y)) {
      if (isC(x)) return cst(c(x) * c(y));
      if (c(y) == 1.0) return x;
      if (c(y) == 0.0) return cst(0.0);
      if (c(y) == -1.0) return neg(x);
      if (is(x, "mul") && isC(in(x, 1))) return mul(in(x, 0), cst(c(in(x, 1)) * c(y)));  // (A·2)·3
      if (is(x, "neg")) return mul(in(x, 0), cst(-c(y)));
      if (is(x, "add") && isC(in(x, 1))) return at("muladd", in(x, 0), y, cst(c(in(x, 1)) * c(y)));  // (A + 1)·2
    }
    if (is(x, "neg") && is(y, "neg")) return at("mul", in(x, 0), in(y, 0));
    return at("mul", x, y);
  }
  int32_t add(int32_t x, int32_t y) {
    if (isC(x)) std::swap(x, y);
    if (isC(x) && isC(y)) return cst(c(x) + c(y));
    if (isC(y, 0.0)) return x;
    if (is(y, "neg")) return sub(x, in(y, 0));
    if (is(x, "neg")) return sub(y, in(x, 0));
    if (is(x, "mul")) return at("muladd", in(x, 0), in(x, 1), y);  // x·y + z: one fused atom
    if (is(y, "mul")) return at("muladd", in(y, 0), in(y, 1), x);
    return at("add", x, y);
  }
  int32_t sub(int32_t x, int32_t y) {
    if (x == y) return cst(0.0);
    if (isC(y)) return add(x, cst(-c(y)));
    if (isC(x, 0.0)) return neg(y);
    if (is(y, "neg")) return add(x, in(y, 0));
    if (is(y, "mul") && isC(in(y, 1))) return at("muladd", in(y, 0), cst(-c(in(y, 1))), x);  // x − k·y
    return at("sub", x, y);
  }
  // x / y with no guard (y is known not to be 0, or the caller's formula takes what a 0 gives).
  int32_t rawDiv(int32_t x, int32_t y) {
    if (isC(y) && c(y) != 0.0) return mul(x, cst(1.0 / c(y)));
    return at("div", x, y);
  }
  int32_t div(int32_t x, int32_t y) {  // |y| < 1e-9 → 0
    if (isC(y)) return std::fabs(c(y)) < kDivEps ? cst(0.0) : mul(x, cst(1.0 / c(y)));
    if (isC(x, 0.0)) return cst(0.0);
    if (lb(y) >= 2.0 * kDivEps) return at("div", x, y);
    const int32_t small = at("lt", abs(y), cst(kMathDivEpsilon));
    return at("mux", small, at("div", x, y), cst(0.0));
  }
  int32_t mod(int32_t x, int32_t y) {  // floored; y = 0 → x; an overflowed quotient clamped into [min(y, 0), max(y, 0)]
    if (isC(y, 0.0)) return x;
    if (isC(x) && isC(y)) return cst(modOf(c(x), c(y)));
    const int32_t zero = cst(0.0);
    const int32_t r = at("clip", at("mod", x, y), minOf(y, zero), maxOf(y, zero));
    if (isC(y)) return r;
    return at("mux", at("eq", y, zero), r, x);
  }
  int32_t abs(int32_t x) {
    if (is(x, "neg")) return abs(in(x, 0));
    if (!isC(x) && lb(x) >= 0.0) return x;
    return at("abs", x);
  }
  int32_t minOf(int32_t x, int32_t y) { return x == y ? x : at("min", x, y); }
  int32_t maxOf(int32_t x, int32_t y) { return x == y ? x : at("max", x, y); }
  int32_t capped(int32_t x) { return at("min", x, cst(kFloatMax)); }
  int32_t signedPow(int32_t x, int32_t y) {  // sign(x)·min(|x|^y, FLT_MAX)
    if (isC(x) && isC(y)) return cst(pq::doc::signedPow(c(x), c(y)));
    if (isC(x, 0.0)) return cst(0.0);
    if (lb(x) > 0.0) return capped(at("pow", x, y));
    return mul(at("sign", x), capped(at("pow", abs(x), y)));
  }
  int32_t intPow(int32_t x, int64_t k) {
    if (isC(x)) return cst(pq::doc::intPow(c(x), k));
    if (k < 0) return div(cst(1.0), intPow(x, -k));
    if (k == 0) return cst(1.0);
    if (k > kMathMaxMulPower) {
      if (k % 2 != 0) return signedPow(x, cst(static_cast<double>(k)));
      return capped(at("pow", abs(x), cst(static_cast<double>(k))));
    }
    int32_t result = -1, base = x;
    for (int64_t m = k; m != 0;) {  // square and multiply: x^8 is three multiplies
      if (m & 1) result = result < 0 ? base : at("mul", result, base);
      m >>= 1;
      if (m != 0) base = at("mul", base, base);
    }
    return result;
  }
  // MX.9: the two guards below are written so that a graph which knows more about x than this equation does (x is
  // another module's |y|, y² + 1 …) can drop them EXACTLY (pq/graph/optimise.h): the same value for every x, a NaN too.
  //   sqrt  max(0, x), the constant FIRST: the max atom is a > b ? a : b, so for x ≥ 0 (and for a NaN x) it is x itself
  //   log   mux(x ≤ 0, log x, 0): for x > 0 the comparison is false — as for a NaN x, which gives log's NaN
  // (For a NaN input the module gives NaN; the rules promise no NaN for FINITE inputs.)
  int32_t sqrt(int32_t x) {
    if (isC(x)) return cst(std::sqrt(std::max(c(x), 0.0)));
    if (lb(x) >= 0.0) return at("sqrt", x);
    MathAtom floor0;
    floor0.kind = Kind::Atom;
    floor0.atom = "max";
    floor0.ports = portsOf("max").ports;
    floor0.in = {cst(0.0), x, -1};
    return at("sqrt", intern(floor0));
  }
  int32_t log(int32_t x) {
    if (isC(x)) return cst(c(x) > 0.0 ? std::log(c(x)) : 0.0);
    if (lb(x) > 0.0) return at("log", x);
    return at("mux", at("le", x, cst(0.0)), at("log", x), cst(0.0));
  }
  int32_t softClip(int32_t x) {
    if (isC(x)) return cst(softClipOf(c(x)));
    MathAtom a;
    a.kind = Kind::SoftClip;
    a.in = {x, -1, -1};
    return intern(a);
  }

  // ---- truth ----
  // A gate that is true while x > 0.
  int32_t truth(int32_t x) {
    if (isC(x)) return cst(c(x) > 0.0 ? 1.0 : 0.0);
    if (n[static_cast<size_t>(x)].gate) return x;
    return at("gt", x, cst(0.0));
  }
  // A real that is > 0 exactly while x is true (x itself, or what a `y > 0` compares).
  int32_t carrier(int32_t x) const { return is(x, "gt") && isC(in(x, 1), 0.0) ? in(x, 0) : x; }
  int32_t logicNot(int32_t x) {
    if (isC(x)) return cst(c(x) > 0.0 ? 0.0 : 1.0);
    const MathAtom a = n[static_cast<size_t>(x)];
    if (a.gate) {
      const std::string_view flipped = a.atom == "lt" ? "ge" : a.atom == "ge" ? "lt" : a.atom == "le" ? "gt" : a.atom == "gt" ? "le" : a.atom == "eq" ? "ne" : "eq";
      return at(flipped, a.in[0], a.in[1]);
    }
    return at("le", x, cst(0.0));
  }
  int32_t logicAnd(int32_t x, int32_t y, bool negate) {
    if (isC(x)) std::swap(x, y);
    int32_t r;
    if (isC(y)) r = c(y) > 0.0 ? truth(x) : cst(0.0);
    else r = at("gt", minOf(carrier(x), carrier(y)), cst(0.0));
    return negate ? logicNot(r) : r;
  }
  int32_t logicOr(int32_t x, int32_t y, bool negate) {
    if (isC(x)) std::swap(x, y);
    int32_t r;
    if (isC(y)) r = c(y) > 0.0 ? cst(1.0) : truth(x);
    else r = at("gt", maxOf(carrier(x), carrier(y)), cst(0.0));
    return negate ? logicNot(r) : r;
  }
  int32_t logicXor(int32_t x, int32_t y, bool negate) {
    if (isC(x)) std::swap(x, y);
    if (isC(y)) return (c(y) > 0.0) != negate ? logicNot(x) : truth(x);
    return at(negate ? "eq" : "ne", truth(x), truth(y));
  }

  int32_t pow(int32_t base, int32_t exponent) {
    if (constant[static_cast<size_t>(exponent)] != 0) {
      const std::array<double, kMathLetters> none{};
      if (const std::optional<int64_t> k = wholeNumber(Eval{e, none, 0.0, constant}.at(exponent))) return intPow(node(base), *k);
    }
    return signedPow(node(base), node(exponent));
  }

  int32_t node(int32_t i) {
    const MathNode& m = e.nodes[static_cast<size_t>(i)];
    if (constant[static_cast<size_t>(i)] != 0) {
      const std::array<double, kMathLetters> none{};
      return cst(Eval{e, none, 0.0, constant}.at(i));
    }
    auto arg = [&](size_t k) { return node(m.args[k]); };
    auto compare = [&](std::string_view atom) {
      const int32_t x = arg(0), y = arg(1);
      return at(atom, x, y);
    };
    switch (m.op) {
      case MathOp::Number: return cst(m.number);
      case MathOp::Constant: return rateScale(m) != 0.0 ? rate(rateScale(m)) : cst(m.number);
      case MathOp::Variable: return var(m.letter);
      case MathOp::Neg: return neg(arg(0));
      case MathOp::Not: return logicNot(arg(0));
      case MathOp::Add: { const int32_t x = arg(0), y = arg(1); return add(x, y); }
      case MathOp::Sub: { const int32_t x = arg(0), y = arg(1); return sub(x, y); }
      case MathOp::Mul: { const int32_t x = arg(0), y = arg(1); return mul(x, y); }
      case MathOp::Div: { const int32_t x = arg(0), y = arg(1); return div(x, y); }
      case MathOp::Mod: { const int32_t x = arg(0), y = arg(1); return mod(x, y); }
      case MathOp::Pow: return pow(m.args[0], m.args[1]);
      case MathOp::Lt: return compare("lt");
      case MathOp::Gt: return compare("gt");
      case MathOp::Le: return compare("le");
      case MathOp::Ge: return compare("ge");
      case MathOp::Eq:
      case MathOp::Ne: {  // |a − b| ≤ Tolerance (==), > (!=)
        const int32_t x = arg(0), y = arg(1);
        return at(m.op == MathOp::Eq ? "le" : "gt", abs(sub(x, y)), tolerance());
      }
      case MathOp::And: { const int32_t x = arg(0), y = arg(1); return logicAnd(x, y, false); }
      case MathOp::Or: { const int32_t x = arg(0), y = arg(1); return logicOr(x, y, false); }
      case MathOp::Xor: { const int32_t x = arg(0), y = arg(1); return logicXor(x, y, false); }
      case MathOp::Delay: {  // (never folded: a delayed constant is 0 at first)
        // MX.15: one sample is a z1 (no ring: cheaper, tests/dsp bench); n samples one `delay_whole` read n samples back:
        // its time n / sr seconds (the compiler multiplies a time by the module's rate, oversampling counted, and folds
        // it: exactly n after the read's rounding), its ring sized by that constant time (no `max`: pq/graph
        // schedule.cpp maxDelayFramesOf).
        const int32_t x = arg(0);
        MathAtom a;
        a.kind = Kind::Atom;
        if (m.number == 1.0) {
          a.atom = "z1";
          a.ports = portsOf("z1").ports;
          a.in = {x, -1, -1};
          return intern(a);
        }
        MathAtom rate;
        rate.kind = Kind::Atom;
        rate.atom = "sr";
        const int32_t seconds = at("div", cst(m.number), intern(rate));
        a.atom = "delay_whole";
        a.ports = portsOf("delay_whole").ports;
        a.in = {x, seconds, -1};
        return intern(a);
      }
      case MathOp::Output: {
        MathAtom a;
        a.kind = Kind::Output;
        return intern(a);
      }
      case MathOp::Call: break;
    }
    const std::string_view f = m.fn;
    if (f == "pow") return pow(m.args[0], m.args[1]);
    std::vector<int32_t> a;
    for (size_t k = 0; k < m.args.size(); ++k) a.push_back(arg(k));
    if (f == "sin" || f == "tan" || f == "tanh" || f == "sign" || f == "floor" || f == "frac") return at(f, a[0]);
    if (f == "cos") return at("sin", add(a[0], cst(std::numbers::pi / 2.0)));
    if (f == "exp") return at("exp", minOf(a[0], cst(kMathExpCap)));
    if (f == "log" || f == "ln") return log(a[0]);
    if (f == "log2") return mul(log(a[0]), cst(1.0 / std::numbers::ln2));
    if (f == "log10") return mul(log(a[0]), cst(1.0 / std::numbers::ln10));
    if (f == "exp2") return at("exp", minOf(mul(a[0], cst(std::numbers::ln2)), cst(kMathExpCap)));
    if (f == "sinh" || f == "cosh") {  // (t ∓ 1/t) / 2, t = e^x: one exp; x within ±87 so t and 1/t are normal floats
      const int32_t t = at("exp", at("clip", a[0], cst(-kMathSinhCap), cst(kMathSinhCap)));
      const int32_t r = at("div", cst(1.0), t);
      return mul(at(f == "sinh" ? "sub" : "add", t, r), cst(0.5));
    }
    if (f == "asin" || f == "acos") {  // atan2 against sqrt((1 − c)(1 + c)), c = x clipped to ±1 (no cancellation near ±1)
      const int32_t x = at("clip", a[0], cst(-1.0), cst(1.0));
      const int32_t s = at("sqrt", at("mul", at("sub", cst(1.0), x), at("add", x, cst(1.0))));
      return f == "asin" ? at("atan2", x, s) : at("atan2", s, x);
    }
    if (f == "atan") return at("atan2", a[0], cst(1.0));
    if (f == "trunc") return mul(at("sign", a[0]), at("floor", abs(a[0])));
    if (f == "cbrt") return mul(at("sign", a[0]), at("pow", abs(a[0]), cst(1.0 / 3.0)));
    if (f == "sqrt") return sqrt(a[0]);
    if (f == "abs") return abs(a[0]);
    if (f == "ceil") return neg(at("floor", neg(a[0])));
    if (f == "round") return at("floor", add(a[0], cst(0.5)));
    if (f == "softclip") return softClip(a[0]);
    if (f == "db") return at("db_to_gain", minOf(a[0], cst(kMathDbCap)));
    if (f == "todb") return at("gain_to_db", maxOf(abs(a[0]), cst(kMathToDbFloor)));
    if (f == "min" || f == "max") {
      int32_t r = a[0];
      for (size_t k = 1; k < a.size(); ++k) r = f == "min" ? minOf(r, a[k]) : maxOf(r, a[k]);
      return r;
    }
    if (f == "mod") return mod(a[0], a[1]);
    if (f == "atan2") return at("atan2", a[0], a[1]);
    if (f == "hypot") return sqrt(add(mul(a[0], a[0]), mul(a[1], a[1])));
    if (f == "avg") return at("lerp", a[0], a[1], cst(0.5));
    if (f == "absdiff") return abs(sub(a[0], a[1]));
    if (f == "wrap" || f == "fold") {
      const int32_t m2 = abs(a[1]);
      if (isC(m2, 0.0)) return cst(0.0);
      if (f == "wrap") {  // frac((a + m) / 2m)·2m − m
        const int32_t d = isC(m2) ? cst(2.0 * c(m2)) : at("add", m2, m2);
        const int32_t fr = at("frac", rawDiv(add(a[0], m2), d));
        return at("muladd", fr, d, neg(m2));
      }
      const int32_t d = mul(m2, cst(4.0));  // m − |4m·frac((a + m) / 4m) − 2m|
      const int32_t fr = at("frac", rawDiv(add(a[0], m2), d));
      const int32_t t = at("muladd", fr, d, mul(m2, cst(-2.0)));
      return sub(m2, at("abs", t));
    }
    if (f == "clip") {
      if (a.size() == 2) {
        const int32_t m2 = abs(a[1]);
        if (isC(m2, 0.0)) return cst(0.0);
        return at("clip", a[0], neg(m2), m2);
      }
      return at("clip", a[0], a[1], a[2]);
    }
    if (f == "lerp") {
      if (isC(a[2], 0.0)) return a[0];
      return at("lerp", a[0], a[1], a[2]);
    }
    if (f == "if") {
      if (isC(a[0])) return c(a[0]) > 0.0 ? a[1] : a[2];
      if (a[1] == a[2]) return a[1];
      return at("mux", truth(a[0]), a[2], a[1]);
    }
    if (f == "nand") return logicAnd(a[0], a[1], true);
    if (f == "nor") return logicOr(a[0], a[1], true);
    if (f == "xnor") return logicXor(a[0], a[1], true);
    return cst(0.0);
  }
};

}  // namespace

// ---- MX.9: one module per operation (math_expr.h) ---------------------------------------------------------------------
namespace {

// Copies the tree under node `i` of `src` into `dst` (operands first); a letter l becomes node letters[l] of dst when
// `letters` is given. `made` (by node of src, −1: not yet): a node shared in src is copied once and shared in dst.
int32_t copyTree(MathExpr& dst, const MathExpr& src, int32_t i, const std::array<int32_t, kMathLetters>* letters,
                 std::vector<int32_t>* made = nullptr) {
  const MathNode& n = src.nodes[static_cast<size_t>(i)];
  if (n.op == MathOp::Variable && letters != nullptr) return (*letters)[n.letter];
  if (made != nullptr && (*made)[static_cast<size_t>(i)] >= 0) return (*made)[static_cast<size_t>(i)];
  const auto added = [&](MathNode c) {
    dst.nodes.push_back(std::move(c));
    const int32_t at = static_cast<int32_t>(dst.nodes.size() - 1);
    if (made != nullptr) (*made)[static_cast<size_t>(i)] = at;
    return at;
  };
  if (n.op == MathOp::Delay) {  // MX.10: a delay of a delay is one delay of the sum (a new node: the inner may be shared)
    const int32_t x = copyTree(dst, src, n.args[0], letters, made);
    const MathNode& in = dst.nodes[static_cast<size_t>(x)];
    MathNode c;
    c.op = MathOp::Delay;
    c.number = n.number + (in.op == MathOp::Delay ? in.number : 0.0);
    c.args = {in.op == MathOp::Delay ? in.args[0] : x};
    return added(std::move(c));
  }
  MathNode c;
  c.op = n.op;
  c.number = n.number;
  c.letter = n.letter;
  c.fn = n.fn;
  c.args.reserve(n.args.size());
  for (const int32_t a : n.args) c.args.push_back(copyTree(dst, src, a, letters, made));
  return added(std::move(c));
}

struct Splitter {
  const MathExpr& e;
  std::vector<char> constant;
  MathModules out;
  uint32_t lower = 0;             // BR22.C: the letters `e` types lower case
  std::vector<std::string> keys;  // by module: its equation's text and what its letters read

  struct Ref {
    enum class Kind : uint8_t { Constant, Letter, Module, Output } kind = Kind::Constant;
    int32_t at = 0;  // Constant: the node of `e`; Letter: the letter; Module: its index
    bool input() const noexcept { return kind != Kind::Constant; }
    MathOperand operand() const noexcept {
      if (kind == Kind::Output) return {false, 0, true};
      return {kind == Kind::Module, static_cast<uint32_t>(at)};
    }
  };

  Ref ref(int32_t i) {
    if (constant[static_cast<size_t>(i)] != 0) return {Ref::Kind::Constant, i};
    const MathNode& n = e.nodes[static_cast<size_t>(i)];
    if (n.op == MathOp::Variable) return {Ref::Kind::Letter, n.letter};
    if (n.op == MathOp::Output) return {Ref::Kind::Output, 0};
    std::vector<Ref> args;
    args.reserve(n.args.size());
    for (const int32_t a : n.args) args.push_back(ref(a));
    return module(n, std::move(args));
  }

  // How many different inputs the first `count` operands are.
  static size_t inputsOf(const std::vector<Ref>& args, size_t count) {
    std::vector<MathOperand> seen;
    for (size_t k = 0; k < count; ++k)
      if (args[k].input() && std::find(seen.begin(), seen.end(), args[k].operand()) == seen.end()) seen.push_back(args[k].operand());
    return seen.size();
  }

  // The module of operation `proto` (its op / function) on `args`.
  Ref module(const MathNode& proto, std::vector<Ref> args) {
    constexpr size_t kMost = kMathLetters - 1;  // (25 letters: no E)
    if (inputsOf(args, args.size()) > kMost) {  // min / max of more operands than letters: nested
      size_t head = 2;
      while (head < args.size() && inputsOf(args, head + 1) <= kMost) ++head;
      std::vector<Ref> rest{module(proto, std::vector<Ref>(args.begin(), args.begin() + static_cast<std::ptrdiff_t>(head)))};
      rest.insert(rest.end(), args.begin() + static_cast<std::ptrdiff_t>(head), args.end());
      return module(proto, std::move(rest));
    }
    MathModule m;
    MathNode op;
    op.op = proto.op;
    op.fn = proto.fn;
    op.number = proto.number;  // (a Delay's samples)
    // BR22.C: an input of the equation keeps its letter; another module's result takes the first one the
    // equation does not use (a, b, c, d, f …), so that no inner letter names an input it is not.
    for (const Ref& a : args)
      if (a.input() && std::find(m.inputs.begin(), m.inputs.end(), a.operand()) == m.inputs.end()) m.inputs.push_back(a.operand());
    uint32_t taken = 0;
    for (const MathOperand& in : m.inputs)
      if (!in.module && !in.output) taken |= 1u << in.index;
    const auto first = [](uint32_t used) {
      uint32_t k = 0;
      while (k < kMathLetters - 1 && (used >> mathOperandLetter(k) & 1u) != 0) ++k;
      return k;
    };
    for (const MathOperand& in : m.inputs) {
      uint32_t letter = in.index;
      if (in.module || in.output) {
        uint32_t k = first(taken | e.variables);
        if (k == kMathLetters - 1) k = first(taken);  // (every letter in use: one this module does not read)
        letter = mathOperandLetter(k);
        taken |= 1u << letter;
      }
      m.letters.push_back(letter);
    }
    for (const Ref& a : args) {
      if (!a.input()) {
        op.args.push_back(copyTree(m.equation, e, a.at, nullptr));
        continue;
      }
      const size_t k = static_cast<size_t>(std::find(m.inputs.begin(), m.inputs.end(), a.operand()) - m.inputs.begin());
      const int32_t v = mathExprAddVariable(m.equation, m.letters[k]);
      m.equation.nodes[static_cast<size_t>(v)].lower = m.inputs[k].module || m.inputs[k].output ? lower != 0 : (lower >> m.letters[k] & 1u) != 0;
      op.args.push_back(v);
    }
    m.equation.nodes.push_back(std::move(op));
    mathExprSetRoot(m.equation, static_cast<int32_t>(m.equation.nodes.size() - 1));
    std::string key = mathExprText(m.equation);
    for (const MathOperand& in : m.inputs) key += in.output ? std::string("|y") : (in.module ? "|m" : "|l") + std::to_string(in.index);
    for (size_t i = 0; i < keys.size(); ++i)
      if (keys[i] == key) return {Ref::Kind::Module, static_cast<int32_t>(i)};
    keys.push_back(std::move(key));
    out.nodes.push_back(std::move(m));
    return {Ref::Kind::Module, static_cast<int32_t>(out.nodes.size() - 1)};
  }
};

}  // namespace

MathModules mathExprModules(const MathExpr& e) {
  if (e.root < 0) return {};
  uint32_t lower = 0;
  for (const MathNode& n : e.nodes)
    if (n.op == MathOp::Variable && n.lower) lower |= 1u << n.letter;
  Splitter s{e, constantNodes(e, true), {}, lower, {}};
  (void)s.ref(e.root);  // (the root's module is made last: no tree is equal to one that holds it)
  return std::move(s.out);
}

int32_t mathExprAddNumber(MathExpr& dst, double v) {
  MathNode n;
  n.op = MathOp::Number;
  n.number = std::fabs(v);
  dst.nodes.push_back(std::move(n));
  int32_t at = static_cast<int32_t>(dst.nodes.size() - 1);
  if (v < 0.0) {
    MathNode neg;
    neg.op = MathOp::Neg;
    neg.args = {at};
    dst.nodes.push_back(std::move(neg));
    ++at;
  }
  return at;
}

int32_t mathExprAddVariable(MathExpr& dst, uint32_t letter) {
  MathNode n;
  n.op = MathOp::Variable;
  n.letter = static_cast<uint8_t>(letter);
  dst.nodes.push_back(std::move(n));
  return static_cast<int32_t>(dst.nodes.size() - 1);
}

int32_t mathExprAddSum(MathExpr& dst, int32_t a, int32_t b) {
  MathNode n;
  n.op = MathOp::Add;
  n.args = {a, b};
  dst.nodes.push_back(std::move(n));
  return static_cast<int32_t>(dst.nodes.size() - 1);
}

int32_t mathExprAddCopy(MathExpr& dst, const MathExpr& src, const std::array<int32_t, kMathLetters>& letters) {
  if (src.root < 0) return -1;
  std::vector<int32_t> made(src.nodes.size(), -1);
  return copyTree(dst, src, src.root, &letters, &made);
}

int32_t mathExprAddDelay(MathExpr& dst, int32_t x, uint32_t samples) {
  const MathNode& in = dst.nodes[static_cast<size_t>(x)];
  MathNode c;
  c.op = MathOp::Delay;
  c.number = static_cast<double>(samples) + (in.op == MathOp::Delay ? in.number : 0.0);
  c.args = {in.op == MathOp::Delay ? in.args[0] : x};
  dst.nodes.push_back(std::move(c));
  return static_cast<int32_t>(dst.nodes.size() - 1);
}

int32_t mathExprAddOutput(MathExpr& dst) {
  MathNode n;
  n.op = MathOp::Output;
  dst.nodes.push_back(std::move(n));
  return static_cast<int32_t>(dst.nodes.size() - 1);
}

void mathExprSetRoot(MathExpr& e, int32_t root) {
  e.root = root;
  e.variables = 0;
  e.tolerance = false;
  e.gate = false;
  e.delays = false;
  e.feedback = false;
  if (root < 0) return;
  std::vector<char> used(e.nodes.size(), 0);
  used[static_cast<size_t>(root)] = 1;
  for (size_t i = static_cast<size_t>(root) + 1; i-- > 0;) {  // (operands come before their users)
    if (used[i] == 0) continue;
    const MathNode& n = e.nodes[i];
    if (n.op == MathOp::Variable) e.variables |= 1u << n.letter;
    if (n.op == MathOp::Eq || n.op == MathOp::Ne) e.tolerance = true;
    if (n.op == MathOp::Delay) e.delays = true;
    if (n.op == MathOp::Output) e.feedback = true;
    for (const int32_t a : n.args) used[static_cast<size_t>(a)] = 1;
  }
  e.gate = gateNode(e.nodes[static_cast<size_t>(root)]);
}

bool mathExprFeedbackDelayed(const MathExpr& e) {
  if (!e.feedback || e.root < 0) return true;
  // Whether each node is reached from the root without passing a delay (users before operands: walk down by index).
  std::vector<char> direct(e.nodes.size(), 0);
  direct[static_cast<size_t>(e.root)] = 1;
  for (size_t i = static_cast<size_t>(e.root) + 1; i-- > 0;) {
    if (direct[i] == 0) continue;
    const MathNode& n = e.nodes[i];
    if (n.op == MathOp::Output) return false;
    if (n.op == MathOp::Delay) continue;
    for (const int32_t a : n.args) direct[static_cast<size_t>(a)] = 1;
  }
  return true;
}

// ---- MX.10: the reference with state ------------------------------------------------------------------------------
MathExprSimulator::MathExprSimulator(MathExpr e) : e_(std::move(e)) {
  if (e_.root < 0) return;
  constant_ = constantNodes(e_);
  std::vector<char> used(e_.nodes.size(), 0);
  used[static_cast<size_t>(e_.root)] = 1;
  for (size_t i = static_cast<size_t>(e_.root) + 1; i-- > 0;) {
    if (used[i] == 0) continue;
    order_.push_back(static_cast<int32_t>(i));
    if (e_.nodes[i].op == MathOp::Delay) delayNodes_.push_back(static_cast<int32_t>(i));
    for (const int32_t a : e_.nodes[i].args) used[static_cast<size_t>(a)] = 1;
  }
  std::reverse(order_.begin(), order_.end());
  v_.assign(e_.nodes.size(), 0.0);
  history_.resize(e_.nodes.size());
  at_.assign(e_.nodes.size(), 0);
  now_.assign(e_.nodes.size(), 0.0);
  for (const int32_t i : delayNodes_) history_[static_cast<size_t>(i)].assign(static_cast<size_t>(e_.nodes[static_cast<size_t>(i)].number), 0.0);
}

void MathExprSimulator::reset() {
  for (std::vector<double>& h : history_) std::fill(h.begin(), h.end(), 0.0);
  std::fill(at_.begin(), at_.end(), 0u);
}

double MathExprSimulator::step(const std::array<double, kMathLetters>& values, double tolerance) {
  const double out = eval(values, tolerance);
  commit(values, tolerance);
  return out;
}

void MathExprSimulator::run(const std::array<double, kMathLetters>& values, double tolerance, double y) {
  Eval ev{e_, values, tolerance, constant_, v_.data(), -1};
  for (const int32_t i : order_) {
    const size_t k = static_cast<size_t>(i);
    const MathOp op = e_.nodes[k].op;
    ev.top = i;
    v_[k] = op == MathOp::Delay ? now_[k] : op == MathOp::Output ? y : ev.at(i);
  }
}

double MathExprSimulator::eval(const std::array<double, kMathLetters>& values, double tolerance) {
  if (e_.root < 0) return out_ = 0.0;
  for (const int32_t i : delayNodes_) now_[static_cast<size_t>(i)] = history_[static_cast<size_t>(i)][at_[static_cast<size_t>(i)]];
  run(values, tolerance, 0.0);  // (y is read only under a delay: not here)
  return out_ = v_[static_cast<size_t>(e_.root)];
}

void MathExprSimulator::commit(const std::array<double, kMathLetters>& values, double tolerance) {
  if (delayNodes_.empty()) return;
  run(values, tolerance, out_);
  // Every delay's operand this sample (y = this result), all read before any ring moves: a delay inside another's
  // operand gives its value of this sample.
  // (MX.12: the operands in a member: a step allocates nothing — the face's plot runs thousands of them)
  in_.resize(delayNodes_.size());
  for (size_t k = 0; k < delayNodes_.size(); ++k) in_[k] = v_[static_cast<size_t>(e_.nodes[static_cast<size_t>(delayNodes_[k])].args[0])];
  for (size_t k = 0; k < delayNodes_.size(); ++k) {
    const size_t i = static_cast<size_t>(delayNodes_[k]);
    history_[i][at_[i]] = in_[k];
    at_[i] = at_[i] + 1 == history_[i].size() ? 0u : at_[i] + 1;
  }
}

std::vector<char> mathExprConstantNodes(const MathExpr& e) { return constantNodes(e); }

double mathExprNodeValue(const MathExpr& e, int32_t i, std::span<const double> nodes, std::span<const char> constant,
                         const std::array<double, kMathLetters>& values, double tolerance) {
  const MathOp op = e.nodes[static_cast<size_t>(i)].op;
  if (op == MathOp::Delay || op == MathOp::Output) return nodes[static_cast<size_t>(i)];
  Eval ev{e, values, tolerance, constant, nodes.data(), i};
  return ev.at(i);
}

std::span<const MathTemplate> mathTemplates() noexcept { return kTemplates; }

std::vector<MathFunction> mathFunctions() { return {std::begin(kFunctions), std::end(kFunctions)}; }

namespace {
std::optional<MathExpr> parseTokens(std::vector<Token> toks, MathExprError* error);
}

std::optional<MathExpr> parseMathExpr(std::string_view text, MathExprError* error) {
  std::vector<Token> toks;
  MathExprError err;
  if (!tokenize(text, toks, err)) {
    if (error != nullptr) *error = std::move(err);
    return std::nullopt;
  }
  return parseTokens(std::move(toks), error);
}

namespace {
std::optional<MathExpr> parseTokens(std::vector<Token> toks, MathExprError* error) {
  Parser p;
  p.toks = std::move(toks);
  auto failed = [&](MathExprError e) -> std::optional<MathExpr> {
    if (error != nullptr) *error = std::move(e);
    return std::nullopt;
  };
  if (p.toks.front().kind == T::End) return failed({"the equation is empty", 0});
  const int32_t root = p.parseOr();
  if (p.failed) return failed(std::move(p.err));
  if (p.cur().kind != T::End) return failed({"unexpected " + p.describe(p.cur()), p.cur().offset});
  p.e.root = root;
  for (const MathNode& n : p.e.nodes) {
    if (n.op == MathOp::Eq || n.op == MathOp::Ne) p.e.tolerance = true;
    if (n.op == MathOp::Delay) p.e.delays = true;
    if (n.op == MathOp::Output) p.e.feedback = true;
  }
  p.e.gate = gateNode(p.e.nodes[static_cast<size_t>(root)]);
  if (p.e.feedback) {  // MX.10: every y under a delay (the parser's tree: each node has one user)
    std::vector<char> late(p.e.nodes.size(), 0);
    for (size_t i = p.e.nodes.size(); i-- > 0;) {
      const MathNode& n = p.e.nodes[i];
      for (const int32_t a : n.args) late[static_cast<size_t>(a)] = (late[i] != 0 || n.op == MathOp::Delay) ? 1 : 0;
    }
    for (const auto& [node, offset] : p.outputs)
      if (late[static_cast<size_t>(node)] == 0) return failed({"y needs a delay (y[-1])", offset});
  }
  return std::move(p.e);
}
}  // namespace

std::string mathExprText(const MathExpr& e) {
  std::string out;
  if (e.root >= 0) print(e, e.root, 0, out);
  return out;
}

size_t mathExprPrintedNodes(const MathExpr& e) {
  if (e.root < 0) return 0;
  constexpr size_t kMost = std::numeric_limits<size_t>::max() / 2;
  std::vector<size_t> n(static_cast<size_t>(e.root) + 1, 1);
  for (size_t i = 0; i < n.size(); ++i)  // (operands come before their users)
    for (const int32_t a : e.nodes[i].args) n[i] = std::min(kMost, n[i] + n[static_cast<size_t>(a)]);
  return n.back();
}

// ---- MX.18: a single operation ----------------------------------------------------------------------------------------

namespace {
// Whether the subtree at `i` reads an input (a letter, y, anything delayed).
bool readsInput(const MathExpr& e, int32_t i) {
  const MathNode& n = e.nodes[static_cast<size_t>(i)];
  if (n.op == MathOp::Variable || n.op == MathOp::Output || n.op == MathOp::Delay) return true;
  for (const int32_t a : n.args)
    if (readsInput(e, a)) return true;
  return false;
}
std::string_view singleOpGlyph(const MathNode& n) noexcept {
  switch (n.op) {
    case MathOp::Neg: return "neg";
    case MathOp::Not: return "not";
    case MathOp::Add: return "+";
    case MathOp::Sub: return "-";
    case MathOp::Mul: return "*";
    case MathOp::Div: return "/";
    case MathOp::Mod: return "mod";
    case MathOp::Pow: return "^";
    case MathOp::Lt: return "<";
    case MathOp::Gt: return ">";
    case MathOp::Le: return "<=";
    case MathOp::Ge: return ">=";
    case MathOp::Eq: return "==";
    case MathOp::Ne: return "!=";
    case MathOp::And: return "and";
    case MathOp::Or: return "or";
    case MathOp::Xor: return "xor";
    case MathOp::Call: return n.fn;
    case MathOp::Delay: return "z";
    case MathOp::Number:
    case MathOp::Variable:
    case MathOp::Constant:
    case MathOp::Output: break;
  }
  return {};
}
}  // namespace

std::optional<MathSingleOp> mathSingleOp(const MathExpr& e) {
  if (e.root < 0 || e.feedback) return std::nullopt;
  const MathNode& r = e.nodes[static_cast<size_t>(e.root)];
  MathSingleOp out;
  out.glyph = std::string(singleOpGlyph(r));
  if (out.glyph.empty() || r.args.empty()) return std::nullopt;
  if (r.op == MathOp::Delay) {
    if (r.args.size() != 1 || e.nodes[static_cast<size_t>(r.args[0])].op != MathOp::Variable) return std::nullopt;
    char n[32];
    std::snprintf(n, sizeof n, "-%.0f", r.number);
    out.after = n;
    out.inputs = 1;
    return out;
  }
  uint32_t letters = 0;
  bool seen = false;
  for (const int32_t a : r.args) {
    const MathNode& n = e.nodes[static_cast<size_t>(a)];
    if (n.op == MathOp::Variable) {
      letters |= 1u << n.letter;
      seen = true;
      continue;
    }
    if (readsInput(e, a)) return std::nullopt;  // an operation under the operation
    std::string& side = seen ? out.after : out.before;
    if (!side.empty()) side += ", ";
    print(e, a, 0, side);
  }
  if (!seen) return std::nullopt;
  out.inputs = static_cast<uint32_t>(std::popcount(letters));
  return out;
}

double mathExprReference(const MathExpr& e, const std::array<double, kMathLetters>& values, double tolerance) {
  if (e.root < 0) return 0.0;
  const std::vector<char> constant = constantNodes(e);
  return Eval{e, values, tolerance, constant}.at(e.root);
}

size_t MathProgram::atomCount() const noexcept {
  size_t c = 0;
  for (const MathAtom& a : nodes) c += a.kind == MathAtom::Kind::Atom ? 1 : a.kind == MathAtom::Kind::SoftClip ? 6 : 0;
  return c;
}
size_t MathProgram::count(std::string_view atom) const noexcept {
  size_t c = 0;
  for (const MathAtom& a : nodes) c += a.kind == MathAtom::Kind::Atom && a.atom == atom ? 1 : 0;
  return c;
}

MathProgram mathExprCompile(const MathExpr& e) {
  MathProgram out;
  if (e.root < 0) return out;
  Compiler k{e, constantNodes(e), {}};
  const int32_t root = k.node(e.root);
  // Only what the output reads, in order (operands were made before their users), renumbered.
  std::vector<char> used(k.n.size(), 0);
  used[static_cast<size_t>(root)] = 1;
  for (size_t i = static_cast<size_t>(root) + 1; i-- > 0;)
    if (used[i] != 0)
      for (const int32_t x : k.n[i].in)
        if (x >= 0) used[static_cast<size_t>(x)] = 1;
  std::vector<int32_t> index(k.n.size(), -1);
  for (size_t i = 0; i <= static_cast<size_t>(root); ++i) {
    if (used[i] == 0) continue;
    MathAtom a = k.n[i];
    for (int32_t& x : a.in)
      if (x >= 0) x = index[static_cast<size_t>(x)];
    index[i] = static_cast<int32_t>(out.nodes.size());
    out.nodes.push_back(a);
  }
  return out;
}


// ---- MX.16: programs (math_expr.h "MX.16") ----------------------------------------------------------------------------
namespace {

struct RawLine {
  size_t begin = 0, end = 0;   // the line's bytes in the text (no newline)
  size_t rhs = 0;              // where its expression starts
  std::string name;            // "" no assignment
  size_t nameAt = 0;
};

// `name =` at the head of [begin, end) (a single =, not ==): the name and where the expression starts.
bool assignment(std::string_view text, size_t begin, size_t end, std::string& name, size_t& nameAt, size_t& rhs) {
  size_t i = begin;
  while (i < end && (text[i] == ' ' || text[i] == '\t')) ++i;
  if (i >= end || !(isLetter(text[i]) || text[i] == '_')) return false;
  size_t j = i;
  while (j < end && isNameChar(text[j])) ++j;
  size_t k = j;
  while (k < end && (text[k] == ' ' || text[k] == '\t')) ++k;
  if (k >= end || text[k] != '=' || (k + 1 < end && text[k + 1] == '=')) return false;
  name.assign(text.substr(i, j - i));
  nameAt = i;
  rhs = k + 1;
  return true;
}

// Why `name` cannot be a line's variable ("" it can).
std::string reservedName(std::string_view name) {
  std::string low;
  for (const char c : name) low.push_back(lower(c));
  if (name == "y") return "y is the module's output";
  if (name == "z") return "z is the delay operator";
  if (name.size() > 1 && findConstant(low) != nullptr) return "'" + std::string(name) + "' is the sample rate";
  if (findFunction(low) != nullptr) return "'" + std::string(name) + "' is a function";
  if (low == "and" || low == "or" || low == "xor" || low == "not") return "'" + std::string(name) + "' is an operator";
  return {};
}

// Whether letter-reading node positions of `e` reached from the root without a delay include a letter of `mask`: the
// first such letter, or −1.
int32_t directRead(const MathExpr& e, uint32_t mask) {
  if (e.root < 0 || mask == 0) return -1;
  std::vector<char> direct(e.nodes.size(), 0);
  direct[static_cast<size_t>(e.root)] = 1;
  for (size_t i = static_cast<size_t>(e.root) + 1; i-- > 0;) {
    if (direct[i] == 0) continue;
    const MathNode& n = e.nodes[i];
    if (n.op == MathOp::Variable && (mask >> n.letter & 1u) != 0) return n.letter;
    if (n.op == MathOp::Delay) continue;
    for (const int32_t a : n.args) direct[static_cast<size_t>(a)] = 1;
  }
  return -1;
}

}  // namespace

std::optional<MathScript> parseMathScript(std::string_view text, MathExprError* error) {
  auto failed = [&](std::string m, size_t at) -> std::optional<MathScript> {
    if (error != nullptr) *error = {std::move(m), at};
    return std::nullopt;
  };
  // The lines (blank ones skipped).
  std::vector<RawLine> raw;
  for (size_t at = 0; at <= text.size();) {
    size_t end = text.find('\n', at);
    if (end == std::string_view::npos) end = text.size();
    size_t stop = end;
    if (stop > at && text[stop - 1] == '\r') --stop;
    bool blank = true;
    for (size_t i = at; i < stop; ++i) blank = blank && (text[i] == ' ' || text[i] == '\t');
    if (!blank) {
      RawLine l;
      l.begin = at, l.end = stop, l.rhs = at;
      raw.push_back(std::move(l));
    }
    at = end + 1;
  }
  if (raw.empty()) return failed("the equation is empty", 0);
  // MX.23: `name =` at the head of any line assigns; `y =` (once) makes its line the output line, else the last is.
  int32_t yLine = -1;
  bool anyAssigns = false;
  for (size_t i = 0; i < raw.size(); ++i) {
    RawLine& l = raw[i];
    std::string name;
    size_t nameAt = 0, rhs = 0;
    if (!assignment(text, l.begin, l.end, name, nameAt, rhs)) continue;
    anyAssigns = true;
    if (name == "y") {
      if (yLine >= 0)
        return failed("y is assigned on line " + std::to_string(yLine + 1) + " already: the output has one line", nameAt);
      yLine = static_cast<int32_t>(i);
    } else {
      if (std::string why = reservedName(name); !why.empty()) return failed(why + ": pick another name", nameAt);
      for (size_t k = 0; k < i; ++k)
        if (raw[k].name == name) return failed("'" + name + "' has a line already", nameAt);
    }
    l.name = std::move(name);
    l.nameAt = nameAt;
    l.rhs = rhs;
  }
  for (size_t i = 0; i < raw.size(); ++i) {
    if (!raw[i].name.empty()) continue;
    if (i + 1 != raw.size()) return failed("a line above the last needs a name: name = ...", raw[i].begin);
    if (yLine >= 0)
      return failed("this line's value goes nowhere: y (line " + std::to_string(yLine + 1) + ") is the output; name it: name = ...",
                    raw[i].begin);
  }
  MathScript s;
  s.lines.resize(raw.size());
  const size_t lastLine = yLine >= 0 ? static_cast<size_t>(yLine) : raw.size() - 1;  // the output line
  s.out = lastLine;
  const bool named = raw.size() > 1 || anyAssigns;  // (a lone bare line reads no names)
  std::vector<char> read(raw.size(), 0);
  for (size_t i = 0; i < raw.size(); ++i) {
    const RawLine& l = raw[i];
    MathScriptLine& line = s.lines[i];
    line.name = l.name;
    // What this line may name: every line's variable, and y (the output line) — a line assigning y is named y.
    NameTable names;
    std::vector<int32_t> lineOf;
    for (size_t k = 0; k < raw.size(); ++k)
      if (!raw[k].name.empty()) {
        names.push_back(raw[k].name);
        lineOf.push_back(static_cast<int32_t>(k));
      }
    if (i != lastLine && yLine < 0) {
      names.emplace_back("y");
      lineOf.push_back(static_cast<int32_t>(lastLine));
    }
    std::vector<Token> toks;
    MathExprError err;
    auto shifted = [&](MathExprError e) { return failed(std::move(e.message), e.offset + l.rhs); };
    const std::string_view rhs = text.substr(l.rhs, l.end - l.rhs);
    if (!tokenize(rhs, toks, err, named ? &names : nullptr)) return shifted(std::move(err));
    if (toks.front().kind == T::End) return failed(named ? "nothing after =" : "the equation is empty", l.rhs);
    // The letters: an input keeps its own; a single-letter name is its letter; a longer name takes a free one (its
    // first letter when free, else the first free from A).
    uint32_t taken = 0;
    for (const Token& t : toks)
      if (t.kind == T::Var && t.name < 0) taken |= 1u << t.letter;
    std::vector<int32_t> given(names.size(), -1);
    std::array<size_t, kMathLetters> firstAt{};
    for (const Token& t : toks) {
      if (t.kind != T::Var || t.name < 0) continue;
      const size_t k = static_cast<size_t>(t.name);
      if (lineOf[k] == static_cast<int32_t>(i) || given[k] >= 0) continue;
      const std::string& name = names[k];
      // (BR21.C: every name, a single letter too, takes a free letter of the line — its own first letter when free)
      int32_t letter = -1;
      {
        const char c = lower(name[0]);
        if (c >= 'a' && c <= 'z' && c != 'e' && (taken >> (c - 'a') & 1u) == 0) letter = c - 'a';
        for (int32_t x = 0; letter < 0 && x < static_cast<int32_t>(kMathLetters); ++x)
          if (x != 4 && (taken >> x & 1u) == 0) letter = x;
        if (letter < 0) return failed("too many names on this line", l.rhs + t.offset);
        taken |= 1u << letter;
      }
      given[k] = letter;
      line.reads[static_cast<size_t>(letter)] = lineOf[k];
      firstAt[static_cast<size_t>(letter)] = t.offset;
      read[static_cast<size_t>(lineOf[k])] = 1;
    }
    for (Token& t : toks) {
      if (t.kind != T::Var || t.name < 0) continue;
      const size_t k = static_cast<size_t>(t.name);
      if (lineOf[k] == static_cast<int32_t>(i)) {
        t.kind = T::Out;  // its own name: this line's y
      } else {
        t.letter = static_cast<uint8_t>(given[k]);
      }
      t.name = -1;
    }
    std::optional<MathExpr> e = parseTokens(std::move(toks), &err);
    if (!e) {
      if (err.message == "y needs a delay (y[-1])" && !l.name.empty() && l.name != "y")
        err.message = "'" + l.name + "' in its own line needs a delay (" + l.name + "[-1])";
      return shifted(std::move(err));
    }
    line.expr = std::move(*e);
    // A line read above (or at) its definition: only under a delay.
    uint32_t forward = 0;
    for (uint32_t x = 0; x < kMathLetters; ++x)
      if (line.reads[x] >= static_cast<int32_t>(i)) forward |= 1u << x;
    if (const int32_t x = directRead(line.expr, forward); x >= 0) {
      const size_t from = static_cast<size_t>(line.reads[static_cast<size_t>(x)]);
      const std::string name = raw[from].name.empty() ? std::string("y") : raw[from].name;
      return failed("'" + name + "' gets its value on a later line: read it delayed (" + name + "[-1]) or move that line up",
                    l.rhs + firstAt[static_cast<size_t>(x)]);
    }
  }
  for (size_t i = 0; i < raw.size(); ++i)
    if (i != lastLine && read[i] == 0) return failed("'" + raw[i].name + "' is never read: nothing reaches the output from it", raw[i].nameAt);
  // A line that only feeds itself and nothing below is caught above only when nothing reads it at all; one that reaches
  // the output through others is fine. The program's own flags:
  for (const MathScriptLine& line : s.lines) {
    for (uint32_t x = 0; x < kMathLetters; ++x)
      if (line.expr.uses(x) && line.reads[x] < 0) s.variables |= 1u << x;
    s.tolerance = s.tolerance || line.expr.tolerance;
    s.delays = s.delays || line.expr.delays;
    s.feedback = s.feedback || line.expr.feedback;
  }
  s.gate = s.lines[lastLine].expr.gate;
  return s;
}

uint32_t mathScriptLowerInputs(const MathScript& s) noexcept {
  uint32_t m = 0;
  for (const MathScriptLine& line : s.lines)
    for (const MathNode& n : line.expr.nodes)
      if (n.op == MathOp::Variable && n.lower && line.reads[n.letter] < 0) m |= 1u << n.letter;
  return m;
}

void mathScriptSetLowerInputs(MathScript& s, uint32_t mask) noexcept {
  for (MathScriptLine& line : s.lines)
    for (MathNode& n : line.expr.nodes)
      if (n.op == MathOp::Variable && line.reads[n.letter] < 0) n.lower = (mask >> n.letter & 1u) != 0;
}

void mathExprSetLowerLetters(MathExpr& e, uint32_t mask) noexcept {
  for (MathNode& n : e.nodes)
    if (n.op == MathOp::Variable) n.lower = (mask >> n.letter & 1u) != 0;
}

std::string mathExprTextNamed(const MathExpr& e, const std::array<std::string, kMathLetters>& names, std::string_view output) {
  std::string out;
  if (e.root >= 0) print(e, e.root, 0, out, PrintNames{&names, output});
  return out;
}

std::string mathScriptText(const MathScript& s) {
  if (s.lines.empty()) return {};
  if (s.single()) return mathExprText(s.lines[0].expr);
  std::string out;
  for (size_t i = 0; i < s.lines.size(); ++i) {
    const MathScriptLine& line = s.lines[i];
    std::array<std::string, kMathLetters> names;
    for (uint32_t x = 0; x < kMathLetters; ++x)
      if (line.reads[x] >= 0) {
        const std::string& n = s.lines[static_cast<size_t>(line.reads[x])].name;
        names[x] = n.empty() ? std::string("y") : n;
      }
    if (i > 0) out.push_back('\n');
    // (MX.23: `y =` as the last line prints bare — the same program, the circuit prints it so)
    if (!line.name.empty() && !(line.name == "y" && i + 1 == s.lines.size())) out += line.name + " = ";
    out += mathExprTextNamed(line.expr, names, line.name);
  }
  return out;
}

std::string_view mathScriptOutputLine(std::string_view text) noexcept {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
  for (size_t at = 0; at < text.size();) {  // MX.23: the line assigning y
    size_t end = text.find('\n', at);
    if (end == std::string_view::npos) end = text.size();
    std::string name;
    size_t nameAt = 0, rhs = 0;
    if (assignment(text, at, end, name, nameAt, rhs) && name == "y") {
      std::string_view line = text.substr(nameAt, end - nameAt);
      if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
      return line;
    }
    at = end + 1;
  }
  const size_t at = text.rfind('\n');
  return at == std::string_view::npos ? text : text.substr(at + 1);
}

size_t mathScriptLineCount(std::string_view text) noexcept {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
  if (text.empty()) return 0;
  return 1 + static_cast<size_t>(std::count(text.begin(), text.end(), '\n'));
}

std::optional<MathExpr> mathScriptFlatten(const MathScript& s) {
  if (s.lines.empty()) return std::nullopt;
  if (s.single()) return s.lines[0].expr;
  MathExpr out;
  out.rate = s.lines[0].expr.rate;
  std::vector<int32_t> rootOf(s.lines.size(), -1);
  std::array<int32_t, kMathLetters> input;
  input.fill(-1);
  for (size_t i = 0; i < s.lines.size(); ++i) {
    const MathScriptLine& line = s.lines[i];
    if (line.expr.feedback && i != s.out) return std::nullopt;
    std::array<int32_t, kMathLetters> letters;
    letters.fill(-1);
    for (uint32_t x = 0; x < kMathLetters; ++x) {
      if (!line.expr.uses(x)) continue;
      if (line.reads[x] < 0) {
        if (input[x] < 0) input[x] = mathExprAddVariable(out, x);
        letters[x] = input[x];
      } else {
        if (line.reads[x] >= static_cast<int32_t>(i)) return std::nullopt;
        letters[x] = rootOf[static_cast<size_t>(line.reads[x])];
      }
    }
    rootOf[i] = mathExprAddCopy(out, line.expr, letters);
  }
  mathExprSetRoot(out, rootOf[s.out]);
  mathExprSetLowerLetters(out, mathScriptLowerInputs(s));  // BR21.C: the inputs as typed
  return out;
}

MathScriptSimulator::MathScriptSimulator(const MathScript& s) {
  for (const MathScriptLine& l : s.lines) {
    sims_.emplace_back(l.expr);
    reads_.push_back(l.reads);
  }
  now_.assign(s.lines.size(), 0.0);
  out_ = s.out;
}

void MathScriptSimulator::reset() {
  for (MathExprSimulator& m : sims_) m.reset();
  std::fill(now_.begin(), now_.end(), 0.0);
}

void MathScriptSimulator::setRate(double rate) noexcept {
  for (MathExprSimulator& m : sims_) m.setRate(rate);
}

double MathScriptSimulator::step(const std::array<double, kMathLetters>& values, double tolerance) {
  auto valuesOf = [&](size_t i) {
    std::array<double, kMathLetters> v = values;
    for (uint32_t x = 0; x < kMathLetters; ++x)
      if (reads_[i][x] >= 0) v[x] = now_[static_cast<size_t>(reads_[i][x])];
    return v;
  };
  // Every line's value in order (a line read above its definition is under a delay: what its letter holds now is not
  // read), then every ring moves on with this sample's values.
  for (size_t i = 0; i < sims_.size(); ++i) now_[i] = sims_[i].eval(valuesOf(i), tolerance);
  for (size_t i = 0; i < sims_.size(); ++i) sims_[i].commit(valuesOf(i), tolerance);
  return now_.empty() ? 0.0 : now_[out_];
}

}  // namespace pq::doc
