// The optimiser (T1.4). See pq/graph/optimise.h for the passes and the invariants they keep.
//
// Working form: the TypedPatch's nodes copied into flat arrays (one entry per node, per in-port, per out-port), with
// in-ports holding the out-port that drives them. Rewrites never edit wires: replacing a value forwards its
// out-port to another one (fwd_, resolved with path compression when read), so a rewrite is O(1) and consumers
// pick it up when they are next visited. Nodes created here are appended. emit() builds a fresh, compact Patch.
//
// Simplification rules (all value-exact in float32 with FTZ/DAZ, i.e. allowed without nnan/ninf/nsz; the one
// approximate-function rewrite is marked afn):
//   x + (−0) → x            x + (+0) → x if x is never −0      x − (+0) → x      x − (−0) → x if x is never −0
//   x · 1, x / 1 → x        x · (−1), x / (−1) → −x            x / ±2^k → x · ±2^−k (1/c exact and normal)
//   x · (±0) → ±0 if x is finite and its sign bit is clear (x ≥ +0), so the product's sign is the zero's
//   pow(x, 1) → x           pow(x, 2) → x · x (afn: x·x is the correctly rounded square; the CRT pow is within a
//                           few ulp of it)
//   −(−x) → x   !!x → x     abs(abs x) → abs x     abs(−x) → abs x     min/max(x, x) → x
//   abs(x) → x              when x's sign bit is clear (MX.9: a gate read as a number, a square)
//   x + (−y) → x − y        (−x) + y → y − x               x − (−y) → x + y        (−x) · (−y) → x · y
//                           (MX.9; IEEE defines x − y as x + (−y). Not where the other operand of the add is a
//                           product: that add is the fusion pass's, x·y + (−z) stays one muladd)
//   gate_to_real(b) > c, ≥ d → b;  gate_to_real(b) ≤ c, < d → !b   for literals 0 ≤ c < 1, 0 < d ≤ 1 (the value is
//                           exactly 0 or 1; either side of the comparison);
//   min(gate_to_real a, gate_to_real b) > c → a && b;  max(…) > c → a || b   (the same, ≥ d too) — MX.9: a comparison
//                           read as a number by the next operation's truth test costs no second comparison
//   x < c, x ≤ c' → false (c > x, c' ≥ x too) when x is never below a known bound L (L ≥ c, L > c'): NaN compares
//                           false as well. MX.9: the guard of a division by 1 + |y| folds, and its mux with it
//   max(c, x) → x           for a literal c FIRST and x never below it (max is a > b ? a : b: an equal or NaN x is the
//                           result either way; max(x, c) is not the same for a NaN x). MX.9: sqrt's max(0, ·) of |y|
//   x && true, x || false, x ^^ false → x;  x && false → false;  x || true → true;  x ^^ true → !x;
//   x && x, x || x → x;  x ^^ x → false
//   select(literal, a, b) → a or b;  select(c, a, a) → a;  mux(literal i, …) → in[clamp(floor i)] (NaN → in0)
//   channel(x, i) → x for a mono x;  channel(pack(…), literal i) → the pack input holding channel i, if it is mono
//   voice_*(x) → x for a global x (the registry: "a global x passes through unchanged")
//   f(…, select(c, a, b), …) → select(c, f(…, a, …), f(…, b, …)) when the copies are below f's rate (sinkSelect)
//   f(…, pack(x, x), …) → pack(y, y), y = f(…, x, …)   (equalChannels)
//   gain(x, c, t, start: 1) → x · c;  gain_add(acc, x, c, t, start: 1) → muladd(x, c, acc) (acc for c = 0) for a
//                           literal c: a gain that starts at a target that never moves is that multiply
//                           (T4.x-fix-dsp: device mixes whose coefficients a structural constant fixes)
// "Finite"/"sign bit clear" come from a small forward analysis (Facts): literals, and atoms whose range is known
// (phasor, gate_to_real, abs, clip with finite literal bounds, …). Params and engine inputs are never assumed finite.

#include "pq/graph/optimise.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include "pq/dsp/atoms.h"
#include "pq/graph/kernel_map.h"
#include "pq/graph/latency.h"
#include "fold.h"

namespace pq::graph {

namespace {

using namespace atom_flags;

uint64_t hashMix(uint64_t h, uint64_t v) noexcept {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  h *= 0xBF58476D1CE4E5B9ull;
  h ^= h >> 31;
  h *= 0x94D049BB133111EBull;
  h ^= h >> 29;
  return h;
}

// What is known about a real value at every sample.
struct Facts {
  bool finite = false;     // never ±inf or NaN
  bool signClear = false;  // the sign bit is clear whenever the value is not NaN (so it is never −0)
  // MX.9: the value is never below this unless it is NaN (−inf: nothing known). Computed with the runtime's own float
  // operations, which round monotonically; a denormal bound is moved down (FTZ / DAZ flush the value to 0).
  float least = -std::numeric_limits<float>::infinity();
};

float leastOf(float bound) noexcept {
  if (std::isnan(bound)) return -std::numeric_limits<float>::infinity();
  if (std::fpclassify(bound) == FP_SUBNORMAL) return bound > 0.0f ? 0.0f : -std::numeric_limits<float>::min();
  return bound;
}

using detail::kMaxFoldPorts;

// Value-numbering table: 64-bit structural hash → node, open addressing with linear probing. Cleared every sweep;
// a hash collision between different nodes only costs a missed merge (callers compare the nodes).
class HashTable {
public:
  void reset(size_t expected) {
    size_t cap = 16;
    while (cap < expected * 2) cap *= 2;
    keys_.assign(cap, 0);
    vals_.assign(cap, kNone);
    size_ = 0;
  }
  uint32_t find(uint64_t h) const {
    const size_t mask = keys_.size() - 1;
    for (size_t i = static_cast<size_t>(h) & mask;; i = (i + 1) & mask) {
      if (vals_[i] == kNone) return kNone;
      if (keys_[i] == h) return vals_[i];
    }
  }
  // The node already stored under h, or kNone after storing n.
  uint32_t findOrInsert(uint64_t h, uint32_t n) {
    if ((size_ + 1) * 2 > keys_.size()) grow();
    const size_t mask = keys_.size() - 1;
    for (size_t i = static_cast<size_t>(h) & mask;; i = (i + 1) & mask) {
      if (vals_[i] == kNone) {
        keys_[i] = h;
        vals_[i] = n;
        ++size_;
        return kNone;
      }
      if (keys_[i] == h) return vals_[i];
    }
  }

private:
  void grow() {
    std::vector<uint64_t> k = std::move(keys_);
    std::vector<uint32_t> v = std::move(vals_);
    keys_.assign(k.size() * 2, 0);
    vals_.assign(k.size() * 2, kNone);
    size_ = 0;
    for (size_t i = 0; i < k.size(); ++i)
      if (v[i] != kNone) findOrInsert(k[i], v[i]);
  }
  std::vector<uint64_t> keys_;
  std::vector<uint32_t> vals_;
  size_t size_ = 0;
};

struct WNode {
  NodeKind kind = NodeKind::Atom;
  AtomId atom = 0;
  uint16_t nIn = 0, nOut = 0;
  uint32_t firstIn = 0;   // into drv_
  uint32_t firstOut = 0;  // into the out-port arrays
  NodeIndex src = kNone;  // node of the input patch; kNone for nodes created here
  uint32_t payload = kNone;  // Const: index into consts_; Unknown/Equation: solve block of the input patch
  uint64_t key = 0;
  NodeOrigin origin;
  bool alive = true;
  bool replaced = false;  // every output forwarded: skipped by the sweep, removed by DCE
};

struct Atoms {
  AtomId add, sub, mul, div, neg, pow, abs, min, max, muladd, and_, or_, xor_, not_, select, mux, channel, pack, sr;
  AtomId phasor, gateToReal, noise, sineHz, sine, sin, tanh, fastTanh, sign, counter, floor, frac, clip,
      exp, sqrt, fastExp, fastSqrt, voiceSum, gain, gainAdd, latency, lead, lt, le, gt, ge, delayWhole, z1;
  Atoms() {
    lt = atomId("lt"); le = atomId("le"); gt = atomId("gt"); ge = atomId("ge");
    add = atomId("add"); sub = atomId("sub"); mul = atomId("mul"); div = atomId("div"); neg = atomId("neg");
    pow = atomId("pow"); abs = atomId("abs"); min = atomId("min"); max = atomId("max"); muladd = atomId("muladd");
    and_ = atomId("and"); or_ = atomId("or"); xor_ = atomId("xor"); not_ = atomId("not");
    select = atomId("select"); mux = atomId("mux"); channel = atomId("channel"); pack = atomId("pack");
    sr = atomId("sr"); phasor = atomId("phasor"); gateToReal = atomId("gate_to_real"); noise = atomId("noise");
    sineHz = atomId("sine_hz"); sine = atomId("sine"); sin = atomId("sin");
    tanh = atomId("tanh"); fastTanh = atomId("fast_tanh"); sign = atomId("sign"); counter = atomId("counter");
    floor = atomId("floor"); frac = atomId("frac"); clip = atomId("clip"); exp = atomId("exp");
    sqrt = atomId("sqrt"); fastExp = atomId("fast_exp"); fastSqrt = atomId("fast_sqrt");
    voiceSum = atomId("voice_sum"); gain = atomId("gain"); gainAdd = atomId("gain_add");
    latency = atomId("latency");
    lead = atomId("lead");
    delayWhole = atomId("delay_whole");
    z1 = atomId("z1");
  }
};

const Atoms& atoms() {
  static const Atoms a;
  return a;
}

// Index of the registry spec that input i of a node of `sig` uses (the repeated spec for variadic inputs).
bool isPure(const AtomSignature& sig) noexcept { return !sig.has(kStateful) && !sig.has(kSideEffect); }

bool isVoiceReducer(const AtomSignature& sig) noexcept {
  return sig.category == AtomCategory::Structure && sig.name.starts_with("voice_");
}

class Optimiser {
public:
  Optimiser(TypedPatch& tp, const OptimiseOptions& o, OptimiseStats& s) : tp_(tp), p_(tp.patch), opt_(o), st_(s) {}

  Result<TypedPatch> run() {
    build();
    st_.nodesBefore = p_.nodeCount();
    if (!tp_.durationsInSamples)
      if (Status s = checkSampleArithmetic(); !s) return s.error();
    if (opt_.lowerDurations && !tp_.durationsInSamples) lowerDurations();
    const uint32_t cap = std::max<uint32_t>(opt_.maxPasses, 1);
    for (uint32_t pass = 0; pass < cap; ++pass) {
      const uint32_t changes = sweep();
      eliminateDead();
      ++st_.passes;
      if (changes == 0) {
        st_.converged = true;
        break;
      }
    }
    refineRates();
    if (opt_.reassociateLoops && reassociateLoops() > 0) {
      eliminateDead();
      for (uint32_t pass = 0; pass < cap; ++pass) {  // the new coefficients fold (1 − 0.2 → 0.8) and merge
        const uint32_t changes = sweep();
        eliminateDead();
        if (changes == 0) break;
      }
      refineRates();
    }
    // (a literal factor divided by 2π leaves the old literal dead)
    if (opt_.approximateTranscendentals && approximateTranscendentals() > 0) eliminateDead();
    if (opt_.wrapPhases && wrapPhases() > 0) eliminateDead();
    if (opt_.fuseMulAdd && fuse() > 0) eliminateDead();
    if (Status s = checkChannels(); !s) return s.error();
    TypedPatch out = emit();
    st_.nodesAfter = out.patch.nodeCount();
    return out;
  }

private:
  // ---- working form -----------------------------------------------------------------------------------------------

  void build() {
    const uint32_t n = p_.nodeCount();
    nodes_.reserve(n + n / 4 + 8);
    names_.reserve(n + n / 4 + 8);
    uint32_t nIn = 0, nOut = 0;
    for (NodeIndex v = 0; v < n; ++v) {
      const Node& nd = p_.node(v);
      WNode w;
      w.kind = nd.kind;
      w.atom = nd.atom;
      w.nIn = nd.numInputs;
      w.nOut = nd.numOutputs;
      w.firstIn = nIn;
      w.firstOut = nOut;
      w.src = v;
      w.key = v < tp_.stateKey.size() ? tp_.stateKey[v] : 0;
      w.origin = v < tp_.origin.size() ? tp_.origin[v] : NodeOrigin{};
      if (nd.kind == NodeKind::Const) {
        w.payload = static_cast<uint32_t>(consts_.size());
        consts_.push_back(p_.constant(v));
      } else if (nd.kind == NodeKind::Unknown || nd.kind == NodeKind::Equation) {
        w.payload = nd.payload;
      }
      nIn += nd.numInputs;
      nOut += nd.numOutputs;
      nodes_.push_back(w);
      names_.push_back({p_.nodeName(v), nd.nameOutput});
    }
    drv_.assign(nIn, kNone);
    origWire_.assign(nIn, kNone);
    outT_.resize(nOut);
    outOwner_.resize(nOut);
    fwd_.assign(nOut, kNone);
    facts_.assign(nOut, Facts{});
    for (NodeIndex v = 0; v < n; ++v) {
      const WNode& w = nodes_[v];
      for (uint32_t j = 0; j < w.nOut; ++j) {
        outOwner_[w.firstOut + j] = v;
        outT_[w.firstOut + j] = tp_.types[p_.flatOutput(v, j)];
      }
    }
    for (WireIndex wi = 0; wi < p_.wireCount(); ++wi) {
      const Wire& wr = p_.wire(wi);
      if (wr.from.node >= n || wr.to.node >= n) continue;
      if (wr.from.port >= nodes_[wr.from.node].nOut || wr.to.port >= nodes_[wr.to.node].nIn) continue;
      const uint32_t in = nodes_[wr.to.node].firstIn + wr.to.port;
      if (drv_[in] != kNone) continue;  // the first driver wins (as in Patch::adjacency)
      drv_[in] = nodes_[wr.from.node].firstOut + wr.from.port;
      origWire_[in] = wi;
    }
    origDrv_ = drv_;
    cse_.reset(n);
    solveMembers_.assign(p_.solveCount(), {});
    for (NodeIndex v = 0; v < n; ++v)
      if ((nodes_[v].kind == NodeKind::Unknown || nodes_[v].kind == NodeKind::Equation) &&
          nodes_[v].payload < solveMembers_.size())
        solveMembers_[nodes_[v].payload].push_back(v);
  }

