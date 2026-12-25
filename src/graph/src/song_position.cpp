// AF.1: whether an output depends on the song position only (pq/graph/song_position.h).
#include "pq/graph/song_position.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

#include "fold.h"
#include "pq/dsp/kernel.h"
#include "pq/graph/value_range.h"
#include "song_state.h"

namespace pq::graph {

namespace {

using detail::SongState;

struct Named {
  std::string_view name;
  SongState state;
};
// Every stateful atom (tests/graph/test_song_position.cpp checks that none is missing).
constexpr Named kStates[] = {
    {"phasor", SongState::Phase},         {"sine_hz", SongState::Phase},        {"pulse", SongState::Phase},
    {"sample_read_linear", SongState::Phase}, {"sample_read_cubic", SongState::Phase}, {"sampler_warp", SongState::Phase},
    {"granular", SongState::Phase},
    {"noise", SongState::Noise},          {"noise_step", SongState::Noise},
    {"latch", SongState::Held},           {"samplehold", SongState::Held},      {"srff", SongState::Held},
    {"dff", SongState::Held},             {"counter", SongState::Held},         {"schmitt", SongState::Held},
    {"tff", SongState::Counts},           {"clockdiv", SongState::Counts},
    {"plugin", SongState::Plugin},
    {"wavetable", SongState::Fades},      {"wavetable_pos", SongState::Fades},  {"wavetable_live", SongState::Fades},
    {"wavetable_shape", SongState::Fades}, {"z1", SongState::Fades},            {"delay", SongState::Fades},
    {"delay_allpass", SongState::Fades},  {"delay_whole", SongState::Fades},    {"delay_cubic", SongState::Fades},
    {"delay_fade", SongState::Fades},     {"latency", SongState::Fades},        {"follow", SongState::Fades},
    {"window", SongState::Fades},         {"truepeak", SongState::Fades},       {"svf", SongState::Fades},
    {"rise", SongState::Fades},           {"fall", SongState::Fades},           {"change", SongState::Fades},
    {"timer", SongState::Fades},          {"gain", SongState::Fades},           {"gain_add", SongState::Fades},
    {"sample_scrub", SongState::Fades},   {"convolve", SongState::Fades},       {"widen", SongState::Fades},
    {"transient", SongState::Fades},      {"crossover", SongState::Fades},      {"oversample_up", SongState::Fades},
    {"band_dynamics", SongState::Fades},  {"side_band", SongState::Fades},
    {"level_gain", SongState::Fades},
    {"oversample_down", SongState::Fades}, {"oversample_phase", SongState::Fades}, {"voice_tap", SongState::Fades},
    {"clipPlayer", SongState::None},  // (plays the song's clips at the song position)
};

struct Table {
  std::vector<SongState> of;
  Table() {
    const AtomRegistry& reg = AtomRegistry::builtin();
    for (uint32_t a = 0; a < reg.size(); ++a) {
      const AtomSignature& s = atomSignature(static_cast<AtomId>(a));
      SongState st = s.has(atom_flags::kStateful) ? SongState::Missing : SongState::None;
      if (s.name == "trackInput" || s.name == "track.in" || s.name == "sidechain.in") st = SongState::Live;
      for (const Named& n : kStates)
        if (n.name == s.name) st = n.state;
      of.push_back(st);
    }
  }
};

using V = std::optional<float>;
constexpr uint32_t kUnknown = 0x7FC0AF01u;  // a NaN no kernel makes (a true mask is a NaN too)
bool unknown(float v) noexcept { return std::bit_cast<uint32_t>(v) == kUnknown; }

class Walk {
public:
  Walk(const TypedPatch& t, const SongPositionOptions& o) : t_(t), p_(t.patch), o_(o), adj_(p_.adjacency()), ranges_(t, adj_, {o.sampleRate, true}) {}
  SongPosition run(std::span<const NodeIndex> ends);

private:
  std::string_view name(NodeIndex n) const {
    return p_.node(n).kind == NodeKind::Atom ? atomSignature(p_.node(n).atom).name : std::string_view{};
  }
  // The flat output port driving input i of n (kNone: unconnected), and its node.
  uint32_t port(NodeIndex n, uint32_t i) const {
    const WireIndex w = adj_.driver[p_.flatInput(n, i)];
    return w == kNone ? kNone : p_.flatOutput(p_.wire(w).from.node, p_.wire(w).from.port);
  }
  NodeIndex driver(NodeIndex n, uint32_t i) const {
    const WireIndex w = adj_.driver[p_.flatInput(n, i)];
    return w == kNone ? kNone : p_.wire(w).from.node;
  }
  // Channel c of input i as an op reads it (a narrower driver's last one), if known.
  V in(NodeIndex n, uint32_t i, uint32_t c) const {
    if (const uint32_t f = port(n, i); f != kNone) {
      const float v = val_[off_[f] + std::min(c, wide(f) - 1)];
      return unknown(v) ? V{} : V{v};
    }
    if (p_.node(n).kind != NodeKind::Atom) return std::nullopt;
    const AtomSignature& s = atomSignature(p_.node(n).atom);
    if (s.inputs.empty()) return std::nullopt;
    const PortSpec& spec = s.inputs[specIndex(s, i)];
    return spec.type.kind == Kind::Bool ? dsp::boolMask(spec.defaultValue != 0.0f) : spec.defaultValue;
  }
  // The value of input i when every channel is known and has the same.
  V in(NodeIndex n, uint32_t i) const {
    const V v = in(n, i, 0);
    if (const uint32_t f = port(n, i); v && f != kNone)
      for (uint32_t c = 1; c < wide(f); ++c)
        if (std::bit_cast<uint32_t>(val_[off_[f] + c]) != std::bit_cast<uint32_t>(*v)) return std::nullopt;
    return v;
  }
  uint32_t wide(uint32_t f) const { return std::max<uint32_t>(t_.types[f].width, 1); }
  uint32_t width(NodeIndex n) const { return p_.node(n).numOutputs == 0 ? 1u : wide(p_.flatOutput(n, 0)); }
  bool known(uint32_t f) const {  // every channel
    for (uint32_t c = 0; c < wide(f); ++c)
      if (unknown(val_[off_[f] + c])) return false;
    return true;
  }
  // Input i keeps one value until an edit (known or not).
  bool still(NodeIndex n, uint32_t i) const {
    const NodeIndex d = driver(n, i);
    return d == kNone || still_[d] != 0;
  }
  bool is(NodeIndex n, uint32_t i, float v) const {
    const V x = in(n, i);
    return x && *x == v;
  }
  bool voice(NodeIndex n) const { return p_.node(n).numOutputs > 0 && t_.outputType(n, 0).poly == Poly::Voice; }
  void sweep(std::span<const NodeIndex> ends);      // val_ of everything behind the ends
  V value(NodeIndex n, uint32_t out, uint32_t c) const;
  // Channel ch of a pack is channel .second of its input .first (its inputs one after the other); .first kNone: unclear.
  std::pair<uint32_t, uint32_t> packed(NodeIndex n, uint32_t ch) const;
  bool passes(NodeIndex n, uint32_t i) const;       // input i can change n's output
  template <class F>
  void eachInput(NodeIndex n, F&& f) const;         // the nodes n follows
  uint8_t fires(NodeIndex n, uint32_t i, bool edge, uint32_t depth = 0) const;
  uint8_t outFires(NodeIndex n, bool edge, uint32_t depth) const;
  bool pulses(NodeIndex n, uint32_t i, uint32_t depth = 0) const;
  void judge(NodeIndex n);
  bool resets(uint8_t mask) {
    r_.needsNote |= (mask & kNote) != 0;
    r_.needsBar |= (mask & kNote) == 0 && (mask & kBar) != 0;  // (a note is enough)
    return mask != 0;
  }
  void add(SongObstacleKind k, NodeIndex n) { r_.obstacles.push_back({k, n, voice(n)}); }
  void cycles(const std::vector<NodeIndex>& reached);
  bool fades(const std::vector<NodeIndex>& scc);
  double bound(NodeIndex n, uint32_t i, uint32_t c);  // |channel c of input i of n| at most (inf: not known)
  double most(NodeIndex n, uint32_t i);               // … of any channel
  NodeIndex softClipOf(NodeIndex n) const;            // the node whose first output n soft-clips; kNone