  uint32_t resolve(uint32_t o) {
    if (o == kNone) return kNone;
    uint32_t r = o;
    while (fwd_[r] != kNone) r = fwd_[r];
    while (fwd_[o] != kNone) {  // path compression
      const uint32_t next = fwd_[o];
      fwd_[o] = r;
      o = next;
    }
    return r;
  }

  // The (resolved) driver of input i of node n, or kNone.
  uint32_t in(uint32_t n, uint32_t i) {
    uint32_t& d = drv_[nodes_[n].firstIn + i];
    d = resolve(d);
    return d;
  }

  uint32_t owner(uint32_t o) const { return outOwner_[o]; }
  const AtomSignature& sigOf(AtomId a) const noexcept { return reg_.get(a); }  // no static-init guard per call
  uint32_t out(uint32_t n, uint32_t j = 0) const { return nodes_[n].firstOut + j; }

  uint32_t addNode(NodeKind kind, AtomId atom, std::span<const uint32_t> drivers, uint32_t nOut,
                   const PortType& outType, uint64_t key, const NodeOrigin& origin) {
    WNode w;
    w.kind = kind;
    w.atom = atom;
    w.nIn = static_cast<uint16_t>(drivers.size());
    w.nOut = static_cast<uint16_t>(nOut);
    w.firstIn = static_cast<uint32_t>(drv_.size());
    w.firstOut = static_cast<uint32_t>(outT_.size());
    w.key = key;
    w.origin = origin;
    const auto id = static_cast<uint32_t>(nodes_.size());
    for (uint32_t d : drivers) {
      drv_.push_back(d);
      origDrv_.push_back(kNone);
      origWire_.push_back(kNone);
    }
    for (uint32_t j = 0; j < nOut; ++j) {
      outT_.push_back(outType);
      outOwner_.push_back(id);
      fwd_.push_back(kNone);
      facts_.push_back({});
    }
    nodes_.push_back(w);
    names_.push_back({});
    return id;
  }

  // A literal out-port: an existing literal with the same value (this sweep's CSE table), or a new Const node.
  uint32_t literal(const Constant& c, uint64_t key, const NodeOrigin& origin) {
    const uint64_t h = constHash(c);
    if (const uint32_t m = cse_.find(h); m != kNone) {
      if (nodes_[m].alive && !nodes_[m].replaced && nodes_[m].kind == NodeKind::Const && sameConst(consts_[nodes_[m].payload], c))
        return out(m);
    }
    const uint32_t n = addNode(NodeKind::Const, 0, {}, 1, portType(c.kind, Rate::Const, Poly::Global, kWidthMono),
                               key, origin);
    nodes_[n].payload = static_cast<uint32_t>(consts_.size());
    consts_.push_back(c);
    facts_[out(n)] = constFacts(c);
    cse_.findOrInsert(h, n);
    return out(n);
  }

  // T1b.x-perf (QUESTIONS Q132): n (a select / mux with a literal selector) picks `pick`, which cannot replace n because
  // its poly or width differs (a global mono literal arm of a per-voice or stereo select). When `pick` is a literal (or
  // an unconnected arm: its default), n becomes a literal of n's own type instead (a new Const node, never merged
  // with the shared literals: the type differs), so the arms it did not pick are dead. A per-voice literal is the same
  // value in every voice; a voice reducer of it still runs (it sums over the voices).
  bool replaceByTypedLiteral(uint32_t n, uint32_t pick, uint32_t input) {
    Constant c;
    if (pick == kNone) {
      const AtomSignature& sig = sigOf(nodes_[n].atom);
      const float d = sig.inputs[std::min<size_t>(input, sig.inputs.size() - 1)].defaultValue;
      c = outT_[out(n)].kind == Kind::Bool ? Constant::boolean(d != 0.0f) : Constant::real(d);
    } else {
      const uint32_t m = owner(resolve(pick));
      if (nodes_[m].kind != NodeKind::Const) return false;
      c = consts_[nodes_[m].payload];
    }
    const PortType& t = outT_[out(n)];
    if (c.kind != t.kind || t.width == kWidthInfer) return false;
    const uint32_t lit = addNode(NodeKind::Const, 0, {}, 1, portType(c.kind, Rate::Const, t.poly, t.width),
                                 hashMix(nodes_[n].key, 0x7E1), nodes_[n].origin);
    nodes_[lit].payload = static_cast<uint32_t>(consts_.size());
    consts_.push_back(c);
    facts_[out(lit)] = constFacts(c);
    if (replaceNode(n, out(lit))) return true;
    nodes_[lit].alive = false;  // (never expected: same kind, poly and width, const rate)
    return false;
  }

  // Forwards out-port o to t. Refused if that would change the value's kind, width or poly (pack concatenates
  // widths, and voice reducers treat a global value differently from N equal voices), raise its rate, or make a
  // value its own replacement.
  bool replace(uint32_t o, uint32_t t) {
    t = resolve(t);
    if (t == kNone || t == o) return false;
    const PortType& a = outT_[o];
    const PortType& b = outT_[t];
    if (a.kind != b.kind || a.width != b.width || a.poly != b.poly || b.rate > a.rate) return false;
    fwd_[o] = t;
    // Keep the name (debugging, tests) if the surviving value has none.
    const uint32_t from = owner(o), to = owner(t);
    const uint16_t named = names_[from].output;  // the output the name refers to (kWholeNode: the node = output 0)
    if (!names_[from].name.empty() && names_[to].name.empty() &&
        (nodes_[to].kind == NodeKind::Atom || nodes_[to].kind == NodeKind::Const) &&
        o == out(from, named == kWholeNode ? 0u : named)) {
      names_[to].name = std::move(names_[from].name);
      names_[to].output = nodes_[to].nOut == 1 ? kWholeNode : static_cast<uint16_t>(t - nodes_[to].firstOut);
      names_[from].name.clear();
    }
    return true;
  }

  // Replaces the single output of n; marks n replaced on success.
  bool replaceNode(uint32_t n, uint32_t t) {
    if (!replace(out(n), t)) return false;
    nodes_[n].replaced = true;
    return true;
  }

  // Turns n into another atom on (a prefix of) its input slots. The output keeps its type (same kind).
  void rewrite(uint32_t n, AtomId atom, std::initializer_list<uint32_t> drivers) {
    WNode& w = nodes_[n];
    w.atom = atom;
    uint32_t i = 0;
    for (uint32_t d : drivers) drv_[w.firstIn + i++] = d;
    w.nIn = static_cast<uint16_t>(i);
  }

  // ---- literals and facts ---------------------------------------------------------------------------------------

  // Equal literals merge only with the same unit: the value is unit-normalised, but `smp` stays meaningful after
  // optimise() (a delay `max` without a known sample rate is read as samples by the scheduler), so a `5smp` and a
  // plain 5 are different values (M1 review L11). Other units only cost a missed merge of a free literal.
  static bool sameConst(const Constant& a, const Constant& b) noexcept {
    return a.kind == b.kind && a.unit == b.unit &&
           std::bit_cast<uint64_t>(a.value()) == std::bit_cast<uint64_t>(b.value());
  }
  static uint64_t constHash(const Constant& c) noexcept {
    const uint64_t h = hashMix(hashMix(0xC0C0C0ull, static_cast<uint64_t>(c.kind)), static_cast<uint64_t>(c.unit));
    return hashMix(h, std::bit_cast<uint64_t>(c.value()));
  }
  static Facts constFacts(const Constant& c) noexcept {
    if (c.kind == Kind::Bool) return {};
    const auto f = static_cast<float>(c.value());
    return {std::isfinite(f), !std::signbit(f), leastOf(f)};
  }

  // The literal driving input i of n (a Const node, or the default of an unconnected optional input), as the
  // float the kernel would see. False if the input is computed.
  bool lit(uint32_t n, uint32_t i, float& v) {
    const uint32_t d = in(n, i);
    if (d == kNone) {
      const WNode& w = nodes_[n];
      if (w.kind != NodeKind::Atom) return false;
      const AtomSignature& sig = sigOf(w.atom);
      const PortSpec& ps = sig.inputs[specIndex(sig, i)];
      if (!ps.optional) return false;
      v = ps.type.kind == Kind::Bool ? dsp::boolMask(ps.defaultValue != 0.0f) : ps.defaultValue;
      return true;
    }
    const WNode& m = nodes_[owner(d)];
    if (m.kind != NodeKind::Const) return false;
    const Constant& c = consts_[m.payload];
    v = c.kind == Kind::Bool ? dsp::boolMask(c.literal != 0.0) : static_cast<float>(c.value());
    return true;
  }
  bool litIs(uint32_t n, uint32_t i, float x) {
    float v;
    return lit(n, i, v) && std::bit_cast<uint32_t>(v) == std::bit_cast<uint32_t>(x);
  }
  bool litBool(uint32_t n, uint32_t i, bool& b) {
    float v;
    if (!lit(n, i, v)) return false;
    b = dsp::maskIsTrue(v);
    return true;
  }
  Facts factsOf(uint32_t d) const { return d == kNone ? Facts{} : facts_[d]; }
  // Facts of input i, including the literal default of an unconnected input.
  Facts inFacts(uint32_t n, uint32_t i) {
    const uint32_t d = in(n, i);
    if (d != kNone) return facts_[d];
    float v;
    if (!lit(n, i, v)) return {};
    return {std::isfinite(v), !std::signbit(v), leastOf(v)};
  }

  Facts atomFacts(uint32_t n) {
    const A& A_ = a_;
    const WNode& w = nodes_[n];
    const AtomId at = w.atom;
    auto f = [&](uint32_t i) { return inFacts(n, i); };
    Facts r = atomFactsBase(n);
    // MX.9: a square's sign bit is clear (x · x, and x · x + c for such a c).
    if ((at == A_.mul || at == A_.muladd) && in(n, 0) != kNone && in(n, 0) == in(n, 1))
      r.signClear = at == A_.mul || f(2).signClear;
    // MX.9: the lower bound (Facts::least). abs, a square, sums and products of values that are never negative.
    constexpr float kNoBound = -std::numeric_limits<float>::infinity();
    if (at == A_.phasor || at == A_.gateToReal || at == A_.frac || at == A_.exp || at == A_.fastExp) r.least = 0.0f;
    else if (at == A_.abs) r.least = std::max(f(0).least, 0.0f);
    else if (at == A_.add) r.least = f(0).least > kNoBound && f(1).least > kNoBound ? leastOf(f(0).least + f(1).least) : kNoBound;
    else if (at == A_.mul || at == A_.muladd) {
      const float a = f(0).least, b = f(1).least;
      const bool square = in(n, 0) != kNone && in(n, 0) == in(n, 1);
      // (The product's bound a step down, not below 0: a fused product is not rounded before the sum.)
      float m = square ? 0.0f : a >= 0.0f && b >= 0.0f ? std::max(0.0f, leastOf(std::nextafter(a * b, kNoBound))) : kNoBound;
      if (at == A_.muladd) m = m > kNoBound && f(2).least > kNoBound ? leastOf(m + f(2).least) : kNoBound;
      r.least = m;
    } else if (at == A_.min || at == A_.max) r.least = std::min(f(0).least, f(1).least);  // (one of the two, or NaN)
    else if (at == A_.channel) r.least = f(0).least;
    return r;
  }

  Facts atomFactsBase(uint32_t n) {
    const A& A_ = a_;
    const WNode& w = nodes_[n];
    const AtomId at = w.atom;
    auto f = [&](uint32_t i) { return inFacts(n, i); };
    if (at == A_.phasor || at == A_.gateToReal) return {true, true};
    if (at == A_.noise || at == A_.sineHz || at == A_.sign || at == A_.counter) return {true, false};
    // fast_sin is not here: its result is only specified for |x| ≤ 65536 (the dsp atom clamps it to [−1, 1],
    // but the fact list promises only what the atoms' contracts promise; M1 review M5).
    if (at == A_.sine || at == A_.sin || at == A_.tanh || at == A_.fastTanh || at == A_.floor)
      return {f(0).finite, false};
    if (at == A_.frac) return {f(0).finite, f(0).finite};
    if (at == A_.abs) return {f(0).finite, true};
    if (at == A_.exp || at == A_.fastExp) return {false, true};
    if (at == A_.sqrt || at == A_.fastSqrt) return {false, f(0).signClear};
    if (at == A_.clip) {
      const Facts lo = f(1), hi = f(2);
      return {lo.finite && hi.finite, lo.finite && hi.finite && lo.signClear && hi.signClear};
    }
    if (at == A_.min || at == A_.max) return {f(0).finite && f(1).finite, f(0).signClear && f(1).signClear};
    if (at == A_.add || at == A_.mul || at == A_.div) return {false, f(0).signClear && f(1).signClear};
    if (at == A_.muladd) return {false, f(0).signClear && f(1).signClear && f(2).signClear};
    if (at == A_.select) return {f(1).finite && f(2).finite, f(1).signClear && f(2).signClear};
    if (at == A_.mux || at == A_.pack) {
      Facts r{true, true};
      for (uint32_t i = at == A_.mux ? 1u : 0u; i < w.nIn; ++i) {
        const Facts x = f(i);
        r.finite &= x.finite;
        r.signClear &= x.signClear;
      }
      return r;
    }
    if (at == A_.channel) return f(0);
    const AtomSignature& sig = sigOf(at);
    if (isVoiceReducer(sig) && at != A_.voiceSum) return f(0);  // one voice's value (a sum may overflow)
    return {};
  }

  // ---- pass 0: durations ------------------------------------------------------------------------------------------

  // An `smp` literal means samples only where it is wired straight into a duration input (Q35). Through arithmetic
  // (`5smp * 2`, `t ? 5smp : 10smp`) the language has no units, so a duration input would read the result as
  // seconds: 48000× too long. That is an error with a hint (M1 review L1). A forward pass in topological order marks
  // the real values computed by pure atoms from an `smp` literal; any such value at a seconds input (other than the
  // literal itself) is reported. Bool results (comparisons) carry no duration and stop the marking.
  Status checkSampleArithmetic() {
    bool any = false;
    for (const WNode& w : nodes_) any |= w.kind == NodeKind::Const && consts_[w.payload].unit == Unit::smp;
    if (!any) return Ok{};
    computeOrder();
    std::vector<uint8_t> fromSmp(outT_.size(), 0);
    for (const uint32_t n : order_) {
      const WNode& w = nodes_[n];
      if (w.kind == NodeKind::Const) {
        fromSmp[out(n)] = consts_[w.payload].unit == Unit::smp;
        continue;
      }
      if (w.kind != NodeKind::Atom || !isPure(sigOf(w.atom))) continue;
      bool t = false;
      for (uint32_t i = 0; i < w.nIn; ++i)
        if (const uint32_t d = in(n, i); d != kNone && outT_[d].kind == Kind::Real) t |= fromSmp[d] != 0;
      for (uint32_t j = 0; j < w.nOut; ++j) fromSmp[out(n, j)] = t && outT_[out(n, j)].kind == Kind::Real;
    }
    for (uint32_t n = 0; n < nodes_.size(); ++n) {
      const WNode& w = nodes_[n];
      if (!w.alive || w.kind != NodeKind::Atom) continue;
      const KernelMapping& km = kernelMapping(w.atom);
      if (km.lowering != Lowering::Kernel || km.args.empty()) continue;
      for (uint32_t i = 0; i < w.nIn; ++i) {
        const ArgUse use = km.args[std::min<size_t>(i, km.args.size() - 1)].use;
        if (use != ArgUse::InputSeconds && use != ArgUse::InitMaxDelaySeconds) continue;
        const uint32_t d = in(n, i);
        if (d == kNone || nodes_[owner(d)].kind == NodeKind::Const || !fromSmp[d]) continue;
        const AtomSignature& sig = sigOf(w.atom);
        const std::string what = w.src != kNone ? p_.describe(w.src) : std::string(sig.name);
        return Error{ErrorCode::InvalidArgument,
                     "patch '" + p_.name() + "': a value computed from an `smp` literal reaches the duration input '" +
                         std::string(sig.inputs[specIndex(sig, i)].name) + "' of " + what +
                         ", which reads seconds (the unit is lost in arithmetic: 5smp * 2 would mean 10 s). Write the "
                         "sample count at the input itself (e.g. 10smp), or compute seconds with / sr",
                     {}};
      }
    }
    return Ok{};
  }

  // The `sr` a duration of a node with this origin is multiplied by: one per oversample region (TMM.6: n·sr there).
  uint32_t srPort(const NodeOrigin& origin) {
    if (srPort_.size() <= origin.region) srPort_.resize(origin.region + 1u, kNone);
    if (srPort_[origin.region] == kNone) {
      const uint32_t n = addNode(NodeKind::Atom, a_.sr, {}, 1, portType(Kind::Real, Rate::Const, Poly::Global, kWidthMono),
                                 hashMix(0x5352ull, origin.region), origin);
      srPort_[origin.region] = out(n);
    }
    return srPort_[origin.region];
  }

  void lowerDurations() {
    const auto n0 = static_cast<uint32_t>(nodes_.size());
    for (uint32_t n = 0; n < n0; ++n) {
      if (nodes_[n].kind != NodeKind::Atom) continue;
      const KernelMapping& km = kernelMapping(nodes_[n].atom);
      if (km.lowering != Lowering::Kernel || km.args.empty()) continue;
      for (uint32_t i = 0; i < nodes_[n].nIn; ++i) {
        const ArgUse use = km.args[std::min<size_t>(i, km.args.size() - 1)].use;
        if (use != ArgUse::InputSeconds && use != ArgUse::InitMaxDelaySeconds) continue;
        const uint32_t p = nodes_[n].firstIn + i;
        uint32_t d = resolve(drv_[p]);
        const bool smp = d != kNone && nodes_[owner(d)].kind == NodeKind::Const &&
                         consts_[nodes_[owner(d)].payload].unit == Unit::smp;
        if (use == ArgUse::InitMaxDelaySeconds) {
          // Builder computes ceil(max · sr): give it seconds. Unknown sample rate: left in samples (see header).
          if (smp && opt_.sampleRate > 0.0) {
            const double frames = consts_[nodes_[owner(d)].payload].value();
            const double rate = opt_.sampleRate * tp_.factorOf(nodes_[n].origin.region);  // TMM.6: a region's samples
            drv_[p] = literal(Constant::real(frames / rate, Unit::s), hashMix(nodes_[n].key, 0xD1A0 + i), nodes_[n].origin);
            ++st_.durations;
          }
          continue;
        }
        if (smp) {  // already samples
          ++st_.durations;
          continue;
        }
        if (d == kNone) {
          const AtomSignature& sig = sigOf(nodes_[n].atom);
          const PortSpec& ps = sig.inputs[specIndex(sig, i)];
          if (ps.defaultValue == 0.0f) continue;  // 0 s = 0 samples
          d = literal(Constant::real(ps.defaultValue), hashMix(nodes_[n].key, 0xDEF0 + i), nodes_[n].origin);
        }
        const PortType& dt = outT_[d];
        const PortType t = portType(Kind::Real, maxRate(dt.rate, Rate::Const), dt.poly, dt.width);
        const uint32_t ins[2] = {d, srPort(nodes_[n].origin)};
        const uint32_t m = addNode(NodeKind::Atom, a_.mul, ins, 1, t, hashMix(nodes_[n].key, 0xD0D0 + i), nodes_[n].origin);
        drv_[p] = out(m);
        ++st_.durations;
      }
    }
    tp_.durationsInSamples = true;
  }

  // ---- order --------------------------------------------------------------------------------------------------------

  // Topological order of the alive nodes (drivers first; edges into delayed inputs, e.g. z1.x, are feedback and
  // ignored). Nodes on or downstream of any other cycle are appended at the end with cyclic_ set.
  void computeOrder() {
    const auto n = static_cast<uint32_t>(nodes_.size());
    order_.clear();
    order_.reserve(n);
    cyclic_.assign(n, 0);
    indeg_.assign(n, 0);
    consBegin_.assign(n + 1, 0);
    auto counted = [&](uint32_t v, uint32_t i) -> uint32_t {
      const uint32_t d = in(v, i);
      if (d == kNone || !nodes_[owner(d)].alive) return kNone;
      if (nodes_[v].kind == NodeKind::Atom) {
        const AtomSignature& sig = sigOf(nodes_[v].atom);
        if (!sig.inputs.empty() && sig.inputs[specIndex(sig, i)].delayed) return kNone;
      }
      return owner(d);
    };
    for (uint32_t v = 0; v < n; ++v) {
      if (!nodes_[v].alive) continue;
      for (uint32_t i = 0; i < nodes_[v].nIn; ++i)
        if (const uint32_t u = counted(v, i); u != kNone) {
          ++indeg_[v];
          ++consBegin_[u + 1];
        }
    }
    for (uint32_t v = 0; v < n; ++v) consBegin_[v + 1] += consBegin_[v];
    cons_.resize(consBegin_[n]);
    fill_.assign(consBegin_.begin(), consBegin_.end() - 1);
    for (uint32_t v = 0; v < n; ++v) {
      if (!nodes_[v].alive) continue;
      for (uint32_t i = 0; i < nodes_[v].nIn; ++i)
        if (const uint32_t u = counted(v, i); u != kNone) cons_[fill_[u]++] = v;
    }
    for (uint32_t v = 0; v < n; ++v)
      if (nodes_[v].alive && indeg_[v] == 0) order_.push_back(v);
    for (size_t h = 0; h < order_.size(); ++h) {
      const uint32_t v = order_[h];
      for (uint32_t c = consBegin_[v]; c < consBegin_[v + 1]; ++c)
        if (--indeg_[cons_[c]] == 0) order_.push_back(cons_[c]);
    }
    if (order_.size() < n) {
      for (uint32_t v = 0; v < n; ++v)
        if (nodes_[v].alive && indeg_[v] != 0) {
          cyclic_[v] = 1;
          order_.push_back(v);
        }
    }
  }

  // ---- pass 1: sweep ------------------------------------------------------------------------------------------------

  uint32_t sweep() {
    computeOrder();
    facts_.assign(outT_.size(), Facts{});
    cse_.reset(nodes_.size());
    const uint32_t before = st_.folded + st_.simplified + st_.merged + st_.sunk;
    for (size_t k = 0; k < order_.size(); ++k) {
      const uint32_t n = order_[k];
      if (!nodes_[n].alive || nodes_[n].replaced) continue;
      switch (nodes_[n].kind) {
        case NodeKind::Const: {
          const Constant& c = consts_[nodes_[n].payload];
          facts_[out(n)] = constFacts(c);
          const uint64_t h = constHash(c);
          if (const uint32_t m = cse_.findOrInsert(h, n); m != kNone) {
            if (nodes_[m].kind == NodeKind::Const && sameConst(consts_[nodes_[m].payload], c) && replaceNode(n, out(m)))
              ++st_.merged;
          }
          break;
        }
        case NodeKind::Atom: visitAtom(n); break;
        default: break;
      }
    }
    return st_.folded + st_.simplified + st_.merged + st_.sunk - before;
  }

  // DY.1: latency(x, frames, time) → latency(x, frames + round(time · sr)) once both are literals and the sample rate
  // is known (else the scheduler refuses the time). An `smp` literal time is that many samples.
  void foldLatencyTime(uint32_t n) {
    if (nodes_[n].nIn < 3 || opt_.sampleRate <= 0.0) return;
    const uint32_t td = in(n, 2), fd = in(n, 1);
    if (td == kNone || fd == kNone || nodes_[owner(td)].kind != NodeKind::Const || nodes_[owner(fd)].kind != NodeKind::Const)
      return;
    const Constant& tc = consts_[nodes_[owner(td)].payload];
    const Constant& fc = consts_[nodes_[owner(fd)].payload];
    const double rate = opt_.sampleRate * tp_.factorOf(nodes_[n].origin.region);
    const double frames = tc.unit == Unit::smp ? fc.value() + (tc.value() > 0.0 ? std::round(tc.value()) : 0.0)
                                               : latencyFrames(fc.value(), tc.value(), rate);
    drv_[nodes_[n].firstIn + 2] = kNone;
    if (frames != fc.value())
      drv_[nodes_[n].firstIn + 1] = literal(Constant::real(frames), hashMix(nodes_[n].key, 0x1A7E), nodes_[n].origin);
    ++st_.simplified;
  }

  // PF.9: delay_whole(x, t, max 0) with a literal time of 1 … kSmallDelayChain whole samples (the kernel's own
  // rounding: ⌊t + ½⌋, at least 1) becomes that many z1s, x → z1 → … → z1: new nodes with their own state keys, the
  // delay node replaced by the last. The same samples (a ring read n back, cleared at the start, is n one-sample
  // registers), without the ring: both backends run a z1 inline with its state in a register, where a delay line in a
  // feedback loop is a kernel call per sub-block of n frames (bench/RESULTS.md "PF.9").
  bool expandSmallDelay(uint32_t n) {
    if (!opt_.smallDelayChains || nodes_[n].nIn < 2 || nodes_[n].nOut != 1) return false;
    const uint32_t x = in(n, 0), td = in(n, 1);
    if (x == kNone || td == kNone || nodes_[owner(td)].kind != NodeKind::Const) return false;
    const Constant& tc = consts_[nodes_[owner(td)].payload];
    if (tc.kind != Kind::Real || !(tc.unit == Unit::smp || tp_.durationsInSamples)) return false;
    if (nodes_[n].nIn > 2) {  // an explicit ring (max > 0) clamps the read: left to the kernel
      const uint32_t md = in(n, 2);
      if (md != kNone && (nodes_[owner(md)].kind != NodeKind::Const || consts_[nodes_[owner(md)].payload].value() != 0.0)) return false;
    }
    const auto t = static_cast<float>(tc.value());
    if (!std::isfinite(t)) return false;
    const float age = std::max(std::floor(t + 0.5f), 1.0f);
    if (age > static_cast<float>(kSmallDelayChain)) return false;
    // (Value copies: addNode grows the port arrays.)
    const PortType xt = outT_[x], ot = outT_[out(n)];
    if (xt.kind != ot.kind || xt.width != ot.width || xt.poly != ot.poly || xt.rate != ot.rate) return false;
    const uint64_t key = nodes_[n].key;
    const NodeOrigin origin = nodes_[n].origin;
    uint32_t prev = x;
    for (uint32_t i = 0; i < static_cast<uint32_t>(age); ++i) {
      const uint32_t ins[2] = {prev, kNone};
      prev = out(addNode(NodeKind::Atom, a_.z1, ins, 1, ot, hashMix(key, 0x21D0 + i), origin));
    }
    if (!replaceNode(n, prev)) return false;  // (the unused z1s are dead: removed by DCE)
    ++st_.simplified;
    return true;
  }