  static constexpr uint8_t kNote = 1, kBar = 2;
  const TypedPatch& t_;
  const Patch& p_;
  const SongPositionOptions& o_;
  Adjacency adj_;
  ValueRanges ranges_;
  std::vector<uint32_t> off_;   // per flat output port: its channels in val_
  std::vector<float> val_;      // kUnknown: not known
  std::vector<uint8_t> still_;  // per node: its outputs keep one value until an edit
  std::vector<uint32_t> comp_;
  SongPosition r_;
};

void Walk::sweep(std::span<const NodeIndex> ends) {
  off_.assign(p_.portCount(), 0);
  uint32_t total = 0;
  for (NodeIndex n = 0; n < p_.nodeCount(); ++n)
    for (uint32_t k = 0; k < p_.node(n).numOutputs; ++k) {
      const uint32_t f = p_.flatOutput(n, k);
      off_[f] = total;
      total += wide(f);
    }
  val_.assign(total, std::bit_cast<float>(kUnknown));
  still_.assign(p_.nodeCount(), 0);
  std::vector<uint8_t> seen(p_.nodeCount(), 0);
  std::vector<std::pair<NodeIndex, uint32_t>> stack;
  for (const NodeIndex e : ends) {
    if (seen[e]) continue;
    seen[e] = 1;
    stack.push_back({e, 0});
    while (!stack.empty()) {
      auto& [n, next] = stack.back();
      if (next < p_.node(n).numInputs) {
        const NodeIndex d = driver(n, next++);
        if (d != kNone && !seen[d]) {
          seen[d] = 1;
          stack.push_back({d, 0});
        }
        continue;
      }
      const NodeIndex done = n;
      stack.pop_back();
      const Node& nd = p_.node(done);
      bool all = nd.numOutputs > 0;
      for (uint32_t k = 0; k < nd.numOutputs; ++k) {
        const uint32_t f = p_.flatOutput(done, k);
        for (uint32_t c = 0; c < wide(f); ++c)
          if (const V v = value(done, k, c)) val_[off_[f] + c] = *v;
        all = all && known(f);
      }
      const uint32_t moves = atom_flags::kStateful | atom_flags::kNeedsVoice | atom_flags::kNeedsTransport;
      bool rest = all || nd.kind == NodeKind::Const || (nd.kind == NodeKind::Param && o_.param && o_.param(done));
      if (!rest && nd.kind == NodeKind::Atom && nd.numInputs > 0 && !atomSignature(nd.atom).has(moves) &&
          detail::songStateOf(nd.atom) == SongState::None) {
        rest = true;
        for (uint32_t i = 0; i < nd.numInputs; ++i) rest = rest && (still(done, i) || !passes(done, i));
      }
      still_[done] = rest;
    }
  }
}

V Walk::value(NodeIndex n, uint32_t out, uint32_t ch) const {
  const Node& nd = p_.node(n);
  if (nd.kind == NodeKind::Const) {
    const Constant& c = p_.constant(n);
    return c.kind == Kind::Bool ? dsp::boolMask(c.literal != 0.0) : static_cast<float>(c.value());
  }
  if (nd.kind == NodeKind::Param) {
    const V v = o_.param ? o_.param(n) : std::nullopt;
    return v && p_.outputType(n, 0).kind == Kind::Bool ? V(dsp::boolMask(*v != 0.0f)) : v;
  }
  if (nd.kind != NodeKind::Atom) return std::nullopt;
  const std::string_view a = name(n);
  if (a == "transport.playing") return dsp::boolMask(true);
  if (a == "sr") return static_cast<float>(o_.sampleRate * (n < t_.origin.size() ? t_.factorOf(t_.origin[n].region) : 1u));
  auto zero = [&](uint32_t i) { const V v = in(n, i, ch); return v && *v == 0.0f; };
  if (a == "mul" && (zero(0) || zero(1))) return 0.0f;
  if ((a == "gain" && is(n, 1, 0.0f)) || (a == "gain_add" && is(n, 0, 0.0f) && is(n, 2, 0.0f))) return 0.0f;
  if (a == "muladd" && (zero(0) || zero(1))) return in(n, 2, ch);
  if (a == "and" || a == "or") {
    const bool stop = a == "or";
    for (uint32_t i = 0; i < 2; ++i)
      if (const V v = in(n, i, ch); v && dsp::maskIsTrue(*v) == stop) return dsp::boolMask(stop);
  }
  if (a == "select") {
    const V c = in(n, 0, ch);
    return c ? in(n, dsp::maskIsTrue(*c) ? 1 : 2, ch) : std::nullopt;
  }
  if (a == "lerp") {
    const V t = in(n, 2, ch);
    if (t && *t == 0.0f) return in(n, 0, ch);
    if (t && *t == 1.0f) return in(n, 1, ch);
  }
  if (a == "mux") {
    const V i = in(n, 0, ch);
    return i ? in(n, 1 + detail::muxPick(*i, nd.numInputs - 1u), ch) : std::nullopt;
  }
  if (a == "channel") {
    const V i = in(n, 1);
    return i && *i >= 0.0f && *i < 1024.0f ? in(n, 0, static_cast<uint32_t>(*i)) : std::nullopt;
  }
  if (a == "pack") {
    const auto [i, sub] = packed(n, ch);
    return i != kNone ? in(n, i, sub) : std::nullopt;
  }
  if (a.starts_with("oversample_") || a == "lead") return nd.numInputs == 0 ? std::nullopt : in(n, 0, ch);
  if (a.starts_with("voice_") && a != "voice_sum") return nd.numInputs == 0 ? std::nullopt : in(n, 0, ch);
  if (nd.numInputs == 0 || nd.numInputs > detail::kMaxFoldPorts || nd.numOutputs > detail::kMaxFoldPorts) return std::nullopt;
  if (detail::songStateOf(nd.atom) != SongState::None) return std::nullopt;
  if (width(n) > 1 && !atomSignature(nd.atom).has(atom_flags::kBroadcast)) return std::nullopt;
  float x[detail::kMaxFoldPorts], y[detail::kMaxFoldPorts];
  for (uint32_t i = 0; i < nd.numInputs; ++i) {
    const uint32_t f = port(n, i);
    if (f != kNone && wide(f) > 1 && !atomSignature(nd.atom).has(atom_flags::kBroadcast)) return std::nullopt;
    const V v = in(n, i, ch);
    if (!v) return std::nullopt;
    x[i] = *v;
  }
  if (!detail::foldPureAtom(nd.atom, x, nd.numInputs, y, nd.numOutputs)) return std::nullopt;
  return y[out];
}

std::pair<uint32_t, uint32_t> Walk::packed(NodeIndex n, uint32_t ch) const {
  uint32_t input = kNone, sub = 0, at = 0;
  for (uint32_t i = 0; i < p_.node(n).numInputs; ++i) {
    const uint32_t f = port(n, i), w = f == kNone ? 1u : wide(f);
    if (ch >= at && ch < at + w) input = i, sub = ch - at;
    at += w;
  }
  return at == width(n) ? std::pair{input, sub} : std::pair{kNone, 0u};
}

bool Walk::passes(NodeIndex n, uint32_t i) const {
  if (const uint32_t f = port(n, i); f == kNone || known(f)) return false;
  const std::string_view a = name(n);
  if (a == "select" && i != 0)
    if (const V c = in(n, 0)) return i == (dsp::maskIsTrue(*c) ? 1u : 2u);
  if (a == "mux" && i != 0)
    if (const V x = in(n, 0)) return i == 1 + detail::muxPick(*x, p_.node(n).numInputs - 1u);
  if (a == "lerp" && i < 2)
    if (const V t = in(n, 2)) return !(i == 0 ? *t == 1.0f : *t == 0.0f);
  if (a == "muladd" && i < 2) return !is(n, 1 - i, 0.0f);
  if (a == "gain_add" && i == 1) return !is(n, 2, 0.0f);
  return true;
}

template <class F>
void Walk::eachInput(NodeIndex n, F&& f) const {
  const Node& nd = p_.node(n);
  for (uint32_t i = 0; i < nd.numInputs; ++i)
    if (passes(n, i)) f(driver(n, i));
  if (nd.kind == NodeKind::Unknown)  // the solution of its block
    for (NodeIndex e = 0; e < p_.nodeCount(); ++e)
      if (p_.node(e).kind == NodeKind::Equation && p_.node(e).payload == nd.payload) f(e);
}

uint8_t Walk::fires(NodeIndex n, uint32_t i, bool edge, uint32_t depth) const {
  const NodeIndex d = driver(n, i);
  return d == kNone || depth > 64 ? uint8_t{0} : outFires(d, edge, depth + 1);
}

// Whether the bool at input i of n is never held true: false, or single samples.
bool Walk::pulses(NodeIndex n, uint32_t i, uint32_t depth) const {
  if (const V v = in(n, i)) return !dsp::maskIsTrue(*v);
  const NodeIndex d = driver(n, i);
  if (d == kNone || depth > 64) return false;
  const std::string_view a = name(d);
  if (a == "rise" || a == "fall" || a == "change" || a == "voice.trigger") return true;
  if (a == "voice_sum" || a == "voice_highest" || a == "channel") return pulses(d, 0, depth + 1);
  if (a == "or") return pulses(d, 0, depth + 1) && pulses(d, 1, depth + 1);
  if (a == "and") return pulses(d, 0, depth + 1) || pulses(d, 1, depth + 1);
  if (a == "select") return pulses(d, 1, depth + 1) && pulses(d, 2, depth + 1);
  return false;
}

// When the bool that `n` puts out is certain to be true (edge: to rise).
uint8_t Walk::outFires(NodeIndex n, bool edge, uint32_t depth) const {
  const std::string_view a = name(n);
  if (a == "voice.trigger") return kNote;
  if (a == "voice_sum" || a == "voice_highest" || a == "channel" || a == "oversample_hold" || a == "oversample_any") return fires(n, 0, edge, depth);
  if (a == "or") {
    // What reads the LEVEL is reset by either side. An EDGE is certain only while the other side is not held true.
    if (edge && (!pulses(n, 0, depth) || !pulses(n, 1, depth))) return 0;
    return fires(n, 0, edge, depth) | fires(n, 1, edge, depth);
  }
  if (a == "select")
    if (const V c = in(n, 0)) return fires(n, dsp::maskIsTrue(*c) ? 1 : 2, edge, depth);
  if (a == "mux")
    if (const V c = in(n, 0)) return fires(n, 1 + detail::muxPick(*c, p_.node(n).numInputs - 1u), edge, depth);
  if (a == "rise") {
    const NodeIndex lt = driver(n, 0);
    if (lt != kNone && name(lt) == "lt") {
      const NodeIndex bar = driver(lt, 0);
      const V k = in(lt, 1);
      if (bar != kNone && name(bar) == "transport.barPhase" && k && *k > 0.0f && *k < 1.0f) return kBar;
    }
    return fires(n, 0, true, depth);
  }
  return 0;
}

void Walk::judge(NodeIndex n) {
  const Node& nd = p_.node(n);
  if (nd.kind == NodeKind::Input) {
    r_.inputs.push_back(n);
    return;
  }
  if (nd.kind == NodeKind::Unknown && !voice(n)) return add(SongObstacleKind::Unknown, n);
  if (nd.kind != NodeKind::Atom) {
    if (nd.kind == NodeKind::Subcircuit) add(SongObstacleKind::Unknown, n);  // (never in a typed patch)
    return;
  }
  const std::string_view a = name(n);
  r_.clips |= a == "clipPlayer";
  const SongState st = detail::songStateOf(nd.atom);
  // Random anywhere, also per voice.
  if (st == SongState::Noise) return add(SongObstacleKind::Noise, n);
  if (a == "granular") {
    const V mode = in(n, 16);
    if (!mode || *mode >= 1.5f || !is(n, 11, 0.0f) || !is(n, 12, 0.0f) || !is(n, 13, 0.0f)) add(SongObstacleKind::Noise, n);
  }  // (sampler_warp's Texture jitter is a hash of the grain's number since the trigger under one fixed seed: it repeats)
  switch (st) {
    case SongState::None:
    case SongState::Noise: return;
    case SongState::Plugin: return add(SongObstacleKind::Plugin, n);
    case SongState::Live: return add(SongObstacleKind::LiveInput, n);
    case SongState::Missing: return add(SongObstacleKind::Unknown, n);
    case SongState::Fades: r_.convolves |= a == "convolve"; return;
    default: break;
  }
  if (voice(n)) return;  // it restarts with its note
  if (st == SongState::Phase) {
    if (a == "pulse") {
      if (const V period = in(n, 0); period && *period <= 0.0f) return;  // (once, when it was made)
      return add(SongObstacleKind::FreePhase, n);
    }
    const uint32_t reset = a == "phasor" || a == "sine_hz" ? 1u : 2u;
    if (!resets(fires(n, reset, a.starts_with("sample") || a == "granular"))) add(SongObstacleKind::FreePhase, n);
    return;
  }
  uint8_t mask = 0;
  if (st == SongState::Held) {
    if (a == "latch") {
      if (const V e = in(n, 1)) {
        if (dsp::maskIsTrue(*e)) return;  // always open
      } else {
        mask = fires(n, 1, false);
      }
    } else if (a == "samplehold" || a == "dff") {
      mask = fires(n, 1, true);
    } else if (a == "srff") {  // (set, unless reset is held: only pulses are certain)
      mask = fires(n, 1, false);
      if (mask == 0 && pulses(n, 1)) mask = fires(n, 0, false);
    } else if (a == "counter") {
      mask = fires(n, 2, false);
    }
  }
  if (!resets(mask)) add(SongObstacleKind::HeldState, n);
}

double Walk::bound(NodeIndex n, uint32_t i, uint32_t c) {
  constexpr double kInf = std::numeric_limits<double>::infinity();
  if (const V v = in(n, i, c)) return std::fabs(static_cast<double>(*v));
  const uint32_t f = port(n, i);
  if (f == kNone) return kInf;
  c = std::min(c, wide(f) - 1);
  const NodeIndex d = driver(n, i);
  const std::string_view a = name(d);
  if (a == "mul") {
    const double x = bound(d, 0, c), y = bound(d, 1, c);
    return x < kInf && y < kInf ? x * y : kInf;
  }
  if (a == "pack")
    if (const auto [k, sub] = packed(d, c); k != kNone) return bound(d, k, sub);
  const ValueRange r = ranges_.output(d, p_.wire(adj_.driver[p_.flatInput(n, i)]).from.port, c);
  const double top = std::max(std::fabs(static_cast<double>(r.lo)), std::fabs(static_cast<double>(r.hi)));
  return top < kInf ? top : kInf;  // (NaN too)
}

double Walk::most(NodeIndex n, uint32_t i) {
  double m = 0.0;
  const uint32_t f = port(n, i);
  for (uint32_t c = 0; c < (f == kNone ? 1u : wide(f)); ++c) m = std::max(m, bound(n, i, c));
  return m;
}

// c + d / (1 + |d|) with c = clip(x, lo, hi), d = x − c (modules.h "soft clip"): slope <= 1. The `sub` node reading x.
NodeIndex Walk::softClipOf(NodeIndex n) const {
  if (name(n) != "add") return kNone;
  for (uint32_t k = 0; k < 2; ++k) {
    const NodeIndex c = driver(n, k), q = driver(n, 1 - k);
    if (c == kNone || q == kNone || name(c) != "clip" || name(q) != "div") continue;
    const NodeIndex d = driver(q, 0), den = driver(q, 1);
    if (d == kNone || den == kNone || name(d) != "sub" || name(den) != "add") continue;
    if (driver(d, 1) != c || port(d, 0) == kNone || port(d, 0) != port(c, 0)) continue;
    for (uint32_t j = 0; j < 2; ++j)
      if (const NodeIndex m = driver(den, j); m != kNone && name(m) == "abs" && driver(m, 0) == d && is(den, 1 - j, 1.0f)) return d;
  }
  return kNone;
}

// Whether a global feedback loop provably fades. Its MEMORIES (delay lines, one-sample delays, filters, followers), one
// per channel, are joined by memoryless nodes; what each reads is a sum over the memories' outputs of a signed known
// coefficient (matrix C) plus an uncertainty (matrix U >= 0). Curves of slope <= 1 and bounded factors that move count as
// memories without time. A memory's
// own gain is its largest over frequency (energies: filters, delays whose time stands still) or of any sample (peaks:
// delays whose time moves, followers). The two measures do not mix: a loop that needs both is not proven. It fades when
//   A  |C| + U has spectral radius < 1 (shown by a vector w with 1 + (|C| + U) w = w), however the factors move; or
//   B  in energies: after a diagonal scaling the norms of C and of U add up to < 1 (a feedback matrix that only turns:
//      a delay network); or
//   C  every memory is a one-sample delay, U = 0, and a power of C has norm < 1 (a biquad written with z1).
// Anything else (an unbounded factor, a product of two loop signals, a table in the loop) is not proven.
bool Walk::fades(const std::vector<NodeIndex>& scc) {
  constexpr double kInf = std::numeric_limits<double>::infinity();
  struct Mem {
    NodeIndex node;
    double gain = 1.0;
    uint32_t input = 0;  // the one in the loop
  };
  std::vector<Mem> mems;                               // one per channel
  std::vector<uint32_t> memOf(p_.nodeCount(), kNone);  // a memory's first
  double longest = 0.0;
  bool ones = true;                        // every memory is a z1
  bool moving = false, energies = false;   // what forces one measure
  bool real = false;                       // one that takes time
  auto inLoop = [&](NodeIndex n, uint32_t i) { const NodeIndex d = driver(n, i); return d != kNone && comp_[d] == comp_[n] && passes(n, i); };
  for (const NodeIndex n : scc) {
    if (p_.node(n).kind != NodeKind::Atom || voice(n)) return false;  // (voices in a global loop: their sum has no bound)
    const std::string_view a = name(n);
    energies = energies || a.starts_with("oversample_");
    const bool line = a.starts_with("delay") || a == "latency";
    if (a != "z1" && !line && a != "follow" && a != "window" && a != "svf") {
      // A curve of slope <= 1 and a factor that moves are elements of the loop too, with no time of their own: channel
      // by channel they add no energy, so a matrix before them still only turns.
      const bool curve = softClipOf(n) != kNone || ((a == "clip" || a == "abs" || a == "tanh" || a == "fast_tanh" || a == "sin" || a == "fast_sin") && inLoop(n, 0));
      const uint32_t x = (a == "mul" || a == "gain") && !inLoop(n, 0) ? 1 : 0;
      const bool factor = (a == "mul" || (a == "gain" && x == 0)) && inLoop(n, x) && !inLoop(n, 1 - x) && !in(n, 1 - x);
      if (!curve && !factor) continue;
      if (a == "clip" && (inLoop(n, 1) || inLoop(n, 2))) return false;
      ones = false;
      memOf[n] = static_cast<uint32_t>(mems.size());
      for (uint32_t c = 0; c < width(n); ++c) {
        mems.push_back({n, factor ? bound(n, 1 - x, c) : 1.0, x});
        if (!(mems.back().gain < kInf)) return false;
      }
      if (mems.size() > 128) return false;
      continue;
    }
    real = true;
    const double sr = o_.sampleRate * (n < t_.origin.size() ? t_.factorOf(t_.origin[n].region) : 1u);
    for (uint32_t i = 1; i < p_.node(n).numInputs; ++i)
      if (inLoop(n, i)) return false;
    ones = ones && a == "z1";
    memOf[n] = static_cast<uint32_t>(mems.size());
    for (uint32_t c = 0; c < width(n); ++c) {
      Mem m{n};
      double seconds = 1.0 / sr;
      if (line) {
        double s = bound(n, 1, c);  // (samples once lowered; `max` stays in seconds)
        if (t_.durationsInSamples || a == "latency") s /= sr;
        if (a != "latency" && !is(n, 2, 0.0f)) s = std::min(s, bound(n, 2, c));
        seconds = std::max(s, seconds);
        if (a != "latency" && !still(n, 1)) {
          moving = true;
          if (a == "delay_allpass") return false;
          if (a == "delay_cubic" || a == "delay_fade") m.gain = 1.25;  // (peaks through its four taps; in energies 1)
        }
      } else if (a == "follow" || a == "window") {
        moving = true;
        seconds += a == "follow" ? std::max(bound(n, 1, c), bound(n, 2, c)) : bound(n, 1, c);
      } else if (a == "svf") {
        // Settings that stand still: a known quality; the gain by its bound; the cutoff only sets how long it rings.
        const V res = in(n, 2, c), cutoff = in(n, 1, c), mode = in(n, 4), stages = in(n, 5);
        const double g = bound(n, 3, c);
        if (!still(n, 1) || !still(n, 2) || !still(n, 3) || !res || !cutoff || !mode || !stages) return false;
        if (!(*cutoff > 0.0f) || !(*res > 0.0f)) return false;
        energies = true;
        const double q = *res, count = std::max(1.0, static_cast<double>(*stages));
        const int k = static_cast<int>(*mode);
        double peak = 1.0;
        if (k <= 1) peak = q > 0.70711 ? q * q / std::sqrt(q * q - 0.25) * 1.01 : 1.0;  // (a matched design's ripple)
        else if (k == 2) peak = std::max(1.0, q) * 1.01;
        else if (k == 4) peak = std::max(1.0, g);
        else if (k == 5 || k == 6) peak = q <= 0.70711 ? std::max(1.0, g) : kInf;
        m.gain = std::pow(peak, count);
        seconds += std::max(1.0, q) * count / (3.14159265 * *cutoff);
      }
      if (!(m.gain < kInf) || !(seconds < kInf)) return false;
      longest = std::max(longest, seconds);
      mems.push_back(m);
    }
    if (mems.size() > 128) return false;
  }
  const size_t m = mems.size();
  if (!real || (moving && energies)) return false;
  struct Row {
    std::vector<double> c, u;  // per memory
  };
  std::vector<std::vector<Row>> rows(p_.nodeCount());  // per node, per channel
  const double nan = std::numeric_limits<double>::quiet_NaN();
  // r += k · (channel sc of input i of n), k known; or, k NaN, a factor (or a slope) of at most b.
  auto take = [&](NodeIndex n, uint32_t i, uint32_t sc, Row& r, double k, double b, bool max) {
    const NodeIndex d = driver(n, i);
    sc = std::min(sc, width(d) - 1);
    for (size_t j = 0; j < m; ++j) {
      double c = 0.0, u = 0.0;
      if (memOf[d] != kNone) c = memOf[d] + sc == j ? mems[j].gain : 0.0;
      else c = rows[d][sc].c[j], u = rows[d][sc].u[j];
      if (std::isnan(k)) u = (std::fabs(c) + u) * b, c = 0.0;
      else c *= k, u *= std::fabs(k);
      if (max) r.u[j] = std::max(r.u[j], std::fabs(c) + u);
      else r.c[j] += c, r.u[j] += u;
    }
  };
  auto combine = [&](NodeIndex n, uint32_t ch, Row& r) -> bool {
    const std::string_view a = name(n);
    const uint32_t nIn = p_.node(n).numInputs;
    auto scaled = [&](uint32_t x, uint32_t by) {
      if (inLoop(n, by)) return false;
      const V k = in(n, by, ch);
      const double b = k ? 0.0 : bound(n, by, ch);
      if (!k && !(b < kInf)) return false;
      take(n, x, ch, r, k ? static_cast<double>(*k) : nan, b, false);
      return true;
    };
    if (a == "add" || a == "sub" || a == "neg" || a == "lead") {
      for (uint32_t i = 0; i < std::min(nIn, 2u); ++i)
        if (inLoop(n, i)) take(n, i, ch, r, a == "neg" || (a == "sub" && i == 1) ? -1.0 : 1.0, 0.0, false);
      return true;
    }
    if (a == "channel") {
      const V i = in(n, 1);
      if (!i || !(*i >= 0.0f && *i < 1024.0f)) return false;
      take(n, 0, static_cast<uint32_t>(*i), r, 1.0, 0.0, false);
      return true;
    }
    if (a == "pack") {
      const auto [i, sub] = packed(n, ch);
      if (i == kNone) return false;
      if (inLoop(n, i)) take(n, i, sub, r, 1.0, 0.0, false);
      return true;
    }
    if (a == "mul") return inLoop(n, 0) ? scaled(0, 1) : scaled(1, 0);
    if (a == "div") return inLoop(n, 0) && !inLoop(n, 1) && in(n, 1, ch) && *in(n, 1, ch) != 0.0f && (take(n, 0, ch, r, 1.0 / *in(n, 1, ch), 0.0, false), true);
    if (a == "muladd") {
      if (inLoop(n, 2)) take(n, 2, ch, r, 1.0, 0.0, false);
      if (inLoop(n, 0)) return scaled(0, 1);
      return !inLoop(n, 1) || scaled(1, 0);
    }
    if (a == "gain") return inLoop(n, 0) && scaled(0, 1);
    if (a == "gain_add") {
      if (inLoop(n, 0)) take(n, 0, ch, r, 1.0, 0.0, false);
      return !inLoop(n, 2) && (!inLoop(n, 1) || scaled(1, 2));
    }
    if (a == "lerp") {
      if (inLoop(n, 2)) return false;
      const V t = in(n, 2, ch);
      const ValueRange range = ranges_.input(n, 2, ch);
      if (!t && !(range.lo >= 0.0f && range.hi <= 1.0f)) return false;
      if (inLoop(n, 0)) take(n, 0, ch, r, t ? 1.0 - *t : nan, 1.0, !t);
      if (inLoop(n, 1)) take(n, 1, ch, r, t ? static_cast<double>(*t) : nan, 1.0, !t);
      return true;
    }
    if (a == "select" || a == "mux") {
      if (inLoop(n, 0)) return false;
      for (uint32_t i = 1; i < nIn; ++i)  // (a switch that moves is no slope: it adds nothing to the difference of two runs)
        if (inLoop(n, i)) take(n, i, ch, r, nan, 1.0, true);
      return true;
    }
    if (a == "min" || a == "max" || a == "oversample_up" || a == "oversample_down") {
      for (uint32_t i = 0; i < nIn; ++i)
        if (inLoop(n, i)) take(n, i, ch, r, nan, 1.0, true);
      return true;
    }
    return false;
  };
  // The memoryless part, drivers first (iterative; a cycle without a memory is not proven).
  std::vector<uint8_t> state(p_.nodeCount(), 0);  // 1 open, 2 done
  std::vector<std::pair<NodeIndex, uint32_t>> stack;
  auto resolve = [&](NodeIndex s) {
    if (memOf[s] != kNone || state[s] == 2) return true;
    state[s] = 1;
    stack.push_back({s, 0});
    while (!stack.empty()) {
      auto& [n, next] = stack.back();
      if (next < p_.node(n).numInputs) {
        const uint32_t i = next++;
        if (!inLoop(n, i)) continue;
        const NodeIndex d = driver(n, i);
        if (memOf[d] != kNone || state[d] == 2) continue;
        if (state[d] == 1) return false;
        state[d] = 1;
        stack.push_back({d, 0});
        continue;
      }
      const NodeIndex done = n;
      stack.pop_back();
      state[done] = 2;
      rows[done].resize(width(done));
      for (uint32_t c = 0; c < width(done); ++c) {
        Row& r = rows[done][c];
        r.c.assign(m, 0.0);
        r.u.assign(m, 0.0);
        if (!combine(done, c, r)) return false;
      }
    }
    return true;
  };
  std::vector<double> C(m * m, 0.0), U(m * m, 0.0), M(m * m, 0.0);
  bool exact = true;
  for (size_t j = 0; j < m; ++j) {
    const NodeIndex n = mems[j].node, clip = softClipOf(n), at = clip != kNone ? clip : n;
    const uint32_t input = mems[j].input;
    if (!inLoop(at, input) || !resolve(driver(at, input))) return false;
    Row r{std::vector<double>(m, 0.0), std::vector<double>(m, 0.0)};
    take(at, input, static_cast<uint32_t>(j - memOf[n]), r, 1.0, 0.0, false);
    for (size_t k = 0; k < m; ++k) {
      C[j * m + k] = r.c[k];
      U[j * m + k] = r.u[k];
      M[j * m + k] = std::fabs(r.c[k]) + r.u[k];
      exact = exact && r.u[k] == 0.0;
      if (!(M[j * m + k] < kInf)) return false;
    }
  }
  // What nothing reads is not in the loop (the inner parts of a soft clip): its row goes, until none is left.
  for (bool again = true; again;) {
    again = false;
    for (size_t j = 0; j < m; ++j) {
      double column = 0.0, row = 0.0;
      for (size_t k = 0; k < m; ++k) column += M[k * m + j], row += M[j * m + k];
      if (column > 0.0 || row == 0.0) continue;
      again = true;
      for (size_t k = 0; k < m; ++k) C[j * m + k] = U[j * m + k] = M[j * m + k] = 0.0;
    }
  }
  constexpr double kDecades = 6.907755;  // ln 1000: 60 dB
  // A
  std::vector<double> w(m, 1.0);
  for (int it = 0; it < 2000; ++it) {
    double top = 0.0, change = 0.0;
    for (size_t j = 0; j < m; ++j) {
      double s = 1.0;
      for (size_t k = 0; k < m; ++k) s += M[j * m + k] * w[k];
      change = std::max(change, s - w[j]);
      w[j] = s;
      top = std::max(top, s);
    }
    if (top > 1e4) break;  // (no loop that rings longer than that is worth proving)
    if (change < 1e-6 * top) {
      r_.settle = std::max(r_.settle, longest * kDecades * top);
      return true;
    }
  }
  auto square = [&](const std::vector<double>& x, std::vector<double>& out, bool transposed) {  // x·x, or xᵀ·x
    out.assign(m * m, 0.0);
    for (size_t l = 0; l < m; ++l)
      for (size_t j = 0; j < m; ++j) {
        const double f = transposed ? x[l * m + j] : x[j * m + l];
        if (f == 0.0) continue;
        for (size_t i = 0; i < m; ++i) out[j * m + i] += f * x[l * m + i];
      }
  };
  // B
  if (!moving) {
    std::vector<double> d(m, 1.0);  // the scaling: each row's and column's norms brought together
    for (int it = 0; it < 40; ++it)
      for (size_t j = 0; j < m; ++j) {
        double row = 0.0, col = 0.0;
        for (size_t k = 0; k < m; ++k)
          if (k != j) row += std::pow(M[j * m + k] * d[j] / d[k], 2), col += std::pow(M[k * m + j] * d[k] / d[j], 2);
        if (row > 0.0 && col > 0.0) d[j] *= std::pow(col / row, 0.25);
      }
    // An upper bound of the largest singular value: the trace norm of (xᵀx)^(2^10), rooted.
    auto norm = [&](const std::vector<double>& x) {
      std::vector<double> s(m * m), a, b;
      for (size_t j = 0; j < m; ++j)
        for (size_t k = 0; k < m; ++k) s[j * m + k] = x[j * m + k] * d[j] / d[k];
      square(s, a, true);
      double logScale = 0.0, power = 1.0;  // a · e^logScale = (sᵀs)^power
      for (int k = 0; k <= 10; ++k) {
        double f = 0.0;
        for (const double v : a) f += v * v;
        f = std::sqrt(f);
        if (!(f > 0.0)) return 0.0;
        for (double& v : a) v /= f;
        logScale += std::log(f);
        if (k == 10) break;
        square(a, b, false);
        a.swap(b);
        logScale *= 2.0;
        power *= 2.0;
      }
      return std::exp(logScale / (2.0 * power)) * (1.0 + 1e-9);
    };
    if (const double rho = norm(C) + norm(U); rho < 0.9995) {
      r_.settle = std::max(r_.settle, longest * kDecades / -std::log(std::max(rho, 1e-3)));
      return true;
    }
  }
  // C
  if (!ones || !exact || m > 32) return false;
  std::vector<double> sq;
  double steps = 1.0;
  for (int k = 0; k < 24; ++k) {
    double norm = 0.0;
    for (size_t j = 0; j < m; ++j) {
      double s = 0.0;
      for (size_t i = 0; i < m; ++i) s += std::fabs(C[j * m + i]);
      norm = std::max(norm, s);
    }
    if (!(norm < 1e12)) return false;
    if (norm < 0.5) {
      r_.settle = std::max(r_.settle, longest * steps * kDecades / -std::log(std::max(norm, 1e-12)));
      return true;
    }
    square(C, sq, false);
    C.swap(sq);
    steps *= 2.0;
  }
  return false;
}

// The strongly connected components of what was reached (Tarjan, iterative): each global one with a cycle is judged.
void Walk::cycles(const std::vector<NodeIndex>& reached) {
  const uint32_t n = p_.nodeCount();
  std::vector<uint32_t> index(n, kNone), low(n, 0);
  std::vector<uint8_t> on(n, 0);
  comp_.assign(n, kNone);
  std::vector<NodeIndex> open;
  struct Frame {
    NodeIndex v;
    std::vector<NodeIndex> to;
    size_t next = 0;
  };
  std::vector<Frame> stack;
  uint32_t counter = 0, comps = 0;
  auto enter = [&](NodeIndex v) {
    index[v] = low[v] = counter++;
    on[v] = 1;
    open.push_back(v);
    Frame f{v, {}, 0};
    eachInput(v, [&](NodeIndex d) { f.to.push_back(d); });
    stack.push_back(std::move(f));
  };
  for (const NodeIndex s : reached) {
    if (index[s] != kNone) continue;
    enter(s);
    while (!stack.empty()) {
      Frame& f = stack.back();
      if (f.next < f.to.size()) {
        const NodeIndex d = f.to[f.next++];
        if (index[d] == kNone) enter(d);
        else if (on[d]) low[f.v] = std::min(low[f.v], index[d]);
        continue;
      }
      const NodeIndex v = f.v;
      const bool self = std::find(f.to.begin(), f.to.end(), v) != f.to.end();
      stack.pop_back();
      if (!stack.empty()) low[stack.back().v] = std::min(low[stack.back().v], low[v]);
      if (low[v] != index[v]) continue;
      std::vector<NodeIndex> scc;
      for (;;) {
        const NodeIndex x = open.back();
        open.pop_back();
        on[x] = 0;
        comp_[x] = comps;
        scc.push_back(x);
        if (x == v) break;
      }
      ++comps;
      if (scc.size() == 1 && !self) continue;
      if (std::all_of(scc.begin(), scc.end(), [&](NodeIndex x) { return voice(x); })) continue;
      if (!fades(scc)) {
        const auto mem = std::find_if(scc.begin(), scc.end(), [&](NodeIndex x) { return name(x).starts_with("delay") || name(x) == "z1"; });
        add(SongObstacleKind::Feedback, mem != scc.end() ? *mem : scc.front());
      }
    }
  }
}

SongPosition Walk::run(std::span<const NodeIndex> ends) {
  sweep(ends);
  std::vector<uint8_t> seen(p_.nodeCount(), 0);
  std::vector<NodeIndex> reached;
  for (const NodeIndex e : ends)
    if (!seen[e]) seen[e] = 1, reached.push_back(e);
  for (size_t k = 0; k < reached.size(); ++k) {
    judge(reached[k]);
    eachInput(reached[k], [&](NodeIndex d) {
      if (!seen[d]) seen[d] = 1, reached.push_back(d);
    });
  }
  cycles(reached);
  return std::move(r_);
}

}  // namespace

detail::SongState detail::songStateOf(AtomId atom) {
  static const Table table;
  return table.of[atom];
}

std::string_view toText(SongObstacleKind k) noexcept {
  switch (k) {
    case SongObstacleKind::Noise: return "noise";
    case SongObstacleKind::FreePhase: return "free phase";
    case SongObstacleKind::HeldState: return "held state";
    case SongObstacleKind::Feedback: return "feedback";
    case SongObstacleKind::Plugin: return "plugin";
    case SongObstacleKind::LiveInput: return "live input";
    default: return "unknown";
  }
}

SongPosition songPosition(const TypedPatch& typed, std::span<const NodeIndex> ends, const SongPositionOptions& options) {
  return Walk(typed, options).run(ends);
}

}  // namespace pq::graph