  void visitAtom(uint32_t n) {
    const AtomSignature& sig = sigOf(nodes_[n].atom);
    for (uint32_t i = 0; i < nodes_[n].nIn; ++i) in(n, i);  // resolve
    // TMM.6: a rate converter (infer() inserts them, never folded or merged) of a value that is no longer audio rate
    // is that value: a param or constant reads the same at every rate.
    if (sig.has(kInternal)) {
      const uint32_t x = in(n, 0);
      if (x != kNone && outT_[x].rate != Rate::Audio && replaceNode(n, x)) ++st_.simplified;
      return;
    }
    if (nodes_[n].atom == a_.lead) foldLatencyTime(n);  // MX.5: its `time` into its frames, as a `latency`'s
    if (nodes_[n].atom == a_.delayWhole && expandSmallDelay(n)) return;
    if (!isPure(sig)) {
      // T6.2: a `latency` of less than half a sample is a wire (the delay line's kernel reads at least 1 sample).
      // DY.1: first its `time` goes into the frames (latencyFrames: whole samples at the node's rate), so the kernel,
      // the latency rule and the response rule read one number.
      if (nodes_[n].atom == a_.latency) {
        foldLatencyTime(n);
        float f = 0.0f;
        if (lit(n, 1, f) && f < 0.5f && replaceNode(n, in(n, 0))) {
          ++st_.simplified;
          return;
        }
      }
      // A smoothed gain that starts at a literal target is that (pure) multiply (T4.x-fix-dsp): rewritten here, it
      // goes on as the pure atom it became.
      if ((nodes_[n].atom == a_.gain || nodes_[n].atom == a_.gainAdd) && simplify(n)) return;
      if (!isPure(sigOf(nodes_[n].atom))) {
        if (!cyclic_[n] && nodes_[n].nOut > 0) facts_[out(n)] = atomFacts(n);
        // MO.2a: two z1 of the same value (and init) hold the same sample at every frame — from the first (both start
        // at init) and at every reset (both reset to it): one register. (A Math program's y[-1] and y[-2] = z1(z1(y)).)
        if (nodes_[n].atom == a_.z1 && opt_.mergeDelays) cse(n);
        return;
      }
      if (fold(n)) return;
      if (nodes_[n].nOut > 0 && !cyclic_[n]) facts_[out(n)] = atomFacts(n);
      cse(n);
      return;
    }
    if (fold(n)) return;
    if (simplify(n)) return;
    if (opt_.sinkSelects && sinkSelect(n)) return;
    if (equalChannels(n)) return;
    if (nodes_[n].nOut > 0 && !cyclic_[n]) facts_[out(n)] = atomFacts(n);
    cse(n);
  }

  bool fold(uint32_t n) {
    const WNode& w = nodes_[n];
    if (w.atom == a_.sr) {
      if (opt_.sampleRate <= 0.0) return false;
      // TMM.6: inside an oversample(n) region sr is n·sr.
      const double sr = opt_.sampleRate * tp_.factorOf(w.origin.region);
      if (!replaceNode(n, literal(Constant::real(sr), hashMix(w.key, 0xF01D), w.origin))) return false;
      ++st_.folded;
      return true;
    }
    if (w.nIn > kMaxFoldPorts || w.nOut > kMaxFoldPorts || w.nOut == 0) return false;
    float ins[kMaxFoldPorts], outs[kMaxFoldPorts];
    for (uint32_t i = 0; i < w.nIn; ++i)  // first: most nodes have a computed input and stop here
      if (!lit(n, i, ins[i])) return false;
    if (!detail::foldPureAtom(w.atom, ins, w.nIn, outs, w.nOut)) return false;
    // Literals are finite (Patch::validate); an inf/NaN result stays a computation (same value at runtime).
    for (uint32_t j = 0; j < w.nOut; ++j)
      if (outT_[out(n, j)].kind == Kind::Real && !std::isfinite(outs[j])) return false;
    bool all = true;
    for (uint32_t j = 0; j < nodes_[n].nOut; ++j) {
      const uint32_t o = out(n, j);
      const Constant c = outT_[o].kind == Kind::Bool ? Constant::boolean(dsp::maskIsTrue(outs[j]))
                                                     : Constant::real(static_cast<double>(outs[j]));
      const uint32_t lp = literal(c, hashMix(nodes_[n].key, 0xF01D + j), nodes_[n].origin);
      all &= replace(o, lp);
    }
    if (!all) return false;  // partially folded (refused by a type guard): the node stays
    nodes_[n].replaced = true;
    ++st_.folded;
    return true;
  }

  bool simplified(bool done) {
    if (done) ++st_.simplified;
    return done;
  }

  // True if n was replaced; a rewrite in place returns false (the node then goes on to CSE as its new self).
  bool simplify(uint32_t n) {
    const A& A_ = a_;
    const AtomId at = nodes_[n].atom;
    const uint32_t a = nodes_[n].nIn > 0 ? in(n, 0) : kNone;
    const uint32_t b = nodes_[n].nIn > 1 ? in(n, 1) : kNone;
    const auto ownerAtom = [&](uint32_t d, AtomId want) {
      return d != kNone && nodes_[owner(d)].kind == NodeKind::Atom && nodes_[owner(d)].atom == want &&
             !nodes_[owner(d)].replaced;
    };
    const float kPosZero = 0.0f, kNegZero = -0.0f;

    if (at == A_.add) {
      for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t x = k == 0 ? a : b;
        if (x == kNone) continue;
        if (litIs(n, 1 - k, kNegZero) || (litIs(n, 1 - k, kPosZero) && factsOf(x).signClear))
          if (replaceNode(n, x)) return simplified(true);
      }
      // MX.9: x + (−y) → x − y (either side). A product on the other side is left to the fusion pass (one muladd).
      for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t x = k == 0 ? a : b, y = k == 0 ? b : a;
        if (x == kNone || !ownerAtom(y, A_.neg) || in(owner(y), 0) == kNone || ownerAtom(x, A_.mul)) continue;
        rewrite(n, A_.sub, {x, in(owner(y), 0)});
        ++st_.simplified;
        return simplify(n);
      }
      return false;
    }
    if (at == A_.sub) {
      if (a != kNone && (litIs(n, 1, kPosZero) || (litIs(n, 1, kNegZero) && factsOf(a).signClear)))
        return simplified(replaceNode(n, a));
      if (a != kNone && ownerAtom(b, A_.neg) && in(owner(b), 0) != kNone) {  // MX.9: x − (−y) → x + y
        rewrite(n, A_.add, {a, in(owner(b), 0)});
        ++st_.simplified;
        return simplify(n);
      }
      return false;
    }
    if (at == A_.lt || at == A_.le || at == A_.gt || at == A_.ge) return simplifyCompare(n);
    if (at == A_.mul) {
      if (ownerAtom(a, A_.neg) && ownerAtom(b, A_.neg) && in(owner(a), 0) != kNone && in(owner(b), 0) != kNone) {
        rewrite(n, A_.mul, {in(owner(a), 0), in(owner(b), 0)});  // MX.9: (−x) · (−y) → x · y
        ++st_.simplified;
        return simplify(n);
      }
      for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t x = k == 0 ? a : b;
        if (x == kNone) continue;
        if (litIs(n, 1 - k, 1.0f) && replaceNode(n, x)) return simplified(true);
        if (litIs(n, 1 - k, -1.0f)) {
          rewrite(n, A_.neg, {x});
          ++st_.simplified;
          return simplify(n);
        }
        float z;
        if (lit(n, 1 - k, z) && z == 0.0f && factsOf(x).finite && factsOf(x).signClear) {
          const uint32_t zp = in(n, 1 - k);
          const uint32_t lp = zp != kNone ? zp : literal(Constant::real(z), hashMix(nodes_[n].key, 0x2E50), nodes_[n].origin);
          if (replaceNode(n, lp)) return simplified(true);
        }
      }
      return false;
    }
    if (at == A_.gain || at == A_.gainAdd) {
      const bool add = at == A_.gainAdd;
      const uint32_t gi = add ? 2u : 1u;
      float gv, sv;
      if (!lit(n, gi + 2, sv) || !(sv >= 0.5f) || !lit(n, gi, gv) || in(n, gi) == kNone) return false;
      const uint32_t x = in(n, gi - 1);
      if (x == kNone) return false;
      if (!add) {
        rewrite(n, A_.mul, {x, in(n, gi)});
        ++st_.simplified;
        return simplify(n);
      }
      const uint32_t acc = in(n, 0);
      if (acc == kNone) return false;
      if (gv == 0.0f && replaceNode(n, acc)) return simplified(true);
      rewrite(n, A_.muladd, {x, in(n, gi), acc});
      ++st_.simplified;
      return false;
    }
    if (at == A_.div) {
      float c;
      if (a == kNone || !lit(n, 1, c)) return false;
      if (c == 1.0f) return simplified(replaceNode(n, a));
      if (c == -1.0f) {
        rewrite(n, A_.neg, {a});
        ++st_.simplified;
        return simplify(n);
      }
      int e = 0;
      const float m = std::frexp(c, &e);
      const float r = 1.0f / c;
      if ((m == 0.5f || m == -0.5f) && std::isnormal(c) && std::isnormal(r)) {
        rewrite(n, A_.mul, {a, literal(Constant::real(r), hashMix(nodes_[n].key, 0x1DC0), nodes_[n].origin)});
        ++st_.simplified;
        return false;
      }
      return false;
    }
    if (at == A_.pow) {
      if (a == kNone) return false;
      if (litIs(n, 1, 1.0f)) return simplified(replaceNode(n, a));
      if (litIs(n, 1, 2.0f)) {  // afn
        rewrite(n, A_.mul, {a, a});
        ++st_.simplified;
        return false;
      }
      return false;
    }
    if (at == A_.neg || at == A_.not_) {
      if (ownerAtom(a, at)) return simplified(replaceNode(n, in(owner(a), 0)));
      return false;
    }
    if (at == A_.abs) {
      if (ownerAtom(a, A_.abs)) return simplified(replaceNode(n, a));
      if (a != kNone && factsOf(a).signClear) return simplified(replaceNode(n, a));  // MX.9: |x| of an x whose sign bit is clear
      if (ownerAtom(a, A_.neg) && in(owner(a), 0) != kNone) {
        rewrite(n, A_.abs, {in(owner(a), 0)});
        ++st_.simplified;
        return simplify(n);
      }
      return false;
    }
    if (at == A_.min || at == A_.max) {
      if (a != kNone && a == b) return simplified(replaceNode(n, a));
      // MX.9: max(c, x) → x when x is never below the literal c. Exact with the literal FIRST only: max is
      // a > b ? a : b, so an equal x (a zero of the other sign too) and a NaN x come out as x either way.
      float c = 0.0f;
      if (at == A_.max && b != kNone && lit(n, 0, c) && !std::isnan(c) && factsOf(b).least >= c) return simplified(replaceNode(n, b));
      return false;
    }
    if (at == A_.and_ || at == A_.or_ || at == A_.xor_) {
      if (a != kNone && a == b) {
        if (at == A_.xor_)
          return simplified(replaceNode(n, literal(Constant::boolean(false), hashMix(nodes_[n].key, 0xB00), nodes_[n].origin)));
        return simplified(replaceNode(n, a));
      }
      for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t x = k == 0 ? a : b;
        bool c;
        if (x == kNone || !litBool(n, 1 - k, c)) continue;
        const bool identity = at == A_.and_ ? c : !c;  // x && true, x || false, x ^^ false
        if (identity) return simplified(replaceNode(n, x));
        if (at == A_.xor_) {  // x ^^ true
          rewrite(n, A_.not_, {x});
          ++st_.simplified;
          return simplify(n);
        }
        // x && false → false, x || true → true
        if (replaceNode(n, literal(Constant::boolean(c), hashMix(nodes_[n].key, 0xB01), nodes_[n].origin)))
          return simplified(true);
      }
      return false;
    }
    if (at == A_.select) {
      const uint32_t x = in(n, 1), y = in(n, 2);
      bool c;
      if (litBool(n, 0, c)) {
        const uint32_t pick = c ? x : y;
        if (pick != kNone && replaceNode(n, pick)) return simplified(true);
        return simplified(replaceByTypedLiteral(n, pick, c ? 1u : 2u));
      }
      if (x != kNone && x == y) return simplified(replaceNode(n, x));
      return false;
    }
    if (at == A_.mux) {
      // MO.2c: mux(gate_to_real(b), x, y) → select(b, y, x): the index is exactly 0 or 1, so the mux picks y where b
      // holds and x elsewhere — one blend on the mask instead of a convert, a compare and a blend (Math's if(c, x, y)).
      if (nodes_[n].nIn == 3 && ownerAtom(a, A_.gateToReal) && in(n, 1) != kNone && in(n, 2) != kNone) {
        const uint32_t bb = in(owner(a), 0);
        if (bb != kNone && outT_[bb].kind == Kind::Bool && outT_[bb].width == outT_[out(n)].width) {
          const uint32_t x = in(n, 1), y = in(n, 2);
          rewrite(n, A_.select, {bb, y, x});
          return simplified(true);
        }
      }
      float idx;
      if (!lit(n, 0, idx)) return false;
      const uint32_t k = detail::muxPick(idx, nodes_[n].nIn - 1u);
      const uint32_t pick = in(n, 1 + k);
      if (pick != kNone && replaceNode(n, pick)) return simplified(true);
      return simplified(replaceByTypedLiteral(n, pick, 1 + k));
    }
    if (at == A_.channel) {
      if (a == kNone) return false;
      if (outT_[a].width == kWidthMono) return simplified(replaceNode(n, a));
      float idx;
      if (!ownerAtom(a, A_.pack) || !lit(n, 1, idx) || !(idx >= 0.0f) || idx != std::floor(idx)) return false;
      const uint32_t pk = owner(a);
      uint32_t base = 0;
      for (uint32_t i = 0; i < nodes_[pk].nIn; ++i) {
        const uint32_t x = in(pk, i);
        const uint32_t w = x == kNone ? 1u : outT_[x].width;
        if (static_cast<float>(base) == idx && w == 1 && x != kNone) return simplified(replaceNode(n, x));
        base += w;
        if (static_cast<float>(base) > idx) break;
      }
      return false;
    }
    const AtomSignature& sig = sigOf(at);
    if (isVoiceReducer(sig) && a != kNone && outT_[a].poly == Poly::Global) return simplified(replaceNode(n, a));
    return false;
  }

  // MX.9: a comparison against a literal (lt / le / gt / ge; the literal on either side).
  bool simplifyCompare(uint32_t n) {
    const A& A_ = a_;
    const AtomId at = nodes_[n].atom;
    float c = 0.0f;
    uint32_t x = kNone;
    // As `x OP c`: with the literal first, a < b is b > a.
    bool less = at == A_.lt || at == A_.le, strict = at == A_.lt || at == A_.gt;
    if (lit(n, 1, c) && in(n, 0) != kNone) {
      x = in(n, 0);
    } else if (lit(n, 0, c) && in(n, 1) != kNone) {
      x = in(n, 1);
      less = !less;
    } else {
      return false;
    }
    if (std::isnan(c)) return false;
    // x < c, x ≤ c: never, when x is not below a bound at / above c (NaN compares false too).
    const float least = factsOf(x).least;
    if (less && (strict ? least >= c : least > c))
      return simplified(replaceNode(n, literal(Constant::boolean(false), hashMix(nodes_[n].key, 0xB02), nodes_[n].origin)));
    const auto atomOf = [&](uint32_t d, AtomId want) {
      return d != kNone && nodes_[owner(d)].kind == NodeKind::Atom && nodes_[owner(d)].atom == want && !nodes_[owner(d)].replaced;
    };
    const auto gate = [&](uint32_t d) { return atomOf(d, A_.gateToReal) ? in(owner(d), 0) : kNone; };
    // The comparison splits 0 from 1: on a value that is exactly 0 or 1 it is the gate (greater) or its inverse.
    const bool splits = strict == !less ? (c >= 0.0f && c < 1.0f) : (c > 0.0f && c <= 1.0f);  // x > c, x ≤ c : x ≥ c, x < c
    if (!splits) return false;
    if (const uint32_t g = gate(x); g != kNone) {
      if (!less) return simplified(replaceNode(n, g));
      rewrite(n, A_.not_, {g});
      ++st_.simplified;
      return simplify(n);
    }
    if (!less && (atomOf(x, A_.min) || atomOf(x, A_.max))) {  // min of two gates is their and, max their or
      const uint32_t m = owner(x);
      const uint32_t g0 = gate(in(m, 0)), g1 = gate(in(m, 1));
      if (g0 == kNone || g1 == kNone) return false;
      rewrite(n, nodes_[m].atom == A_.min ? A_.and_ : A_.or_, {g0, g1});
      ++st_.simplified;
      return simplify(n);
    }
    return false;
  }

  // ---- select sinking ---------------------------------------------------------------------------------------------
  //
  // f(…, select(c, a, b), …) → select(c, f(…, a, …), f(…, b, …)) (and the same through mux), when that lowers the
  // rate of f: the copies only see the arms and f's other inputs, so with param-rate arms and other inputs they run
  // once per block per arm, and only the select stays per sample. Arms that are themselves selects/mux are expanded
  // the same way (nested `a ? x : b ? y : z`), up to kMaxSinkLeaves copies. Exact: f is a pure, stateless,
  // element-wise kernel, so it gives the same value whichever arm is picked (NaN and signed zeros included), and
  // evaluating it on every arm has no effect (no state is skipped or advanced, no side effect, FP exceptions are
  // masked). The M1 review's M16: adsr's `1 − exp(−1/max(time·sr, 1))` with `time = attacking ? a : gate ? d : r`
  // becomes three per-block exps and two per-sample selects instead of one exp per voice-sample.
  static constexpr uint32_t kMaxSinkLeaves = 16;

  // An alive select/mux whose arms can carry a sunk f (all connected, mono, not on a cycle).
  bool sinkableSelect(uint32_t d) {
    if (d == kNone) return false;
    const uint32_t s = owner(d);
    const WNode& w = nodes_[s];
    if (!w.alive || w.replaced || w.kind != NodeKind::Atom || (w.atom != a_.select && w.atom != a_.mux)) return false;
    if (w.nOut != 1 || outT_[d].width != kWidthMono || (s < cyclic_.size() && cyclic_[s])) return false;
    for (uint32_t i = 1; i < w.nIn; ++i) {
      const uint32_t x = in(s, i);
      if (x == kNone || outT_[x].width != kWidthMono) return false;
    }
    return true;
  }

  // The leaves of the arm tree under select/mux port d whose own rate is above `limit` get expanded; returns
  // false when there are more than kMaxSinkLeaves leaves. `top` is the highest leaf rate.
  bool sinkLeaves(uint32_t d, Rate limit, uint32_t& leaves, Rate& top) {
    const uint32_t s = owner(d);
    for (uint32_t i = 1; i < nodes_[s].nIn; ++i) {
      const uint32_t x = in(s, i);
      if (outT_[x].rate > limit && sinkableSelect(x)) {
        if (!sinkLeaves(x, limit, leaves, top)) return false;
        continue;
      }
      if (++leaves > kMaxSinkLeaves) return false;
      top = maxRate(top, outT_[x].rate);
    }
    return true;
  }

  // f's output type for the given input drivers (refineRates' rule; mono).
  PortType sunkType(uint32_t n, std::span<const uint32_t> ins) const {
    const AtomSignature& sig = sigOf(nodes_[n].atom);
    Rate r = Rate::Const;
    Poly p = Poly::Global;
    for (uint32_t d : ins)
      if (d != kNone) {
        r = maxRate(r, outT_[d].rate);
        if (outT_[d].poly == Poly::Voice) p = Poly::Voice;
      }
    const Rate declared = sig.outputs[0].type.rate;
    return portType(outT_[out(n)].kind, declared == Rate::Infer ? r : maxRate(r, declared), p, kWidthMono);
  }

  // f (node n's atom and inputs) with input `slot` driven by d: a select/mux of copies if d is an expanded select,
  // else one copy. Returns the new out-port. (addNode reallocates nodes_: no references into it are held.)
  uint32_t sinkBuild(uint32_t n, uint32_t slot, uint32_t d, Rate limit, uint32_t& salt) {
    const uint64_t key = hashMix(nodes_[n].key, 0x5E1EC7000ull + salt++);
    const NodeOrigin origin = nodes_[n].origin;
    const Kind kind = outT_[out(n)].kind;
    std::vector<uint32_t> ins;
    if (outT_[d].rate > limit && sinkableSelect(d)) {
      const uint32_t s = owner(d);
      const AtomId selAtom = nodes_[s].atom;
      const uint32_t nArms = nodes_[s].nIn;
      std::vector<uint32_t> arms(nArms);
      for (uint32_t i = 0; i < nArms; ++i) arms[i] = in(s, i);
      ins.assign(nArms, kNone);
      ins[0] = arms[0];
      Rate r = arms[0] != kNone ? outT_[arms[0]].rate : Rate::Const;
      Poly p = arms[0] != kNone ? outT_[arms[0]].poly : Poly::Global;
      for (uint32_t i = 1; i < nArms; ++i) {
        ins[i] = sinkBuild(n, slot, arms[i], limit, salt);
        r = maxRate(r, outT_[ins[i]].rate);
        if (outT_[ins[i]].poly == Poly::Voice) p = Poly::Voice;
      }
      return out(addNode(NodeKind::Atom, selAtom, ins, 1, portType(kind, r, p, kWidthMono), key, origin));
    }
    const uint32_t nIn = nodes_[n].nIn;
    ins.resize(nIn);
    for (uint32_t i = 0; i < nIn; ++i) ins[i] = i == slot ? d : in(n, i);
    const PortType t = sunkType(n, ins);
    return out(addNode(NodeKind::Atom, nodes_[n].atom, ins, 1, t, key, origin));
  }

  bool sinkSelect(uint32_t n) {
    const WNode& w = nodes_[n];
    if (cyclic_[n] || w.nOut != 1 || w.nIn == 0 || w.atom == a_.select || w.atom == a_.mux) return false;
    const PortType ot = outT_[out(n)];
    if (ot.width != kWidthMono || ot.rate <= Rate::Param) return false;
    const KernelMapping& km = kernelMapping(w.atom);
    if (km.lowering != Lowering::Kernel) return false;
    const dsp::KernelInfo& ki = dsp::kernelInfo(km.kernel);
    if (ki.resource != dsp::Resource::None || ki.splRequired != 0 || ki.stateSize != 0) return false;
    for (const ArgMap& am : km.args)
      if (am.use != ArgUse::Input) return false;
    const Rate declared = sigOf(w.atom).outputs[0].type.rate;
    if (declared != Rate::Infer && declared >= ot.rate) return false;  // the copies could not run any less often
    const uint32_t nIn = w.nIn;
    for (uint32_t slot = 0; slot < nIn; ++slot) {
      const uint32_t d = in(n, slot);
      if (!sinkableSelect(d)) continue;
      // f's other inputs are shared by every copy; they must already be below f's rate.
      Rate others = Rate::Const;
      bool mono = true;
      for (uint32_t i = 0; i < nIn; ++i) {
        const uint32_t x = i == slot ? kNone : in(n, i);
        if (x == kNone) continue;
        others = maxRate(others, outT_[x].rate);
        mono &= outT_[x].width == kWidthMono;
      }
      if (!mono || others >= ot.rate) continue;
      // Expand the nested selects at f's rate (the per-sample ones); every leaf must end up below it.
      const Rate limit = static_cast<Rate>(static_cast<uint8_t>(ot.rate) - 1);
      uint32_t leaves = 0;
      Rate top = Rate::Const;
      if (!sinkLeaves(d, limit, leaves, top) || maxRate(top, others) >= ot.rate) continue;
      const auto firstNew = static_cast<uint32_t>(nodes_.size());
      uint32_t salt = 0;
      const uint32_t t = sinkBuild(n, slot, d, limit, salt);
      if (!replaceNode(n, t)) {  // a type guard refused it (the select's poly differs from f's): undo
        for (uint32_t m = firstNew; m < nodes_.size(); ++m) nodes_[m].alive = false;
        return false;
      }
      ++st_.sunk;
      return true;
    }
    return false;
  }

  // ---- equal channels ---------------------------------------------------------------------------------------------
  //
  // f(…, pack(x, x), …) → pack(y, y) with y = f(…, x, …), every other input mono or such a pack too: the scheduler runs
  // one op per channel, so equal channels would be worked out once each. The value keeps its width (the new pack), so
  // whatever reads it is unchanged, and the next element-wise reader follows in the next sweep. Exact: f is pure and
  // stateless (a `curve` reads its slot's data, the same for every channel).

  // The mono value every channel of `d` is, or kNone: `d` itself when mono or the one value a pack repeats.
  uint32_t oneChannel(uint32_t d) {
    if (outT_[d].width == kWidthMono) return d;
    const uint32_t s = owner(d);
    const WNode& w = nodes_[s];
    if (w.kind != NodeKind::Atom || w.atom != a_.pack || w.nIn == 0) return kNone;
    const uint32_t x = in(s, 0);
    if (x == kNone || outT_[x].width != kWidthMono) return kNone;
    for (uint32_t i = 1; i < w.nIn; ++i)
      if (in(s, i) != x) return kNone;
    return x;
  }

  bool equalChannels(uint32_t n) {
    const WNode& w = nodes_[n];
    if (cyclic_[n] || w.nOut != 1 || w.nIn == 0) return false;
    const PortType ot = outT_[out(n)];
    if (ot.width == kWidthMono || ot.width == kWidthInfer || ot.kind != Kind::Real) return false;
    const KernelMapping& km = kernelMapping(w.atom);
    if (km.lowering != Lowering::Kernel) return false;
    const dsp::KernelInfo& ki = dsp::kernelInfo(km.kernel);
    const bool curve = ki.resource == dsp::Resource::Curve;
    if ((ki.resource != dsp::Resource::None && !curve) || ki.stateSize != 0) return false;
    for (const ArgMap& am : km.args)
      if (am.use != ArgUse::Input && !(curve && am.use == ArgUse::Resource)) return false;
    std::vector<uint32_t> ins(w.nIn, kNone);
    for (uint32_t i = 0; i < w.nIn; ++i)
      if (const uint32_t d = in(n, i); d != kNone && (ins[i] = oneChannel(d)) == kNone) return false;
    // (Value copies: addNode grows the arrays.)
    const AtomId atom = w.atom;
    const uint64_t key = w.key;
    const NodeOrigin origin = w.origin;
    PortType mono = ot;
    mono.width = kWidthMono;
    const auto first = static_cast<uint32_t>(nodes_.size());
    const uint32_t y = out(addNode(NodeKind::Atom, atom, ins, 1, mono, hashMix(key, 0xE9C0), origin));
    ins.assign(ot.width, y);
    if (!replaceNode(n, out(addNode(NodeKind::Atom, a_.pack, ins, 1, ot, hashMix(key, 0xE9C1), origin)))) {
      for (uint32_t m = first; m < nodes_.size(); ++m) nodes_[m].alive = false;  // (never expected: the type is n's)
      return false;
    }
    ++st_.sunk;
    return true;
  }

  uint16_t cseRegion(uint32_t n) const {
    const WNode& w = nodes_[n];
    if (w.origin.region == 0) return 0;
    if (w.atom == a_.sr) return w.origin.region;
    for (uint32_t j = 0; j < w.nOut; ++j)
      if (outT_[w.firstOut + j].rate == Rate::Audio) return w.origin.region;
    return 0;
  }

  void cse(uint32_t n) {
    const WNode& w = nodes_[n];
    if (w.nOut == 0) return;
    const AtomSignature& sig = sigOf(w.atom);
    uint32_t d0 = w.nIn > 0 ? in(n, 0) : kNone, d1 = w.nIn > 1 ? in(n, 1) : kNone;
    const bool swap = sig.has(kCommutative) && w.atom != a_.min && w.atom != a_.max;
    if (swap && d1 < d0) std::swap(d0, d1);
    uint64_t h = hashMix(hashMix(0xA70Aull, w.atom), (static_cast<uint64_t>(w.nIn) << 16) | w.nOut);
    h = hashMix(h, d0);
    h = hashMix(h, d1);
    for (uint32_t i = 2; i < w.nIn; ++i) h = hashMix(h, in(n, i));
    // TMM.6: an audio-rate value (and `sr`) of one oversample region is not the same value as another region's.
    const uint16_t region = cseRegion(n);
    h = hashMix(h, region);
    const uint32_t m = cse_.findOrInsert(h, n);
    if (m == kNone) return;
    const WNode& v = nodes_[m];
    if (!v.alive || v.replaced || v.kind != NodeKind::Atom || v.atom != w.atom || v.nIn != w.nIn || v.nOut != w.nOut ||
        cseRegion(m) != region)
      return;
    uint32_t e0 = v.nIn > 0 ? in(m, 0) : kNone, e1 = v.nIn > 1 ? in(m, 1) : kNone;
    if (swap && e1 < e0) std::swap(e0, e1);
    if (e0 != d0 || e1 != d1) return;
    for (uint32_t i = 2; i < w.nIn; ++i)
      if (in(m, i) != in(n, i)) return;
    // MO.2a: of two merged z1s the one with the smaller state key survives, whichever comes first in the patch, so a
    // text edit that reorders lines keeps the same state entry (its key) and the transfer finds it.
    if (w.atom == a_.z1 && w.nOut == 1 && nodes_[n].key < v.key && replace(out(m), out(n))) {
      nodes_[m].replaced = true;
      ++st_.merged;
      return;
    }
    for (uint32_t j = 0; j < w.nOut; ++j)
      if (!replace(out(n, j), out(m, j))) return;
    nodes_[n].replaced = true;
    ++st_.merged;
  }

  // ---- DCE ----------------------------------------------------------------------------------------------------------

  // AQ.8: whether instance `i` is, or is inside, a call that writes no displays (OptimiseOptions::untapped).
  bool untapped(uint32_t i) const noexcept {
    if (opt_.untapped.empty() || i >= tp_.instances.size()) return false;
    for (; tp_.instances[i].parent != kNone; i = tp_.instances[i].parent)
      if (tp_.instances[i].parent == 0) {
        const NodeId call = tp_.instances[0].patch->node(tp_.instances[i].callNode).id;
        return std::find(opt_.untapped.begin(), opt_.untapped.end(), call) != opt_.untapped.end();
      }
    return false;
  }

  void eliminateDead() {
    const auto n = static_cast<uint32_t>(nodes_.size());
    live_.assign(n, 0);
    stack_.clear();
    std::vector<uint8_t> solveLive(solveMembers_.size(), 0);
    auto mark = [&](uint32_t v) {
      if (live_[v] || !nodes_[v].alive) return;
      live_[v] = 1;
      stack_.push_back(v);
    };
    for (uint32_t v = 0; v < n; ++v) {
      const WNode& w = nodes_[v];
      if (!w.alive) continue;
      const bool root = w.kind == NodeKind::Output || w.kind == NodeKind::Export || w.kind == NodeKind::Param ||
                        w.kind == NodeKind::Input ||
                        (w.kind == NodeKind::Atom && sigOf(w.atom).has(kSideEffect) &&
                         !(untapped(w.origin.instance) && displayTap(w.atom)));
      if (root) mark(v);
    }
    while (!stack_.empty()) {
      const uint32_t v = stack_.back();
      stack_.pop_back();
      const WNode& w = nodes_[v];
      if ((w.kind == NodeKind::Unknown || w.kind == NodeKind::Equation) && w.payload < solveLive.size() &&
          !solveLive[w.payload]) {
        solveLive[w.payload] = 1;
        for (uint32_t m : solveMembers_[w.payload]) mark(m);
      }
      for (uint32_t i = 0; i < w.nIn; ++i)
        if (const uint32_t d = in(v, i); d != kNone) mark(owner(d));
    }
    for (uint32_t v = 0; v < n; ++v)
      if (nodes_[v].alive && !live_[v]) {
        nodes_[v].alive = false;
        if (!nodes_[v].replaced) ++st_.removed;
      }
  }

  // ---- pass 2: rate refinement ------------------------------------------------------------------------------------

  void refineRates() {
    computeOrder();
    for (const uint32_t n : order_) {
      const WNode& w = nodes_[n];
      if (cyclic_[n] || w.kind != NodeKind::Atom || w.nIn == 0) continue;
      const AtomSignature& sig = sigOf(w.atom);
      if (!isPure(sig)) continue;
      Rate r = Rate::Const;
      for (uint32_t i = 0; i < w.nIn; ++i)
        if (const uint32_t d = in(n, i); d != kNone) r = maxRate(r, outT_[d].rate);
      for (uint32_t j = 0; j < w.nOut; ++j) {
        const Rate declared = sig.outputs[std::min<size_t>(j, sig.outputs.size() - 1)].type.rate;
        const Rate rj = declared == Rate::Infer ? r : maxRate(r, declared);
        PortType& t = outT_[out(n, j)];
        if (rj < t.rate) {
          t.rate = rj;
          ++st_.ratesLowered;
        }
      }
    }
  }

  // ---- pass 3: fusion -----------------------------------------------------------------------------------------------

  uint32_t fuse() {
    const auto n0 = static_cast<uint32_t>(nodes_.size());
    std::vector<uint32_t> uses(outT_.size(), 0);
    for (uint32_t v = 0; v < n0; ++v)
      if (nodes_[v].alive)
        for (uint32_t i = 0; i < nodes_[v].nIn; ++i)
          if (const uint32_t d = in(v, i); d != kNone) ++uses[d];
    uint32_t fused = 0;
    for (uint32_t v = 0; v < n0; ++v) {
      if (!nodes_[v].alive || nodes_[v].replaced || nodes_[v].kind != NodeKind::Atom) continue;
      if (nodes_[v].atom == a_.sub) {  // MX.10: c − x·K → muladd(x, −K, c) for a literal K (−(x·K) = x·(−K) exactly)
        const uint32_t c = in(v, 0), m = in(v, 1), o = out(v);
        if (c == kNone || m == kNone || uses[m] != 1) continue;
        const uint32_t mn = owner(m);
        if (nodes_[mn].kind != NodeKind::Atom || nodes_[mn].atom != a_.mul || nodes_[mn].replaced) continue;
        if (nodes_[mn].origin.region != nodes_[v].origin.region || !(outT_[m] == outT_[o])) continue;
        for (uint32_t k = 0; k < 2; ++k) {
          const uint32_t kk = in(mn, k), x = in(mn, 1 - k);
          if (kk == kNone || x == kNone || nodes_[owner(kk)].kind != NodeKind::Const) continue;
          const Constant& lit = consts_[nodes_[owner(kk)].payload];
          if (lit.kind != Kind::Real) continue;
          const uint32_t neg = literal(Constant::real(-lit.value()), hashMix(nodes_[v].key, 0x5B7A), nodes_[v].origin);
          const uint32_t ins[3] = {x, neg, c};
          const uint32_t f = addNode(NodeKind::Atom, a_.muladd, ins, 1, outT_[o], nodes_[v].key, nodes_[v].origin);
          if (!replaceNode(v, out(f))) {
            nodes_[f].alive = false;
            continue;
          }
          uses.resize(outT_.size(), 0);
          ++fused;
          ++st_.fused;
          break;
        }
        continue;
      }
      if (nodes_[v].atom != a_.add) continue;
      const uint32_t o = out(v);
      for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t m = in(v, k), c = in(v, 1 - k);
        if (m == kNone || c == kNone || uses[m] != 1) continue;
        const uint32_t mn = owner(m);
        if (nodes_[mn].kind != NodeKind::Atom || nodes_[mn].atom != a_.mul || nodes_[mn].replaced) continue;
        if (nodes_[mn].origin.region != nodes_[v].origin.region) continue;  // TMM.6: each stays at its own rate
        if (!(outT_[m] == outT_[o])) continue;  // a hoisted (lower-rate) product stays a separate op
        const uint32_t x = in(mn, 0), y = in(mn, 1);
        if (x == kNone || y == kNone) continue;
        const uint32_t ins[3] = {x, y, c};
        const uint32_t f = addNode(NodeKind::Atom, a_.muladd, ins, 1, outT_[o], nodes_[v].key, nodes_[v].origin);
        if (!replaceNode(v, out(f))) {
          nodes_[f].alive = false;
          continue;
        }
        uses.resize(outT_.size(), 0);
        ++fused;
        ++st_.fused;
        break;
      }
    }
    return fused;
  }

  // ---- pass 2b (MO.2a): recurrences -----------------------------------------------------------------------------------
  // optimise.h "Recurrences". Per feedback SCC (every edge counted, delayed ones too): each value's ARRIVAL in an
  // iteration of the loop (latency units: an arithmetic op 4, neg 1, a z1 0, anything else 12), a delayed input's
  // output arriving one iteration period T before its input (pass 1 with those outputs at 0 gives T; pass 2 the
  // arrivals), values from outside the SCC EARLY. Every maximal linear tree inside the SCC (add, sub, neg, mul and
  // muladd with an early factor; a node is absorbed into its consumer when that is its only use, a linear op of the same
  // SCC) is expanded to Σ ± (Π early factors) · leaf; the late leaves' coefficients and the early part are new nodes
  // outside the loop (rate refinement puts them where their inputs are: Control for knobs, a vectorised Block for audio-
  // rate inputs), and the late leaves are added last, one muladd each, in the order they arrive. Applied when that
  // arrives earlier than the tree did.

  static constexpr int32_t kEarly = std::numeric_limits<int32_t>::min() / 4;
  struct Term {
    int sign = 1;
    uint32_t f[3] = {kNone, kNone, kNone};  // early factors (out-ports)
    uint8_t nf = 0;
    uint32_t leaf = kNone;                  // out-port
  };

  bool linearAtom(AtomId a) const noexcept { return a == a_.add || a == a_.sub || a == a_.neg || a == a_.mul || a == a_.muladd; }
  int32_t latencyOf(uint32_t v) const noexcept {
    const WNode& w = nodes_[v];
    if (w.kind != NodeKind::Atom) return 0;
    if (w.atom == a_.z1) return 0;
    if (w.atom == a_.neg) return 1;
    if (w.atom == a_.mul && fusedLater(v)) return 0;  // pass 3 makes it one muladd with its add
    if (linearAtom(w.atom)) return 4;
    return 12;
  }
  // Whether pass 3 (fuse) will fold this mul into its consumer: its only use, an add (or a sub of it by a literal
  // factor), of the same type.
  bool fusedLater(uint32_t v) const noexcept {
    const uint32_t o = out(v);
    if (!opt_.fuseMulAdd || o >= rcUses_.size() || rcUses_[o] != 1) return false;
    const uint32_t u = rcUser_[o];
    if (u >= nodes_.size() || nodes_[u].kind != NodeKind::Atom || !(outT_[out(u)] == outT_[o])) return false;
    if (nodes_[u].atom == a_.add) return true;
    if (nodes_[u].atom != a_.sub || nodes_[u].nIn < 2 || drv_[nodes_[u].firstIn + 1] != o) return false;
    for (uint32_t k = 0; k < 2; ++k)
      if (const uint32_t d = drv_[nodes_[v].firstIn + k]; d != kNone && nodes_[owner(d)].kind == NodeKind::Const) return true;
    return false;
  }
  bool realMono(uint32_t port) const noexcept { return outT_[port].kind == Kind::Real && outT_[port].width == kWidthMono; }

  // Tarjan over every edge (delayed ones too): rcScc_[v] = its SCC, rcLoop_[scc] = the SCC is a loop.
  void loopSccs() {
    const auto n = static_cast<uint32_t>(nodes_.size());
    std::vector<uint32_t> begin(n + 1, 0), adj;
    for (uint32_t v = 0; v < n; ++v)
      if (nodes_[v].alive)
        for (uint32_t i = 0; i < nodes_[v].nIn; ++i)
          if (const uint32_t d = in(v, i); d != kNone && nodes_[owner(d)].alive) ++begin[owner(d) + 1];
    for (uint32_t v = 0; v < n; ++v) begin[v + 1] += begin[v];
    adj.resize(begin[n]);
    std::vector<uint32_t> fill(begin.begin(), begin.end() - 1);
    std::vector<uint8_t> self(n, 0);
    for (uint32_t v = 0; v < n; ++v)
      if (nodes_[v].alive)
        for (uint32_t i = 0; i < nodes_[v].nIn; ++i)
          if (const uint32_t d = in(v, i); d != kNone && nodes_[owner(d)].alive) {
            adj[fill[owner(d)]++] = v;
            if (owner(d) == v) self[v] = 1;
          }
    rcScc_.assign(n, kNone);
    rcLoop_.clear();
    std::vector<uint32_t> index(n, kNone), low(n, 0), stk, call;
    std::vector<uint8_t> on(n, 0);
    std::vector<uint32_t> edge(n, 0);
    uint32_t next = 0;
    for (uint32_t s = 0; s < n; ++s) {
      if (!nodes_[s].alive || index[s] != kNone) continue;
      call.push_back(s);
      index[s] = low[s] = next++;
      stk.push_back(s), on[s] = 1, edge[s] = begin[s];
      while (!call.empty()) {
        const uint32_t v = call.back();
        if (edge[v] < begin[v + 1]) {
          const uint32_t w = adj[edge[v]++];
          if (index[w] == kNone) {
            index[w] = low[w] = next++;
            stk.push_back(w), on[w] = 1, edge[w] = begin[w];
            call.push_back(w);
          } else if (on[w]) {
            low[v] = std::min(low[v], index[w]);
          }
          continue;
        }
        call.pop_back();
        if (!call.empty()) low[call.back()] = std::min(low[call.back()], low[v]);
        if (low[v] == index[v]) {
          const auto id = static_cast<uint32_t>(rcLoop_.size());
          uint32_t size = 0, w;
          do {
            w = stk.back();
            stk.pop_back();
            on[w] = 0;
            rcScc_[w] = id;
            ++size;
          } while (w != v);
          rcLoop_.push_back(size > 1 || self[v] ? 1 : 0);
        }
      }
    }
  }

  bool late(uint32_t port, uint32_t scc) const noexcept {
    const uint32_t v = owner(port);
    return v < rcScc_.size() && rcScc_[v] == scc;
  }

  // Whether node v (a linear op of a loop) is absorbed into its single consumer, a linear op of the same SCC.
  bool absorbed(uint32_t v) const noexcept {
    const uint32_t o = out(v);
    if (o >= rcUses_.size() || rcUses_[o] != 1) return false;
    const uint32_t u = rcUser_[o];
    return u < rcScc_.size() && rcScc_[u] == rcScc_[v] && nodes_[u].kind == NodeKind::Atom && linearAtom(nodes_[u].atom) &&
           realMono(out(u)) && outT_[out(u)].poly == outT_[o].poly;
  }

  bool expand(uint32_t port, int sign, Term base, uint32_t root, uint32_t scc, std::vector<Term>& terms, int depth) {
    if (terms.size() > 24 || depth > 48) return false;
    const uint32_t v = owner(port);
    const bool inTree = late(port, scc) && nodes_[v].kind == NodeKind::Atom && linearAtom(nodes_[v].atom) && realMono(port) &&
                        nodes_[v].nOut == 1 && (v == root || absorbed(v));
    auto leaf = [&](uint32_t p, int s) {
      Term t = base;
      t.sign = s, t.leaf = p;
      terms.push_back(t);
      return true;
    };
    if (!inTree) return leaf(port, sign);
    const AtomId a = nodes_[v].atom;
    const uint32_t x = in(v, 0), y = nodes_[v].nIn > 1 ? in(v, 1) : kNone;
    if (x == kNone || (a != a_.neg && y == kNone)) return leaf(port, sign);
    if (a == a_.add) return expand(x, sign, base, root, scc, terms, depth + 1) && expand(y, sign, base, root, scc, terms, depth + 1);
    if (a == a_.sub) return expand(x, sign, base, root, scc, terms, depth + 1) && expand(y, -sign, base, root, scc, terms, depth + 1);
    if (a == a_.neg) return expand(x, -sign, base, root, scc, terms, depth + 1);
    // mul / muladd: the product part with an early factor distributes; two late factors are a leaf (of a mul; a muladd
    // whose product is late is left as it is)
    const bool ex = !late(x, scc), ey = !late(y, scc);
    if (a == a_.muladd && in(v, 2) == kNone) return leaf(port, sign);
    if (!ex && !ey) return a == a_.mul ? leaf(port, sign) : false;
    if (base.nf >= 3) return false;
    Term t = base;
    t.f[t.nf++] = ex ? x : y;
    if (ex && ey) {  // (a muladd's early product: one early term)
      t.sign = sign, t.leaf = y;
      terms.push_back(t);
    } else if (!expand(ex ? y : x, sign, t, root, scc, terms, depth + 1)) {
      return false;
    }
    return a == a_.mul || expand(in(v, 2), sign, base, root, scc, terms, depth + 1);
  }

  uint32_t mkOp(AtomId atom, std::initializer_list<uint32_t> ins, uint32_t root, uint32_t& salt) {
    Rate r = Rate::Const;
    Poly p = Poly::Global;
    for (const uint32_t d : ins) {
      r = maxRate(r, outT_[d].rate);
      if (outT_[d].poly == Poly::Voice) p = Poly::Voice;
    }
    const std::vector<uint32_t> v(ins);
    const uint32_t nn = addNode(NodeKind::Atom, atom, v, 1, portType(Kind::Real, r, p, kWidthMono),
                                hashMix(nodes_[root].key, 0x4EA5 + salt++), nodes_[root].origin);
    return out(nn);
  }

  uint32_t reassociateLoops() {
    computeOrder();
    loopSccs();
    const auto n0 = static_cast<uint32_t>(nodes_.size());
    rcUses_.assign(outT_.size(), 0);
    rcUser_.assign(outT_.size(), kNone);
    for (uint32_t v = 0; v < n0; ++v)
      if (nodes_[v].alive)
        for (uint32_t i = 0; i < nodes_[v].nIn; ++i)
          if (const uint32_t d = in(v, i); d != kNone) ++rcUses_[d], rcUser_[d] = v;
    auto inLoop = [&](uint32_t v) { return v < rcScc_.size() && rcScc_[v] != kNone && rcLoop_[rcScc_[v]] != 0; };
    bool any = false;
    for (uint32_t v = 0; v < n0 && !any; ++v) any = nodes_[v].alive && inLoop(v) && nodes_[v].kind == NodeKind::Atom && linearAtom(nodes_[v].atom);
    if (!any) return 0;
    // Arrivals (two passes: the period T, then delayed outputs one period before their inputs).
    std::vector<int32_t> arr(n0, kEarly);
    auto delayedIn = [&](uint32_t v, uint32_t i) {
      if (nodes_[v].kind != NodeKind::Atom) return false;
      const AtomSignature& sig = sigOf(nodes_[v].atom);
      return !sig.inputs.empty() && sig.inputs[specIndex(sig, i)].delayed;
    };
    int32_t period = 0;
    for (int pass = 0; pass < 2; ++pass) {
      std::vector<int32_t> prev = arr;
      for (const uint32_t v : order_) {
        if (!nodes_[v].alive || !inLoop(v)) continue;
        int32_t a = kEarly;
        bool delayed = false;
        for (uint32_t i = 0; i < nodes_[v].nIn; ++i) {
          const uint32_t d = in(v, i);
          if (d == kNone || rcScc_[owner(d)] != rcScc_[v]) continue;
          if (delayedIn(v, i)) {
            delayed = true;
            const int32_t at = pass == 0 ? 0 : (prev[owner(d)] == kEarly ? kEarly : prev[owner(d)] - period);
            a = std::max(a, std::min(at, 0) - latencyOf(v));
            continue;
          }
          a = std::max(a, arr[owner(d)]);
        }
        arr[v] = a == kEarly ? (delayed ? kEarly : 0) : a + latencyOf(v);
      }
      if (pass == 0)
        for (uint32_t v = 0; v < n0; ++v)
          if (nodes_[v].alive && inLoop(v))
            for (uint32_t i = 0; i < nodes_[v].nIn; ++i)
              if (const uint32_t d = in(v, i); d != kNone && delayedIn(v, i) && rcScc_[owner(d)] == rcScc_[v])
                period = std::max(period, arr[owner(d)]);
    }
    uint32_t rewritten = 0;
    for (const uint32_t r : std::vector<uint32_t>(order_)) {
      if (r >= n0 || !nodes_[r].alive || nodes_[r].replaced || !inLoop(r) || nodes_[r].kind != NodeKind::Atom) continue;
      if (!linearAtom(nodes_[r].atom) || nodes_[r].nOut != 1 || !realMono(out(r)) || absorbed(r)) continue;
      const uint32_t scc = rcScc_[r];
      std::vector<Term> terms;
      if (!expand(out(r), 1, Term{}, r, scc, terms, 0)) continue;
      auto arrOf = [&](uint32_t port) { const uint32_t o = owner(port); return o < arr.size() ? arr[o] : 0; };
      // Late leaves grouped (their coefficient terms), in arrival order; the early terms.
      std::vector<uint32_t> leaves;
      std::vector<Term> early;
      for (const Term& t : terms) {
        if (!late(t.leaf, scc)) {
          early.push_back(t);
          continue;
        }
        if (std::find(leaves.begin(), leaves.end(), t.leaf) == leaves.end()) leaves.push_back(t.leaf);
      }
      if (leaves.empty()) continue;
      std::stable_sort(leaves.begin(), leaves.end(), [&](uint32_t a, uint32_t b) { return arrOf(a) < arrOf(b); });
      int32_t now = kEarly;
      for (const uint32_t l : leaves) now = std::max(now, arrOf(l)) + 4;
      if (now >= arr[r]) continue;  // no shorter: left as written
      uint32_t salt = 0;
      auto product = [&](const Term& t) {
        uint32_t p = t.f[0];
        for (uint8_t k = 1; k < t.nf; ++k) p = mkOp(a_.mul, {p, t.f[k]}, r, salt);
        return p;
      };
      // The early part (its order is free: nothing in it waits on the loop).
      uint32_t acc = kNone;
      for (const Term& t : early) {
        if (t.nf == 0) {
          acc = acc == kNone ? (t.sign > 0 ? t.leaf : mkOp(a_.neg, {t.leaf}, r, salt))
                             : mkOp(t.sign > 0 ? a_.add : a_.sub, {acc, t.leaf}, r, salt);
          continue;
        }
        uint32_t k = product(t);
        if (t.sign < 0) k = mkOp(a_.neg, {k}, r, salt);
        acc = acc == kNone ? mkOp(a_.mul, {k, t.leaf}, r, salt) : mkOp(a_.muladd, {k, t.leaf, acc}, r, salt);
      }
      for (const uint32_t l : leaves) {
        // Its coefficient: the literal part summed, then the products.
        double lit = 0.0;
        uint32_t c = kNone;
        for (const Term& t : terms) {
          if (t.leaf != l) continue;
          if (t.nf == 0) {
            lit += t.sign;
            continue;
          }
          const uint32_t p = product(t);
          c = c == kNone ? (t.sign > 0 ? p : mkOp(a_.neg, {p}, r, salt)) : mkOp(t.sign > 0 ? a_.add : a_.sub, {c, p}, r, salt);
        }
        if (c == kNone) {
          if (lit == 1.0) {
            acc = acc == kNone ? l : mkOp(a_.add, {acc, l}, r, salt);
            continue;
          }
          if (lit == -1.0) {
            acc = acc == kNone ? mkOp(a_.neg, {l}, r, salt) : mkOp(a_.sub, {acc, l}, r, salt);
            continue;
          }
          if (lit == 0.0) continue;
          c = literal(Constant::real(lit), hashMix(nodes_[r].key, 0x4EA4), nodes_[r].origin);
        } else if (lit != 0.0) {
          c = mkOp(a_.add, {literal(Constant::real(lit), hashMix(nodes_[r].key, 0x4EA4), nodes_[r].origin), c}, r, salt);
        }
        acc = acc == kNone ? mkOp(a_.mul, {c, l}, r, salt) : mkOp(a_.muladd, {c, l, acc}, r, salt);
      }
      if (acc == kNone || !replaceNode(r, acc)) continue;
      // The new nodes: early ones outside the loop, the chain in it (arrivals for the roots after this one).
      rcScc_.resize(nodes_.size(), kNone);
      arr.resize(nodes_.size(), kEarly);
      int32_t at = kEarly;
      for (uint32_t v = n0; v < nodes_.size(); ++v) {
        if (rcScc_[v] != kNone || !nodes_[v].alive) continue;
        bool isLate = false;
        int32_t a = kEarly;
        for (uint32_t i = 0; i < nodes_[v].nIn; ++i)
          if (const uint32_t d = in(v, i); d != kNone && late(d, scc)) isLate = true, a = std::max(a, arrOf(d));
        if (!isLate) continue;
        rcScc_[v] = scc;
        arr[v] = at = a + latencyOf(v);
      }
      (void)at;
      ++rewritten;
      ++st_.reassociated;
    }
    return rewritten;
  }

  // ---- pass 2d (JF.2): phase wraps of bounded sums ----------------------------------------------------------------------
  // optimise.h "Phase wraps". frac(x) is min(x − floor(x), 0.99999994): every frac is in [0, 1) and finite. A value is
  // UNIT when it provably is in [0, 1) at every frame: a frac, a literal in [0, 1), a select of two unit values, a z1
  // of a unit value whose init is in [0, 1) — the greatest fixpoint, so a loop through z1s and fracs qualifies (by
  // induction over the frames). frac(a + b) with `a` unit and `b` anything becomes, with b' = frac(b) (unit; off the
  // chain: param rate is hoisted, audio rate computed beside it),
  //     x = a + b'  ∈ [0, 1.99999988]  (both < 1, the sum exactly representable below 2)
  //     select(x ≥ 1, x − 1, x)         (x − 1 is exact there; bit for bit frac(x))
  // A phase accumulator frac(y[−1] + inc) then has compare / subtract / blend on its loop-carried chain instead of
  // floor → subtract → min. Value-exact whenever b ∈ [0, 1) (frac(b) = b); otherwise frac(a + frac(b)) = frac(a + b) up
  // to the rounding of the sum, which the wrapped form makes smaller (b's integer part never enters it). b' is finite
  // whatever b is (frac of NaN / ±inf is finite), so no NaN can enter a loop that frac kept finite.
  uint32_t wrapPhases() {
    const auto n0 = static_cast<uint32_t>(nodes_.size());
    std::vector<uint8_t> unit(outT_.size(), 1);  // greatest fixpoint: start true, remove what fails
    auto unitIn = [&](uint32_t n, uint32_t i) {
      const uint32_t d = in(n, i);
      if (d != kNone) return unit[d] != 0;
      float v;
      return lit(n, i, v) && v >= 0.0f && v < 1.0f;
    };
    for (bool changed = true; changed;) {
      changed = false;
      for (uint32_t v = 0; v < n0; ++v) {
        const WNode& w = nodes_[v];
        if (w.nOut == 0) continue;
        bool u = false;
        if (w.alive && !w.replaced) {
          if (w.kind == NodeKind::Const) {
            const Constant& c = consts_[w.payload];
            u = c.kind == Kind::Real && c.value() >= 0.0 && c.value() < 1.0;
          } else if (w.kind == NodeKind::Atom && w.nOut == 1 && outT_[out(v)].kind == Kind::Real) {
            if (w.atom == a_.frac) u = true;
            else if (w.atom == a_.z1) u = unitIn(v, 0) && unitIn(v, 1);
            else if (w.atom == a_.select && w.nIn == 3) u = unitIn(v, 1) && unitIn(v, 2);
          }
        }
        for (uint32_t j = 0; j < w.nOut; ++j)
          if (!u && unit[out(v, j)] != 0) {
            unit[out(v, j)] = 0;
            changed = true;
          }
      }
    }
    std::vector<uint32_t> uses(outT_.size(), 0);
    for (uint32_t v = 0; v < n0; ++v)
      if (nodes_[v].alive)
        for (uint32_t i = 0; i < nodes_[v].nIn; ++i)
          if (const uint32_t d = in(v, i); d != kNone) ++uses[d];
    uint32_t rewritten = 0;
    for (uint32_t v = 0; v < n0; ++v) {
      if (!nodes_[v].alive || nodes_[v].replaced || nodes_[v].kind != NodeKind::Atom || nodes_[v].atom != a_.frac) continue;
      const uint32_t x = in(v, 0);
      if (x == kNone || uses[x] != 1) continue;
      const uint32_t an = owner(x);
      if (!nodes_[an].alive || nodes_[an].replaced || nodes_[an].kind != NodeKind::Atom || nodes_[an].atom != a_.add) continue;
      const PortType t = outT_[out(v)];
      if (!(outT_[x] == t) || t.kind != Kind::Real) continue;
      for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t a = in(an, k), b = in(an, 1 - k);
        if (a == kNone || b == kNone || !unit[a]) continue;
        const uint64_t key = nodes_[v].key;
        const NodeOrigin org = nodes_[v].origin;  // a copy: addNode below grows nodes_ (AQ.13)
        uint32_t bw = b;
        if (!unit[b]) {  // b' = frac(b): unit
          const uint32_t ins[1] = {b};
          bw = out(addNode(NodeKind::Atom, a_.frac, ins, 1, outT_[b], hashMix(key, 0xF4A1), org));
        }
        const uint32_t sumIns[2] = {a, bw};
        const uint32_t sum = out(addNode(NodeKind::Atom, a_.add, sumIns, 1, t, hashMix(key, 0xF4A2), org));
        const uint32_t one = literal(Constant::real(1.0), hashMix(key, 0xF4A3), org);
        const uint32_t geIns[2] = {sum, one};
        const uint32_t ge = out(addNode(NodeKind::Atom, a_.ge, geIns, 1, portType(Kind::Bool, t.rate, t.poly, t.width),
                                        hashMix(key, 0xF4A4), org));
        const uint32_t subIns[2] = {sum, one};
        const uint32_t dec = out(addNode(NodeKind::Atom, a_.sub, subIns, 1, t, hashMix(key, 0xF4A5), org));
        const uint32_t selIns[3] = {ge, dec, sum};
        const uint32_t sel = addNode(NodeKind::Atom, a_.select, selIns, 1, t, key, org);
        uses.resize(outT_.size(), 0);
        if (!replaceNode(v, out(sel))) {
          nodes_[sel].alive = false;
          break;
        }
        ++rewritten;
        ++st_.simplified;
        break;
      }
    }
    return rewritten;
  }

  // ---- pass 2c (MO.2c, JF.2): the transcendental tier ------------------------------------------------------------------
  // optimise.h "Transcendental tiers": where a value goes decides its form. An exact tanh or sin of an AUDIO-rate value
  // runs every frame — an SVML call per 8 frames (global) or per frame (a voice group: the call clobbers every vector
  // register of a fused voice loop) —: tanh → fast_tanh (4e-7 absolute, total), sin(x) → sine(x / 2π) (the
  // oscillators' sine: exact phase reduction whatever the range, 1.5e-7 absolute; where x is a product with a literal
  // factor read only here the factor is divided by 2π instead, one rounding in double, else a multiply by 1 / 2π). An
  // exact exp only inside a feedback SCC that holds a z1 (a per-sample loop: on its chain) → fast_exp (2e-7 relative
  // plus the rounding of x·log2 e); a Block region's exp stays exact (vectorised over time). Param / const values stay
  // exact (Control regions: once per block).
  uint32_t approximateTranscendentals() {
    computeOrder();
    loopSccs();
    std::vector<uint8_t> perSample(rcLoop_.size(), 0);
    for (uint32_t v = 0; v < nodes_.size(); ++v)
      if (nodes_[v].alive && nodes_[v].kind == NodeKind::Atom && nodes_[v].atom == a_.z1 && rcScc_[v] != kNone && rcLoop_[rcScc_[v]])
        perSample[rcScc_[v]] = 1;
    const auto n0 = static_cast<uint32_t>(nodes_.size());
    std::vector<uint32_t> uses(outT_.size(), 0);
    for (uint32_t v = 0; v < n0; ++v)
      if (nodes_[v].alive)
        for (uint32_t i = 0; i < nodes_[v].nIn; ++i)
          if (const uint32_t d = in(v, i); d != kNone) ++uses[d];
    constexpr double kTurnsPerRadian = 0.15915494309189533577;  // 1 / 2π
    uint32_t changed = 0;
    for (uint32_t v = 0; v < n0; ++v) {
      if (!nodes_[v].alive || nodes_[v].replaced || nodes_[v].kind != NodeKind::Atom || nodes_[v].nOut != 1) continue;
      if (outT_[out(v)].rate != Rate::Audio) continue;
      if (nodes_[v].atom == a_.tanh || (nodes_[v].atom == a_.exp && rcScc_[v] != kNone && perSample[rcScc_[v]])) {
        nodes_[v].atom = nodes_[v].atom == a_.tanh ? a_.fastTanh : a_.fastExp;
        ++changed;
        ++st_.approximated;
        continue;
      }
      if (nodes_[v].atom != a_.sin || nodes_[v].nIn != 1) continue;
      const uint32_t x = in(v, 0);
      if (x == kNone || outT_[x].kind != Kind::Real) continue;
      uint32_t turns = kNone;
      const uint32_t mn = owner(x);
      if (uses[x] == 1 && nodes_[mn].alive && !nodes_[mn].replaced && nodes_[mn].kind == NodeKind::Atom &&
          nodes_[mn].atom == a_.mul && nodes_[mn].nIn == 2)
        for (uint32_t k = 0; k < 2 && turns == kNone; ++k) {
          const uint32_t kk = in(mn, k);
          if (kk == kNone || in(mn, 1 - k) == kNone || nodes_[owner(kk)].kind != NodeKind::Const) continue;
          const Constant& lit = consts_[nodes_[owner(kk)].payload];
          if (lit.kind != Kind::Real) continue;
          drv_[nodes_[mn].firstIn + k] =
              literal(Constant::real(lit.value() * kTurnsPerRadian), hashMix(nodes_[v].key, 0x51E1), nodes_[v].origin);
          turns = x;  // the product now is the phase in turns
        }
      if (turns == kNone) {
        const uint32_t ins[2] = {x, literal(Constant::real(kTurnsPerRadian), hashMix(nodes_[v].key, 0x51E2), nodes_[v].origin)};
        const uint32_t m = addNode(NodeKind::Atom, a_.mul, ins, 1, outT_[x], hashMix(nodes_[v].key, 0x51E3), nodes_[v].origin);
        uses.resize(outT_.size(), 0);
        turns = out(m);
      }
      drv_[nodes_[v].firstIn] = turns;
      nodes_[v].atom = a_.sine;
      ++changed;
      ++st_.approximated;
    }
    return changed;
  }

  // ---- checks -------------------------------------------------------------------------------------------------------

  Status checkChannels() {
    for (uint32_t n = 0; n < nodes_.size(); ++n) {
      const WNode& w = nodes_[n];
      if (!w.alive || w.replaced || w.kind != NodeKind::Atom || w.atom != a_.channel || w.nIn < 2) continue;
      const uint32_t x = in(n, 0), i = in(n, 1);
      if (x == kNone || i == kNone || outT_[x].width <= kWidthMono || nodes_[owner(i)].kind != NodeKind::Const) continue;
      const double v = consts_[nodes_[owner(i)].payload].value();
      const uint16_t width = outT_[x].width;
      if (!(v >= 0.0 && v < width && v == std::floor(v))) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%g", v);
        const std::string what = w.src != kNone ? p_.describe(w.src) : std::string("a channel select");
        return Error{ErrorCode::Type, "patch '" + p_.name() + "': channel index " + buf + " is not a channel of a " +
                                          std::to_string(width) + "-channel signal: " + what,
                     {}};
      }
    }
    return Ok{};
  }

  // ---- emit ---------------------------------------------------------------------------------------------------------

  TypedPatch emit() {
    TypedPatch r;
    Patch& q = r.patch;
    q.setName(p_.name());
    std::vector<uint32_t> solveMap(p_.solveCount(), kNone);
    for (uint32_t n = 0; n < nodes_.size(); ++n) {
      const WNode& w = nodes_[n];
      if (w.alive && (w.kind == NodeKind::Unknown || w.kind == NodeKind::Equation) && w.payload < solveMap.size() &&
          solveMap[w.payload] == kNone)
        solveMap[w.payload] = 0;
    }
    for (uint32_t s = 0; s < solveMap.size(); ++s)
      if (solveMap[s] != kNone) solveMap[s] = q.addSolve(p_.solves()[s].iterations);

    const auto n = static_cast<uint32_t>(nodes_.size());
    std::vector<NodeIndex> newIdx(n, kNone);
    uint32_t alive = 0;
    for (uint32_t v = 0; v < n; ++v) alive += nodes_[v].alive;
    r.stateKey.reserve(alive);
    r.origin.reserve(alive);
    for (uint32_t v = 0; v < n; ++v) {
      const WNode& w = nodes_[v];
      if (!w.alive) continue;
      NodeIndex m = kNone;
      switch (w.kind) {
        case NodeKind::Atom: {
          const AtomSignature& sig = sigOf(w.atom);
          uint16_t repeat = 0;
          if (sig.has(kVariadicInputs)) repeat = static_cast<uint16_t>(w.nIn - sig.fixedInputs());
          if (sig.has(kVariadicOutputs)) repeat = static_cast<uint16_t>(w.nOut - sig.fixedOutputs());
          m = q.addAtom(w.atom, repeat);
          q.setNodeName(m, std::move(names_[v].name), names_[v].output);
          break;
        }
        case NodeKind::Const:
          m = q.addConst(consts_[w.payload]);
          q.setNodeName(m, std::move(names_[v].name), names_[v].output);
          break;
        case NodeKind::Param: m = q.addParam(names_[v].name, p_.paramDecl(w.src)); break;
        case NodeKind::Input: m = q.addInput(names_[v].name, p_.outputType(w.src, 0)); break;
        case NodeKind::Output: m = q.addOutput(names_[v].name, p_.inputType(w.src, 0)); break;
        case NodeKind::Export: m = q.addExport(names_[v].name); break;
        case NodeKind::Unknown: m = q.addUnknown(names_[v].name, solveMap[w.payload]); break;
        case NodeKind::Equation: m = q.addEquation(solveMap[w.payload]); break;
        case NodeKind::Subcircuit: continue;  // never in a TypedPatch
      }
      if (w.src != kNone) q.setLayout(m, p_.layout(w.src));
      newIdx[v] = m;
      r.stateKey.push_back(w.key);
      r.origin.push_back(w.origin);
    }
    for (uint32_t v = 0; v < n; ++v) {
      const WNode& w = nodes_[v];
      if (!w.alive) continue;
      for (uint32_t i = 0; i < w.nIn; ++i) {
        const uint32_t d = in(v, i);
        if (d == kNone) continue;
        const uint32_t u = owner(d);
        const WireIndex wi = q.connect(PortRef{newIdx[u], static_cast<uint16_t>(d - nodes_[u].firstOut)},
                                       PortRef{newIdx[v], static_cast<uint16_t>(i)});
        const uint32_t p = w.firstIn + i;
        if (origWire_[p] != kNone && origDrv_[p] == d && !p_.wireVia(origWire_[p]).empty())
          q.setWireVia(wi, std::vector<Point2>(p_.wireVia(origWire_[p]).begin(), p_.wireVia(origWire_[p]).end()));
      }
    }
    for (const LayoutComment& c : p_.comments()) q.addComment(c);

    r.types.assign(q.portCount(), PortType{});
    for (uint32_t v = 0; v < n; ++v) {
      const WNode& w = nodes_[v];
      if (!w.alive) continue;
      const NodeIndex m = newIdx[v];
      for (uint32_t j = 0; j < w.nOut; ++j) r.types[q.flatOutput(m, j)] = outT_[out(v, j)];
      for (uint32_t i = 0; i < w.nIn; ++i) {
        const uint32_t d = in(v, i);
        r.types[q.flatInput(m, i)] =
            d != kNone ? outT_[d]
                       : portType(q.inputType(m, i).kind == Kind::Bool ? Kind::Bool : Kind::Real, Rate::Const,
                                  Poly::Global, kWidthMono);
      }
    }
    if (opt_.valueMap) {  // T4.5: where each input value ended up (resolve() follows the forwarding chain)
      std::vector<uint32_t>& map = *opt_.valueMap;
      map.assign(p_.portCount(), kNone);
      for (NodeIndex v = 0; v < p_.nodeCount(); ++v)
        for (uint32_t j = 0; j < nodes_[v].nOut; ++j) {
          const uint32_t o = resolve(out(v, j));
          if (o == kNone) continue;
          const uint32_t u = owner(o);
          if (!nodes_[u].alive || newIdx[u] == kNone) continue;
          map[p_.flatOutput(v, j)] = q.flatOutput(newIdx[u], o - nodes_[u].firstOut);
        }
    }
    r.instances = std::move(tp_.instances);
    r.oversample = tp_.oversample;
    r.durationsInSamples = tp_.durationsInSamples;
    return r;
  }

  // ---- state --------------------------------------------------------------------------------------------------------

  using A = Atoms;
  struct Name {
    std::string name;
    uint16_t output = kWholeNode;
  };

  TypedPatch& tp_;
  const Patch& p_;
  const OptimiseOptions& opt_;
  OptimiseStats& st_;
  const Atoms& a_ = atoms();
  const AtomRegistry& reg_ = AtomRegistry::builtin();

  std::vector<WNode> nodes_;
  std::vector<Name> names_;
  std::vector<Constant> consts_;
  std::vector<uint32_t> drv_;       // per in-port: driving out-port (possibly forwarded) or kNone
  std::vector<uint32_t> origDrv_;   // per in-port: the driver in the input patch (wire routing is kept for those)
  std::vector<WireIndex> origWire_; // per in-port: its wire in the input patch
  std::vector<PortType> outT_;      // per out-port
  std::vector<uint32_t> outOwner_;  // per out-port
  std::vector<uint32_t> fwd_;       // per out-port: replacement or kNone
  std::vector<Facts> facts_;        // per out-port, valid during a sweep
  std::vector<std::vector<uint32_t>> solveMembers_;
  std::vector<uint32_t> srPort_;  // per oversample region (0: none)

  std::vector<uint32_t> order_, indeg_, consBegin_, cons_, fill_, stack_;
  std::vector<uint8_t> cyclic_, live_;
  std::vector<uint32_t> rcScc_, rcUses_, rcUser_;  // MO.2a: per node its SCC; per out-port its uses, its (last) user
  std::vector<uint8_t> rcLoop_;                     // per SCC: a loop
  HashTable cse_;
};

}  // namespace

Result<TypedPatch> optimise(TypedPatch patch, const OptimiseOptions& options, OptimiseStats* stats) {
  OptimiseStats local;
  OptimiseStats& st = stats ? *stats : local;
  st = OptimiseStats{};
  return Optimiser(patch, options, st).run();
}

}  // namespace pq::graph
